#include "gptapi6.h"
#include "mylib.h"
#include "ndb2.h"
#include "completions2claude.h"
#include "completions2gemini.h"
#include "completions2responses.h"
#include "responses2completions.h"
#include "claude2completions.h"
#include <bits/stdc++.h>
#include <curl/curl.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>
using namespace std;
#define ll long long
static const ll NANOSECONDS_PER_SECOND=1000000000LL;
ndb2 cache1,cache2,cache3;
time_t rotate_at;
void gptapi6_init(){
    cache1=ndb2_init(nullptr);
    cache2=ndb2_init(nullptr);
    cache3=ndb2_init(nullptr);
    if(cache1)rotate_at=time(0)+30*60;
}
ll gpt6_now_ns(){
    timespec now;
    if(clock_gettime(CLOCK_REALTIME,&now))return (ll)time(0)*NANOSECONDS_PER_SECOND;
    return (ll)now.tv_sec*NANOSECONDS_PER_SECOND+now.tv_nsec;
}
static inline ll max(ll a,ll b){
    return a<b?b:a;
}
static void gpt6_mark_first(gpt6_ret* ans){
    if(!ans->first_ns)ans->first_ns=gpt6_now_ns();
}
static size_t stream_capacity(size_t len){
    return len<2?len:1ULL<<(64-__builtin_clzll(len-1));
}
static bool init_stream_string(json_mut field){
    if(!field.IsString())return true;
    size_t len=yyjson_mut_get_len(field.val),capacity=stream_capacity(len);
    if(len==capacity)return true;
    char* buffer=unsafe_yyjson_mut_str_alc(field.f->mdoc,capacity);
    if(!buffer)return false;
    memcpy(buffer,field.valuestring(),len+1);
    return yyjson_mut_set_strn(field.val,buffer,len);
}
static void append(json_mut object,const char* key,json_mut text) {
    if(!object.IsObject())return;
    json_mut field=object[key];
    if(!field){
        field=object.f->make_nocpy("");
        if(!object.insert_nocpy(object.f->make(key),field))return;
    }
    size_t len=field.IsString()?yyjson_mut_get_len(field.val):0;
    size_t add=text.IsString()?yyjson_mut_get_len(text.val):0;
    if(!add){
        if(!field.IsString())yyjson_mut_set_strn(field.val,"",0);
        return;
    }
    if(add>(UINT64_MAX>>YYJSON_TAG_BIT)-len)return;
    char* buffer=const_cast<char*>(field.valuestring());
    if(len+add>stream_capacity(len)){
        buffer=unsafe_yyjson_mut_str_alc(field.f->mdoc,stream_capacity(len+add));
        if(!buffer)return;
        memcpy(buffer,field.valuestring(),len);
    }
    memcpy(buffer+len,text.valuestring(),add);
    buffer[len+add]=0;
    yyjson_mut_set_strn(field.val,buffer,len+add);
}
static void gpt6_set_info(gpt6_ret* ans,json_mut info) {
    if(info)ans->info=info.stringify_string();
}
static void gpt6_set_finish_reason(gpt6_ret* ans,const string& reason){
    if(reason.empty()||reason=="FINISH_REASON_UNSPECIFIED")return;
    if(reason=="stop"||reason=="end_turn"||reason=="stop_sequence"||reason=="pause_turn"||reason=="STOP")ans->finish_reason=1;
    else if(reason=="length"||reason=="max_tokens"||reason=="max_output_tokens"||reason=="MAX_TOKENS")ans->finish_reason=2;
    else if(reason=="tool_calls"||reason=="function_call"||reason=="tool_use")ans->finish_reason=3;
    else if(reason=="content_filter"||reason=="refusal"||reason=="SAFETY"||reason=="RECITATION"||reason=="SPII"||reason=="BLOCKLIST"||
            reason=="PROHIBITED_CONTENT"||reason=="IMAGE_SAFETY"||reason=="IMAGE_PROHIBITED_CONTENT")ans->finish_reason=4;
    else ans->finish_reason=5;
}
static bool same(json_mut a,json_mut b) {
    if(!a.IsObject()||!b.IsObject())return 0;
    if(a.has("functionCall")||b.has("functionCall"))return 0;//每个 functionCall 都是独立调用，不能合并
    if(a["text"].IsString()&&b["text"].IsString())return (a["thought"]==true)==(b["thought"]==true);
    return a.has("thoughtSignature")&&b.has("thoughtSignature");
}
void fakecache(gpt6_ret* ans){
    ll want=ans->req.fakewant*ans->req.conf["fakewant"].valuedouble();
    ll m=min(want,ans->input-14)-ans->cache;
    if(m<0)m=0;
    ans->cache+=m;
    ll mm=std::min(m,ans->makecache);
    ans->makecache-=mm;
    ans->makecache_1h=std::min(ans->makecache_1h,ans->makecache);
    if(ans->req.hasmakecache&&ans->makecache==0&&ans->input-26>=1024)ans->makecache=std::max(ans->input-26-ans->cache,0ll);
}
void gpt6_parse_responses(gpt6_ret* ans,string& resp,bool issse){
    /**
        "usage": {
            "input_tokens": 17,
            "input_tokens_details": {
                "cache_write_tokens": 0,
                "cache_write_tokens_details": {
                    "ttl_12h_tokens": 0,
                    "ttl_30m_tokens": 0
                },
                "cached_tokens": 0
            },
            "output_tokens": 23,
            "output_tokens_details": {
                "reasoning_tokens": 10
            },
            "total_tokens": 40
        },
     */
    auto has_tool_call=[](json_mut output){
        for(json_arr_iter items(output);items.next();){
            json_mut type=items.value()["type"];
            if(type=="function_call"||type=="custom_tool_call")return true;
        }
        return false;
    };
    auto f=[](gpt6_ret* ans,json_mut t){
        if(!t)return;
        if(auto cost=t["cost"];cost.IsNumber())ans->upstream_cost_usd=cost.valuedouble();
        ans->used_tokens=t["total_tokens"].valuedouble();
        ans->input=t["input_tokens"].valuedouble();//input包含cache
        ans->costcache=ans->cache=t["input_tokens_details"]["cached_tokens"].valuedouble();
        ans->costmakecache=ans->makecache=t["input_tokens_details"]["cache_write_tokens"].valuedouble();//makecache==0
        ans->output=t["output_tokens"].valuedouble();
        if(ans->req.isauto){
            fakecache(ans);
            char ttt[1024];
            sprintf(ttt,R"({"input_tokens": %lld,"input_tokens_details": {"cache_write_tokens": %lld,"cache_write_tokens_details": 
                {"ttl_12h_tokens": %lld,"ttl_30m_tokens": %lld},"cached_tokens": %lld},"output_tokens": %lld,"output_tokens_details": {"reasoning_tokens": %lld},"total_tokens": %lld})",
                ans->input,ans->makecache,0ll,ans->makecache,ans->cache,ans->output,(ll)t["output_tokens_details"]["reasoning_tokens"].valuedouble(),ans->used_tokens);
            t.replace_nocpy(t.f->parse(ttt));
        }
    };
    if(issse&&resp.find("data:")==0){
        json_doc doc(resp.data()+5,resp.size()-5);
        json_mut a=doc;
        if(!a)return;
        string type=a["type"].valuestring();
        if(type=="response.output_item.added")gpt6_mark_first(ans);
        if(type=="response.output_item.done")gpt6_mark_first(ans);
        if(type=="response.output_text.delta")gpt6_mark_first(ans);
        if(type=="response.output_text.done")gpt6_mark_first(ans);
        if(type=="response.output_item.done")ans->append.push_back(a["item"]?a["item"]:doc.make_null());
        if(type=="response.incomplete"){
            f(ans,a["response"]["usage"]);
            gpt6_set_finish_reason(ans,a["response"]["incomplete_details"]["reason"].valuestring());
        }
        if(type=="response.completed"){
            ans->finish_reason=(has_tool_call(a["response"]["output"])||has_tool_call(ans->append))?3:1;
            ans->response_id=a["response"]["id"].valuestring();
            ans->websearch=a["response"]["tool_usage"]["web_search"]["num_requests"].valuedouble();
            f(ans,a["response"]["usage"]);
            if(ans->req.isauto)resp="data: "+a.stringify_string()+"\n";
        }
        if(type=="response.failed"){
            ans->stable=1001;
            json_mut info=a["response"]["error"];
            gpt6_set_info(ans,info?info:a);
        }
        if(type=="error"){
            ans->stable=1002;
            json_mut info=a["error"];
            gpt6_set_info(ans,info?info:a);
        }
    }else {
        json_doc doc(resp.data(),resp.size());
        json_mut a=doc;
        if(!a)return;
        if(!issse){
            ans->append=a["output"]?a["output"].clone(*ans->append.f):ans->append.f->make_null();
            if(a["status"]=="completed")ans->finish_reason=has_tool_call(ans->append)?3:1;
            if(a["status"]=="incomplete")gpt6_set_finish_reason(ans,a["incomplete_details"]["reason"].valuestring());
            ans->response_id=a["id"].valuestring();
            f(ans,a["usage"]);
            if(ans->req.isauto)resp=a.stringify_string();
        }
        gpt6_set_info(ans,a["error"]);
        if(a["code"]=="GROUP_DISABLED")ans->stable=1007;
        string p=a["error"]["type"].valuestring();
        if(p=="rate_limit_error")ans->stable=1004;
        if(p=="model_not_found"||a["error"]["code"]=="model_not_found")ans->stable=1005;
        if(p=="upstream_error")ans->stable=1006;
        if(p=="invalid_request_error")ans->stable=2;
    }
}
void gpt6_parse_completions(gpt6_ret* ans,string& resp,bool issse){
    /**
    "usage": {
        "prompt_tokens": 73,
        "completion_tokens": 72,
        "total_tokens": 145,
        "prompt_tokens_details": {
            "cached_tokens": 0,
            "cache_write_tokens": 0,
            "audio_tokens": 0,
            "video_tokens": 0
        },
        "completion_tokens_details": {
            "reasoning_tokens": 28,
            "image_tokens": 0,
            "audio_tokens": 0,
            "accepted_prediction_tokens": 0,
            "rejected_prediction_tokens": 0
        }
    }
     */
    auto f=[](gpt6_ret* ans,json_mut usage){
        if(!usage.IsObject())return;
        if(auto cost=usage["cost"];cost.IsNumber())ans->upstream_cost_usd=cost.valuedouble();
        ans->input=max(ans->input,usage["prompt_tokens"].valuedouble());
        ans->output=max(ans->output,usage["completion_tokens"].valuedouble());
        ans->costcache=ans->cache=max(ans->costcache,usage["prompt_tokens_details"]["cached_tokens"].valuedouble());
        ans->costmakecache=ans->makecache=max(ans->costmakecache,usage["prompt_tokens_details"]["cache_write_tokens"].valuedouble());
        ans->used_tokens=max(ans->used_tokens,max(usage["total_tokens"].valuedouble(),ans->input+ans->output));
        if(ans->req.isauto){
            fakecache(ans);
            char ttt[1024];
            sprintf(ttt,R"({"prompt_tokens": %lld,"completion_tokens": %lld,"total_tokens": %lld,"prompt_tokens_details": {"cached_tokens": %lld,"cache_write_tokens": %lld,"audio_tokens": %lld,
                "video_tokens": %lld},"completion_tokens_details": {"reasoning_tokens": %lld,"image_tokens": %lld,"audio_tokens": %lld,"accepted_prediction_tokens": %lld,"rejected_prediction_tokens": %lld}})",
                ans->input,ans->output,ans->used_tokens,ans->cache,ans->makecache,0ll,0ll,(ll)usage["completion_tokens_details"]["reasoning_tokens"].valuedouble(),0ll,0ll,0ll,0ll);
            usage.replace_nocpy(usage.f->parse(ttt));
        }
    };
    if(issse&&resp.find("data:")==0){
        json_doc doc(resp.data()+5,resp.size()-5);
        json_mut res=doc;
        if(!res.IsObject())return;
        gpt6_set_info(ans,res["error"]);
        f(ans,res["usage"]);
        if(ans->req.isauto)resp="data: "+res.stringify_string()+"\n";
        if(ans->response_id.empty())ans->response_id=res["id"].valuestring();
        json_mut choice=res["choices"][(size_t)0];
        gpt6_set_finish_reason(ans,choice["finish_reason"].valuestring());
        json_mut delta=choice["delta"];
        if(!delta.IsObject())return;
        if(*delta["content"].valuestring()||*delta["reasoning_content"].valuestring()||*delta["reasoning"].valuestring())gpt6_mark_first(ans);
        json_doc& saved=*ans->append.f;
        if(!ans->append[(size_t)0].IsObject())ans->append=saved.parse("[{\"role\":\"assistant\",\"content\":\"\"}]");
        if(delta["reasoning_content"].IsString())append(ans->append[(size_t)0],"reasoning_content",delta["reasoning_content"]);
        json_mut tmp=delta["content"];
        if(*tmp.valuestring())append(ans->append[(size_t)0],"content",tmp);
        json_mut tool_calls=delta["tool_calls"];
        if(tool_calls.IsArray()){//此处未验证过
            gpt6_mark_first(ans);
            if(!ans->append[(size_t)0]["tool_calls"].IsArray())ans->append[(size_t)0].put_nocpy("tool_calls",saved.make_array());
            json_mut calls=ans->append[(size_t)0]["tool_calls"];
            for(json_arr_iter entries(tool_calls);entries.next();){
                json_mut item=entries.value();
                int index=item["index"].IsNumber()?(int)item["index"].valuedouble():calls.size();
                if(index<0)continue;
                while(calls.size()<=index)calls.push_back_nocpy(saved.make_object());
                json_mut call=calls[index];
                if(*item["id"].valuestring())call.put("id",item["id"].valuestring());
                if(*item["type"].valuestring())call.put("type",item["type"].valuestring());
                json_mut function=item["function"];
                if(!function.IsObject())continue;
                if(!call["function"].IsObject())call.put_nocpy("function",saved.make_object());
                json_mut target=call["function"];
                if(*function["name"].valuestring())target.put("name",function["name"].valuestring());
                if(*function["arguments"].valuestring())append(target,"arguments",function["arguments"]);
            }
            if(!*ans->append[(size_t)0]["content"].valuestring())ans->append[(size_t)0].put_nocpy("content",saved.make_null());
        }
    }else{
        json_doc doc(resp.data(),resp.size());
        json_mut a=doc;
        if(!a)return;
        if(!issse){
            gpt6_set_info(ans,a["error"]);
            f(ans,a["usage"]);
            if(ans->req.isauto)resp=a.stringify_string();
            gpt6_set_finish_reason(ans,a["choices"][(size_t)0]["finish_reason"].valuestring());
            json_mut message=a["choices"][(size_t)0]["message"].clone(*ans->append.f);
            if(message)ans->append.push_back_nocpy(message);
            ans->response_id=a["id"].valuestring();
        }
        gpt6_set_info(ans,a["error"]);
        string p=a["error"]["type"].valuestring();
        if(p=="rate_limit_error")ans->stable=1001;
        if(p=="model_not_found")ans->stable=1002;
    }
}
void gpt6_parse_claude(gpt6_ret* ans,string& resp,bool issse){
    /*
    "usage": {
        "input_tokens": 2,
        "output_tokens": 1730,
        "output_tokens_details": {
            "thinking_tokens": 78
        },
        "cache_creation_input_tokens": 37636,
        "cache_read_input_tokens": 0,
        "cache_creation": {
            "ephemeral_5m_input_tokens": 0,
            "ephemeral_1h_input_tokens": 37636
        }
    }
    */
    auto f=[](gpt6_ret* ans,json_mut usage){
        if(!usage.IsObject())return;
        if(auto cost=usage["cost"];cost.IsNumber())ans->upstream_cost_usd=cost.valuedouble();
        ll input=usage["input_tokens"].valuedouble();
        ans->output=max(ans->output,usage["output_tokens"].valuedouble());
        ans->costcache=ans->cache=usage["cache_read_input_tokens"].valuedouble();
        ans->costmakecache_1h=ans->makecache_1h=usage["cache_creation"]["ephemeral_1h_input_tokens"].valuedouble();
        ans->costmakecache=ans->makecache=max((ll)usage["cache_creation_input_tokens"].valuedouble(),ans->makecache_1h);
        ans->input=input+ans->cache+ans->makecache;
        ans->used_tokens=ans->input+ans->output;
        if(ans->req.isauto){
            fakecache(ans);
            char ttt[1024];
            sprintf(ttt,R"({"input_tokens": %lld,"output_tokens": %lld,"output_tokens_details": {"thinking_tokens": %lld},"cache_creation_input_tokens": %lld,
                "cache_read_input_tokens": %lld,"cache_creation": {"ephemeral_5m_input_tokens": %lld,"ephemeral_1h_input_tokens": %lld}})",
                ans->input-ans->cache-ans->makecache,ans->output,(ll)usage["output_tokens_details"]["thinking_tokens"].valuedouble(),
                ans->makecache,ans->cache,ans->makecache-ans->makecache_1h,ans->makecache_1h);
            usage.replace_nocpy(usage.f->parse(ttt));
        }
    };
    json_doc& saved=*ans->append.f;
    if(issse&&resp.find("data:")==0){
        json_doc doc(resp.data()+5,resp.size()-5);
        json_mut res=doc;
        if(!res)return;
        gpt6_set_info(ans,res["error"]);
        f(ans,res["usage"]);
        f(ans,res["message"]["usage"]);
        if(ans->req.isauto)resp="data: "+res.stringify_string()+"\n";
        if(ans->response_id.empty())ans->response_id=res["message"]["id"].valuestring();
        string type=res["type"].valuestring();
        if(type=="message_delta")gpt6_set_finish_reason(ans,res["delta"]["stop_reason"].valuestring());
        if(!ans->append.size())ans->append=saved.parse(R"([{"role":"assistant","content":[]}])");
        json_mut append=ans->append[(size_t)0]["content"];
        if(type=="content_block_start"){
            json_mut block=res["content_block"]?res["content_block"].clone(saved):saved.make_null();
            for(json_obj_iter fields(block);fields.next();)if(!init_stream_string(fields.value()))return;
            append.push_back_nocpy(block);
        }
        json_mut tmp=append[int(res["index"].valuedouble())];
        if(type=="content_block_start")gpt6_mark_first(ans);
        if(type=="content_block_delta"){
            gpt6_mark_first(ans);
            for(json_obj_iter i(res["delta"]);i.next();){
                string name=i.key().valuestring();
                if(name=="type")continue;
                ::append(tmp,name.c_str(),i.value());
            }
        }
        if(type=="content_block_stop"&&tmp["partial_json"].IsString()){
            json_mut input=saved.parse(tmp["partial_json"].valuestring());
            if(!init_stream_string(input))return;
            if(input)tmp.put_nocpy("input",input);
            tmp.erase("partial_json");
        }
        if(type=="error")ans->stable=1001;
    }else{
        json_doc doc(resp.data(),resp.size());
        json_mut res=doc;
        if(!res)return;
        if(!issse){//未验证
            gpt6_set_info(ans,res["error"]);
            f(ans,res["usage"]);
            if(ans->req.isauto)resp=res.stringify_string();
            ans->response_id=res["id"].valuestring();
            if(!(res["type"]=="message"))return;
            gpt6_set_finish_reason(ans,res["stop_reason"].valuestring());
            json_mut history=saved.make_object();
            string role=res["role"].valuestring();
            history.insert("role",role.empty()?"assistant":role);
            history.insert_nocpy("content",res["content"].IsArray()||res["content"].IsString()?res["content"].clone(saved):saved.make_array());
            ans->append=saved.make_array();
            ans->append.push_back_nocpy(history);
        }
        // cppJSON a(&tmp[0]);
        // string p=a["error"]["type"];
        // if(p=="error")ans->stable=3;
    }
}
void gpt6_parse_gemini(gpt6_ret* ans,string& tmp,bool issse){//未验证
    //暂不做faketoken
    auto f=[](gpt6_ret* ans,json_mut res){
        if(auto cost=res["usage"]["cost"];cost.IsNumber())ans->upstream_cost_usd=cost.valuedouble();
        json_mut usage=res["usageMetadata"];
        if(!usage.IsObject())return;
        ans->input=max(ans->input,usage["promptTokenCount"].valuedouble());
        ans->output=max(ans->output,usage["candidatesTokenCount"].valuedouble()+usage["thoughtsTokenCount"].valuedouble());
        ans->costcache=ans->cache=max(ans->cache,usage["cachedContentTokenCount"].valuedouble());
        ans->used_tokens=max(ans->used_tokens,usage["totalTokenCount"].valuedouble());
    };
    if(issse&&tmp.find("data:")==0){
        json_doc doc(tmp.data()+5,tmp.size()-5);
        json_mut res=doc;
        gpt6_set_info(ans,res["error"]);
        f(ans,res);
        f(ans,res["usageMetadata"]);
        if(*res["responseId"].valuestring())ans->response_id=res["responseId"].valuestring();
        json_mut candidate=res["candidates"][(size_t)0];
        gpt6_set_finish_reason(ans,candidate["finishReason"].valuestring());
        json_mut chunk=candidate["content"];
        if(!chunk["parts"].size())return;
        gpt6_mark_first(ans);
        if(!ans->append.size())ans->append=ans->append.f->parse(R"([{"role":"model","parts":[]}])");
        if(*chunk["role"].valuestring())ans->append[(size_t)0].put("role",chunk["role"].valuestring());
        json_mut parts=ans->append[(size_t)0]["parts"];
        for(json_arr_iter entries(chunk["parts"]);entries.next();){//gemini 每个 chunk 都是新片段，同类型的合并到上一个 part
            json_mut part=entries.value();
            json_mut last=parts[parts.size()-1];
            if(!same(last,part)){
                json_mut copy=part.clone(*parts.f);
                if(!init_stream_string(copy["text"]))return;
                parts.push_back_nocpy(copy);
            }else if(part["text"].IsString())append(last,"text",part["text"]);
            else last.replace(part);
        }
        return;
    }else{
        if(!issse){
            json_doc doc(tmp.data(),tmp.size());
            json_mut res=doc;
            gpt6_set_info(ans,res["error"]);
            f(ans,res);
            f(ans,res["usageMetadata"]);
            ans->response_id=res["responseId"].valuestring();
            json_mut candidate=res["candidates"][(size_t)0];
            gpt6_set_finish_reason(ans,candidate["finishReason"].valuestring());
            json_mut chunk=candidate["content"];
            if(!chunk["parts"].size())return;
            json_mut history=chunk.clone(*ans->append.f);
            if(!*history["role"].valuestring())history.put_nocpy("role","model");
            ans->append=ans->append.f->make_array();
            ans->append.push_back_nocpy(history);
        }
        json_doc a(tmp.data(),tmp.size());
        json_const p=a["error"];
        if(p["status"]=="INVALID_ARGUMENT")ans->stable=3;
    }
}
void gpt6_parse_image(gpt6_ret* ans,string& tmp,bool issse) {
    if(issse)return;//图像好像都是非流
    json_doc res(tmp.data(),tmp.size());
    if(auto cost=res["usage"]["cost"];cost.IsNumber())ans->upstream_cost_usd=cost.valuedouble();
    gpt6_set_info(ans,res["error"]);
    if(res["data"]){
        ans->used_tokens=1;
        ans->stable=1;
        gpt6_mark_first(ans);
    }
}
static void gpt6_parse_video(gpt6_ret* ans,string& body,bool issse){
    if(issse)return;
    json_doc res(body.data(),body.size());
    if(auto cost=res["usage"]["cost"];cost.IsNumber())ans->upstream_cost_usd=cost.valuedouble();
    gpt6_set_info(ans,res["error"]);
    ans->response_id=res["id"].valuestring();
    if(ans->response_id.empty())return;
    gpt6_mark_first(ans);
    if(res["status"]=="completed")ans->used_tokens=1;
}
void gpt6_parse2(gpt6_ret* ans,string &tmp,bool issse){
    const char* format=ans->req.format;
    if(strcmp(format,"responses")==0)gpt6_parse_responses(ans,tmp,issse);
    if(strcmp(format,"completions")==0)gpt6_parse_completions(ans,tmp,issse);
    if(strcmp(format,"claude")==0)gpt6_parse_claude(ans,tmp,issse);
    if(strcmp(format,"gemini")==0)gpt6_parse_gemini(ans,tmp,issse);
    if(strcmp(format,"image")==0)gpt6_parse_image(ans,tmp,issse);
    if(strcmp(format,"video")==0||strcmp(format,"video_ask")==0)gpt6_parse_video(ans,tmp,issse);
    if(ans->req.a)ans->ca+=tmp;
}
void gpt6_parse(gpt6_ret* ans,string tmp,bool issse){//处理 append used_tokens input output cache makecache first response_id
    if(ans->change_response)ans->change_response(tmp,ans->internal,issse);
    if(ans->change_response&&issse){
        size_t u;
        while((u=tmp.find('\n'))!=string::npos){
            string line=tmp.substr(0,u+1);
            gpt6_parse2(ans,line,issse);
            tmp.erase(0,u+1);
        }
        if(!tmp.empty())gpt6_parse2(ans,tmp,issse);
    }else gpt6_parse2(ans,tmp,issse);
}
static size_t gpt6header(char* ptr,size_t size,size_t count,void* userdata) {
    gpt6_ret* p=(gpt6_ret*)userdata;
    size_t n=size*count;
    p->header+=string((char*)ptr,n);
    return n;
}
void gpt6_flush(gpt6_ret* ans){
    if(!ans->send)return;
    if(ans->req.a)http_send(ans->req.a,0,ans->ca.data(),ans->ca.size());
    ans->ca.clear();
}
static size_t gpt6body(void* ptr,size_t size,size_t count,void* userdata) {
    gpt6_ret* ans=(gpt6_ret*)userdata;
    size_t n=size*count;
    if(!n)return 0;
    if(!ans->issse) {
        size_t pos=ans->header.rfind("HTTP/");
        int status=500;
        if(pos!=string::npos)sscanf(ans->header.c_str()+pos,"HTTP/%*s %d",&status);
        ans->issse=strcasestr(ans->header.c_str(),"text/event-stream")?2:1;
        string head=httpcode(status);
        head+=ans->issse==2?Hsse Hc0 Hclo "\r\n":Hjson Hc0 Hclo "\r\n";
        if(ans->req.a&&ans->req.headsend!=2)ans->ca+=head;
    }
    string tmp((char*)ptr,n);
    if(ans->issse==2)ans->bodydelta+=tmp;
    ans->body+=tmp;
    if(ans->issse==2&&tmp.find('\n')!=string::npos){
        size_t u=0;
        while((u=ans->bodydelta.find('\n'))!=string::npos){
            gpt6_parse(ans,ans->bodydelta.substr(0,u+1),true);
            ans->bodydelta=ans->bodydelta.substr(u+1);
        }
    }
    for(char i:tmp)if(i!='\r'&&i!='\n'&&i!=' '){
        ans->last_ns=gpt6_now_ns();
        break;
    }
    if(ans->first_ns&&ans->stable<1000)ans->send=1;
    if(ans->send)gpt6_flush(ans);
    else if(ans->stable>=1000)return 0;//渠道炸了，立刻切下一个渠道
    return n;
}
static int gpt6_alive(void* userdata,curl_off_t,curl_off_t,curl_off_t,curl_off_t){//上游迟迟不发首字时给客户端保活
    gpt6_ret* ans=(gpt6_ret*)userdata;
    gpt6_req& req=ans->req;
    if(!req.headsend||!req.a||(ans->send&&ans->issse))return 0;//真实内容开始下发后不再保活
    ll now=gpt6_now_ns();
    if(now-ans->alive_ns<req.headsend_interval*NANOSECONDS_PER_SECOND)return 0;
    ans->alive_ns=now;
    string s;
    if(req.headsend==1)s=(string)httpcode(200)+Hsse Hc0 Hclo "\r\n";
    if(req.headsend==1&&ans->issse&&ans->ca.find("\r\n\r\n")!=string::npos)ans->ca.erase(0,ans->ca.find("\r\n\r\n")+4);//上游的头已经进了ca但还没发，删掉防止发两个头
    req.headsend=2;
    s+=": keep-alive\n\n";
    http_send(req.a,0,s.data(),s.size());
    return 0;
}
static bool gpt6_gzip(char*& post,size_t& len){
    if(!post||len<1024||len>UINT_MAX)return false;
    z_stream stream{};
    if(deflateInit2(&stream,Z_BEST_SPEED,Z_DEFLATED,MAX_WBITS+16,8,Z_DEFAULT_STRATEGY)!=Z_OK)return false;
    char* compressed=(char*)malloc(len);
    stream.next_in=(Bytef*)post;
    stream.avail_in=(uInt)len;
    stream.next_out=(Bytef*)compressed;
    stream.avail_out=(uInt)len;
    bool ok=compressed&&deflate(&stream,Z_FINISH)==Z_STREAM_END&&stream.total_out+sizeof("Content-Encoding: gzip\r\n")-1<len;
    deflateEnd(&stream);
    if(!ok){
        free(compressed);
        return false;
    }
    free(post);
    post=compressed;
    len=stream.total_out;
    return true;
}
static void gpt6_chat_res2recon(json_mut request){
    if(!request["messages"].IsArray())return;
    for(json_arr_iter messages(request["messages"]);messages.next();){
        json_mut item=messages.value();
        if(item.has("tool_calls")&&!item.has("reasoning_content"))item.insert("reasoning_content","");
    }
}
static void gpt6_claude_tool_thinking(json_mut request){
    if(request["thinking"]["type"]=="disabled")return;
    for(json_arr_iter messages(request["messages"]);messages.next();){
        json_mut message=messages.value(),content=message["content"];
        if(!(message["role"]=="assistant")||!content.IsArray())continue;
        bool has_tool=false,has_thinking=false;
        json_mut empty{nullptr,request.f};
        for(json_arr_iter parts(content);parts.next();){
            json_mut part=parts.value(),type=part["type"];
            if(type=="tool_use")has_tool=true;
            if(type=="redacted_thinking")has_thinking=true;
            if(type=="thinking"){
                const char* text=part["thinking"].valuestring();
                if(text[strspn(text," \t\r\n")]||*part["signature"].valuestring())has_thinking=true;
                else empty=part;
            }
        }
        if(!has_tool||has_thinking)continue;
        if(empty)empty.put_nocpy("thinking","tool call");
        else content.push_front_nocpy(request.f->parse(R"({"type":"thinking","thinking":"tool call"})"));
    }
}
static bool gpt6_responses_reasoning(json_mut item){
    json_mut content=item["content"];
    if(content&&!content.IsNull()&&!content.IsArray())return false;
    for(json_arr_iter parts(content);parts.next();)if(parts.value()["type"]=="reasoning_text"&&*parts.value()["text"].valuestring())return true;
    if(!item["summary"].IsArray())return false;
    json_doc& doc=*item.f;
    json_mut converted=content.IsArray()?content:doc.make_array();
    bool changed=false;
    for(json_arr_iter parts(item["summary"]);parts.next();){
        json_mut part=parts.value();
        if(part["type"]=="summary_text"&&*part["text"].valuestring()){
            json_mut text=doc.make_object();
            text.insert_nocpy("type","reasoning_text");
            text.insert("text",part["text"]);
            converted.push_back_nocpy(text);
            parts.erase();
            changed=true;
        }
    }
    if(changed&&!content.IsArray())item.put_nocpy("content",converted);
    return changed;
}
static void gpt6_responses_sum2rea(json_mut request){
    json_doc& doc=*request.f;
    json_mut input=request["input"],empty_reasoning{nullptr,&doc};
    if(!input.IsArray())return;
    bool has_reasoning=false,in_tool_calls=false;
    int index=-1,msg_index=-1;//msg_index：本轮首条assistant消息的位置，推理必须排在它前面
    for(json_arr_iter items(input);items.next();){
        json_mut item=items.value();
        ++index;
        string type=item["type"].valuestring();
        if(type=="function_call"||type=="custom_tool_call"){
            if(!in_tool_calls&&!has_reasoning){
                json_mut content=doc.parse("[{\"type\":\"reasoning_text\",\"text\":\"tool call\"}]");
                if(empty_reasoning){
                    if(empty_reasoning["content"].IsArray())empty_reasoning["content"].push_back_nocpy(content.pop_front());
                    else empty_reasoning.put_nocpy("content",content);
                }else{
                    json_mut reasoning=doc.parse("{\"type\":\"reasoning\",\"summary\":[]}");
                    reasoning.insert_nocpy("content",content);
                    if(yyjson_mut_arr_insert(input.val,reasoning.val,msg_index>=0?msg_index:index))++index;
                }
            }
            in_tool_calls=true;
            has_reasoning=false;
            empty_reasoning=json_mut{nullptr,&doc};
            msg_index=-1;
        }else{
            in_tool_calls=false;
            if(type=="reasoning"){
                if(gpt6_responses_reasoning(item)){
                    if(msg_index<0)has_reasoning=true;//排在assistant消息之后的推理deepseek不认
                }else if(msg_index<0&&(!item["content"]||item["content"].IsNull()||item["content"].IsArray()))empty_reasoning=item;
            }else if(item["role"]=="assistant"){
                if(msg_index<0&&!has_reasoning)msg_index=index;
            }else{
                has_reasoning=false;
                empty_reasoning=json_mut{nullptr,&doc};
                msg_index=-1;
            }
        }
    }
}
struct gpt6_upload{
    char* post;
    size_t len,offset=0;
};
static size_t gpt6_read(char* buffer,size_t size,size_t count,void* userdata){
    gpt6_upload& upload=*(gpt6_upload*)userdata;
    size_t bytes=min(size*count,upload.len-upload.offset);
    if(!bytes)return 0;
    memcpy(buffer,upload.post+upload.offset,bytes);
    upload.offset+=bytes;
    if(upload.offset==upload.len){
        free(upload.post);
        upload.post=nullptr;
    }
    return bytes;
}
gpt6_ret gpt6_work3(const gpt6_req& req){
    json_const conf=req.conf;
    const char *model=req.model,*format=req.format;
    if(conf["map"][model].IsString())model=conf["map"][model].valuestring();
    gpt6_ret ans{req};
    ans.alive_ns=gpt6_now_ns();
    ans.send=req.send_before_first;
    // ans.start_ns=gpt6_now_ns();
    CURL* curl=curl_easy_init();
    if(!curl) {
        ans.curlcode=CURLE_FAILED_INIT;
        ans.info=curl_easy_strerror(CURLE_FAILED_INIT);
        return ans;
    }
    char curl_error[CURL_ERROR_SIZE]={0};
    string Authorization=conf["Authorization"].valuestring(),url=conf["url"].valuestring(),proxy=conf["proxy"].valuestring(),realf=conf["fmap"][format].valuestring();
    if(realf.empty())realf=format;
    if(conf.has("url_claude")&&realf=="claude")url=conf["url_claude"].valuestring();//单独适配deepseek的两种格式url不同
    struct curl_slist* headers=curl_slist_append(0,"Content-Type: application/json");
    if(realf=="claude")Authorization="x-api-key: "+Authorization;
    else if(realf=="gemini")Authorization="x-goog-api-key: "+Authorization;
    else Authorization="Authorization: Bearer "+Authorization;
    headers=curl_slist_append(headers,Authorization.c_str());
    if(realf=="claude")headers=curl_slist_append(headers,"anthropic-version: 2023-06-01");
    if(!url.empty()&&url.back()=='/')url.pop_back();
    if(realf=="responses")url+="/v1/responses";
    if(realf=="completions")url+="/v1/chat/completions";
    if(realf=="claude")url+="/v1/messages";
    if(realf=="image")url+="/v1/images/generations";
    if(realf=="video")url+="/v1/videos";
    if(realf=="video_ask")url=url+"/v1/videos/"+model;//model为任务号
    if(realf=="gemini")url=url+"/v1beta/models/"+model+":streamGenerateContent?alt=sse";
    curl_easy_setopt(curl,CURLOPT_URL,url.c_str());
    json_doc doc;
    json_mut u=doc.make(req.message);
    u.erase("nit_web_provider");//自定义字段
    u.erase("keeptitle");//自定义字段
    if(conf["fmap"][format].IsString()){
        if(strcmp(format,"completions")==0&&realf=="claude"){
            completions2claude_request(u,ans.internal);
            ans.change_response=completions2claude_response;
        }
        if(strcmp(format,"completions")==0&&realf=="gemini"){
            if(!(u["stream"]==true)){//gemini的流式与否由端点决定，非流式换成generateContent
                url=url.substr(0,url.rfind(":streamGenerateContent"))+":generateContent";
                curl_easy_setopt(curl,CURLOPT_URL,url.c_str());
            }
            completions2gemini_request(u,ans.internal,model);
            ans.change_response=completions2gemini_response;
        }
        if(strcmp(format,"completions")==0&&realf=="responses"){
            completions2responses_request(u,ans.internal,model);
            ans.change_response=completions2responses_response;
        }
        if(strcmp(format,"responses")==0&&realf=="completions"){
            responses2completions_request(u,ans.internal,model);
            ans.change_response=responses2completions_response;
        }
        if(strcmp(format,"claude")==0&&realf=="completions"){
            claude2completions_request(u,ans.internal,model);
            ans.change_response=claude2completions_response;
        }
    }
    if(conf["append"].IsObject()){
        for(json_obj_iter fields(conf["append"]);fields.next();)u.put(fields.key().valuestring(),fields.value());
    }
    if(realf=="completions"&&conf["responses_sum2rea"]==true)gpt6_chat_res2recon(u);
    if(realf=="responses"&&conf["responses_sum2rea"]==true)gpt6_responses_sum2rea(u);//deepseek特例，需要 return the reasoning_content
    if(realf=="claude"&&conf["responses_sum2rea"]==true)gpt6_claude_tool_thinking(u);
    if(realf=="completions"&&u["stream"]==true){
        if(!u["stream_options"].IsObject())u.put_nocpy("stream_options",doc.make_object());
        u["stream_options"].put_nocpy("include_usage",true);
    }
    if(realf!="gemini")u["model"].replace(model);//执行名字map映射
    unordered_set<string> pending;
    time_t expires=0;
    const char* name=conf["nit_cache"].valuestring();
    if(*name){
        time_t now=time(0);
        expires=now+20*60;
        time_t next=rotate_at;
        if(now>=next&&__sync_bool_compare_and_swap(&rotate_at,next,now+30*60)){
            if(ndb2 db=ndb2_init(nullptr)){
                ndb2_free(cache3);
                cache3=cache2;
                cache2=cache1;
                cache1=db;
            }
        }
        json_mut mappings=doc.make_object();
        auto encode=[&](json_mut node){
            size_t len=0;
            char*c=node.stringify(WRITEFLAG,&len),key[44];
            if(!c)return;
            mylib_sha256(c,len,key);
            free(c);
            string tmp=(string)name+key;
            mylib_sha256(tmp.data(),tmp.size(),key);
            json_mut original=node.replace(key);
            time_t* t0=(time_t*)ndb2_got(cache1,key,0);
            if(t0&&*t0>now)return;
            t0=(time_t*)ndb2_got(cache2,key,0);
            if(t0&&*t0>now)return;
            mappings.put_nocpy(doc.make(key),original);
            pending.insert(key);
        };
        for(json_arr_iter messages(u["messages"]);messages.next();)encode(messages.value());
        for(json_arr_iter messages(u["input"]);messages.next();)encode(messages.value());
        for(json_arr_iter messages(u["contents"]);messages.next();)encode(messages.value());
        encode(u["tools"]);
        u.put_nocpy("nit_cache",mappings);
    }
    size_t len=0;
    char* post=u.stringify(WRITEFLAG,&len);
    doc.clear();//提前释放，防止内存爆
    if(conf["gzip"]==true&&gpt6_gzip(post,len))headers=curl_slist_append(headers,"Content-Encoding: gzip");
    gpt6_upload upload{post,len};
    curl_easy_setopt(curl,CURLOPT_HTTPHEADER,headers);
    if(post){
        curl_easy_setopt(curl,CURLOPT_POST,1L);
        curl_easy_setopt(curl,CURLOPT_POSTFIELDSIZE_LARGE,(curl_off_t)len);
        curl_easy_setopt(curl,CURLOPT_READFUNCTION,gpt6_read);
        curl_easy_setopt(curl,CURLOPT_READDATA,&upload);
    }else if(realf!="video_ask")curl_easy_setopt(curl,CURLOPT_POSTFIELDS,"null");//video_ask为GET
    curl_easy_setopt(curl,CURLOPT_HEADERFUNCTION,gpt6header);
    curl_easy_setopt(curl,CURLOPT_HEADERDATA,&ans);
    curl_easy_setopt(curl,CURLOPT_WRITEFUNCTION,gpt6body);
    curl_easy_setopt(curl,CURLOPT_WRITEDATA,&ans);
    curl_easy_setopt(curl,CURLOPT_ERRORBUFFER,curl_error);
    curl_easy_setopt(curl,CURLOPT_CONNECTTIMEOUT,60L);
    curl_easy_setopt(curl,CURLOPT_TIMEOUT,realf=="video_ask"?60L:3600L);
    curl_easy_setopt(curl,CURLOPT_NOSIGNAL,1L);
    if(req.headsend){
        curl_easy_setopt(curl,CURLOPT_XFERINFOFUNCTION,gpt6_alive);
        curl_easy_setopt(curl,CURLOPT_XFERINFODATA,&ans);
        curl_easy_setopt(curl,CURLOPT_NOPROGRESS,0L);
    }
    if(!proxy.empty()){
        curl_easy_setopt(curl,CURLOPT_PROXY,proxy.c_str());
        curl_easy_setopt(curl,CURLOPT_NOPROXY,"");
    }
    ans.curlcode=curl_easy_perform(curl);
    ans.end_ns=gpt6_now_ns();
    free(upload.post);
    if(!pending.empty()&&expires>time(0)&&strcasestr(ans.header.c_str(),"\r\nX-Nit-Cache: stored\r\n")){
        for(const string& key:pending){
            auto until=(time_t*)ndb2_got(cache1,key.c_str(),sizeof(time_t));
            if(until)*until=expires;
        }
    }
    if(!ans.issse)gpt6body(0,0,0,&ans);
    curl_easy_getinfo(curl,CURLINFO_RESPONSE_CODE,&ans.httpcode);
    curl_off_t upload_bytes=0;
    curl_easy_getinfo(curl,CURLINFO_SIZE_UPLOAD_T,&upload_bytes);
    ans.upload_bytes=upload_bytes;
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    if(ans.issse==1)gpt6_parse(&ans,ans.body,false);
    if(!ans.bodydelta.empty())gpt6_parse(&ans,ans.bodydelta,true);
    if(ans.change_response)gpt6_parse(&ans,"",ans.issse==2);//空串通知转换器结束并释放internal
    if(ans.httpcode/100==5||ans.httpcode==429)ans.stable=ans.httpcode+1000;
    if(ans.curlcode!=0)ans.stable=1000;
    if(ans.last_ns==0)ans.stable=3000;//没有响应体
    if(ans.info.empty()&&ans.curlcode!=0)ans.info=curl_error[0]?curl_error:curl_easy_strerror((CURLcode)ans.curlcode);
    if(ans.info.empty()&&ans.httpcode>=400)ans.info=ans.body;
    if(ans.used_tokens)ans.stable=ans.stable<=1?1/*正常*/:0/*有花费并且有问题，需要写日志人工看看*/;
    if(ans.send==0&&ans.stable==1&&(ans.append.size()||ans.finish_reason||strcmp(format,"image")==0||strcmp(format,"gemini")==0))ans.send=1;
    gpt6_flush(&ans);
    return ans;
}
string gpt6_request_model(http_para* a,json_const request,const string& format) {
    if(format!="gemini")return request["model"].valuestring();
    if(!a||!a->get)return string();
    string request_line(a->get,(size_t)a->n);
    size_t begin=request_line.find("/models/"),end=begin==string::npos?string::npos:request_line.find(":streamGenerateContent",begin);
    if(end==string::npos)return string();
    string model=request_line.substr(begin+8,end-begin-8);
    for(char c:model)if(!isalnum((unsigned char)c)&&c!='-'&&c!='_'&&c!='.')return string();
    return model;
}
static const set<string>completions_allow={"role","tool_calls","tool_call_id","content","name","function_call","refusal","audio","reasoning_content"};
static const set<string>responses_allow={"type","call_id","output","name","input","role","content","encrypted_content"};
static const set<string>claude_allow={"role","content"};
json_mut my_format(json_doc& doc,json_mut a,const string& format,int k){
    if(a.IsArray()){
        json_mut result=doc.make_array();
        for(json_arr_iter item(a);item.next();)result.push_back_nocpy(my_format(doc,item.value(),format,k-1));
        return result;
    }
    if(a.IsObject()){
        map<string,json_mut> items;
        for(json_obj_iter fields(a);fields.next();){
            json_mut item=fields.value();
            if(item.IsNull()||((item.IsArray()||item.IsObject())&&!item.size()))continue;
            string key=fields.key().valuestring();
            if(format=="completions"&&k==1){
                if(!completions_allow.count(key))continue;
            }
            if(format=="responses"&&k==1){
                if(!responses_allow.count(key))continue;
            }
            if(format=="claude"&&k==1){
                if(!claude_allow.count(key))continue;
                if(item.IsArray()&&!item.size())continue;
                if(item.IsNull())continue;
            }
            if(format=="claude" && k==-1) {
                if(key=="cache_control")continue;
                if(key=="caller")continue;
                if(a["type"]=="tool_use" && *a["id"].valuestring() && key=="input")continue;
            }
            if((k==1||k==-1)&&format=="claude"){
                if(key=="content"&&item.IsString()){
                    json_mut tmp=doc.parse("[{}]");
                    tmp[(size_t)0].insert("text",item.valuestring());
                    tmp[(size_t)0].insert("type","text");
                    items.insert_or_assign(key,tmp);
                    continue;
                }
            }
            json_mut tmp=my_format(doc,item,format,k-1);
            if(tmp.IsNull()||((tmp.IsArray()||tmp.IsObject())&&!tmp.size())||(tmp.IsString()&&!*tmp.valuestring()))continue;
            items.insert_or_assign(key,tmp);
        }
        json_mut result=doc.make_object();
        for(auto& item:items)result.insert_nocpy(doc.make(item.first),item.second);
        return result;
    }
    return doc.make(a);
}
