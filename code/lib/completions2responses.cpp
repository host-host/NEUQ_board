#include "completions2responses.h"
#include <cctype>
#include <cstdlib>
#include <ctime>
#include <map>
#include <set>
#include <string>
using namespace std;
#define ll long long
//completions侧的读法同completions2claude.cpp，responses侧规则参考 cc-switch proxy/providers/transform_responses.rs、streaming_responses.rs
//（cc-switch里是Anthropic<->Responses，这里取它responses那一侧）
//与原生completions的差异：
//1.stop、n、seed、logit_bias、logprobs、presence_penalty、frequency_penalty在responses里没有对应，丢弃
//2.历史里的reasoning_content没有对应的reasoning条目id和密文，无法回传，丢弃
//3.responses要求工具调用和工具结果成对出现，配不上对的调用/结果丢弃
static const int C2R_MIN_MAX_TOKENS=16;//responses拒绝小于16的max_output_tokens
struct c2r_item{
    int tool=-1;//completions tool_calls index，-1表示还没下发过
    bool text=false,reasoning=false,args=false,done=false;//该条目是否已经以增量形式下发过正文/思考/参数，是否已收尾
};
struct c2r_state{
    string id="chatcmpl-c2r",model;
    ll created=0;
    int ntool=0;
    bool role_sent=false,reasoned=false,sep=false,done=false;
    map<string,c2r_item> items;//output_index(没有时用条目id) -> 条目状态
};

// ===== 请求转换 completions -> responses =====
static void c2r_add(json_mut& parts,const char* type,const char* key,const string& text){
    json_doc& doc=*parts.f;
    if(text.empty())return;
    json_mut p=doc.make_object();
    p.put("type",type);
    p.put(key,text);
    parts.push_back_nocpy(p);
}
//completions的content(字符串或parts数组) -> responses内容块数组；assistant的文本是output_text且不能带媒体
static json_mut c2r_parts(const json_mut& content,bool assistant){
    json_doc& doc=*content.f;
    const char* text_type=assistant?"output_text":"input_text";
    json_mut parts=doc.make_array();
    if(content.IsString()){
        c2r_add(parts,text_type,"text",content.valuestring());
        return parts;
    }
    for(json_arr_iter parts_iter(content);parts_iter.next();){
        json_mut p=parts_iter.value();
        if(p.IsString()){
            c2r_add(parts,text_type,"text",p.valuestring());
            continue;
        }
        string type=p["type"].valuestring();
        if(type=="text")c2r_add(parts,text_type,"text",p["text"].valuestring());
        else if(assistant){
            if(type=="refusal")c2r_add(parts,"refusal","refusal",p["refusal"].valuestring());
        }else if(type=="image_url"){//{image_url:{url,detail}} -> {image_url:url,detail}
            json_mut iu=p["image_url"];
            json_mut b=doc.parse("{\"type\":\"input_image\"}");
            b.put("image_url",iu.IsString()?iu.valuestring():iu["url"].valuestring());
            if(iu["detail"].IsString())b.put("detail",iu["detail"]);
            if(*b["image_url"].valuestring())parts.push_back_nocpy(b);
        }else if(type=="file"){//{file:{file_id/file_data/filename}} -> 拍平
            json_mut b=doc.parse("{\"type\":\"input_file\"}");
            for(const char* k:{"file_id","file_data","filename"})if(p["file"][k].IsString())b.put(k,p["file"][k]);
            if(b.size()>1)parts.push_back_nocpy(b);
        }else if(type=="input_audio"&&p["input_audio"].IsObject()){
            json_mut b=doc.parse("{\"type\":\"input_audio\"}");
            b.put("input_audio",p["input_audio"]);
            parts.push_back_nocpy(b);
        }
    }
    return parts;
}
static string c2r_args(const json_mut& v){//工具参数统一成字符串，空的给"{}"
    if(v.IsString())return string(v.valuestring()).find_first_not_of(" \t\r\n")==string::npos?"{}":v.valuestring();
    return v.IsObject()?v.stringify_string():string("{}");
}
//认识的推理模型：o系列、gpt-5及以后、codex-*，带前缀的名字(openai/x)按最后一段判断
static bool c2r_reasoning_model(string m){
    size_t p=m.rfind('/');
    if(p!=string::npos)m=m.substr(p+1);
    for(char& c:m)c=tolower((unsigned char)c);
    if(m.find("-chat")!=string::npos)return false;//gpt-5-chat-latest不是推理模型
    if(m.size()>1&&m[0]=='o'&&isdigit((unsigned char)m[1]))return true;
    if(m.compare(0,6,"codex-")==0)return true;
    return m.compare(0,4,"gpt-")==0&&m.size()>4&&isdigit((unsigned char)m[4])&&atoi(m.c_str()+4)>=5;
}

void completions2responses_request(json_mut& u,void*& internal,const char* model){
    json_doc& doc=*u.f;
    c2r_state* st=new c2r_state();
    st->created=time(0);
    st->model=u["model"].valuestring();
    internal=st;
    //responses对配不上对的function_call/function_call_output直接400，先统计两边的id
    set<string> called,answered,custom;
    for(json_arr_iter messages(u["messages"]);messages.next();){
        json_mut m=messages.value();
        if(m["role"]=="tool")answered.insert(m["tool_call_id"].valuestring());
        else if(m["role"]=="function")answered.insert(m["name"].valuestring());//旧格式没有id，用函数名
        for(json_arr_iter calls_iter(m["tool_calls"]);calls_iter.next();)called.insert(calls_iter.value()["id"].valuestring());
        if(!m["tool_calls"].size()&&m["function_call"].IsObject())called.insert(m["function_call"]["name"].valuestring());
    }
    called.erase("");
    answered.erase("");
    string instructions;
    json_mut r=doc.make_object(),input=doc.make_array();
    bool leading=true;
    auto push_msg=[&](const string& role,json_mut parts){
        if(!parts.size())return;
        json_mut item=doc.parse("{\"type\":\"message\"}");
        item.put("role",role);
        item.put_nocpy("content",parts);
        input.push_back_nocpy(item);
    };
    auto push_call=[&](const string& id,const char* type,const string& name,const char* key,const string& text){
        if(!answered.count(id))return;
        json_mut item=doc.make_object();
        item.put("type",type);
        item.put("call_id",id);
        item.put("name",name);
        item.put(key,text);
        input.push_back_nocpy(item);
    };
    for(json_arr_iter messages(u["messages"]);messages.next();){
        json_mut m=messages.value();
        string role=m["role"].valuestring();
        json_mut content=m["content"];
        if((role=="system"||role=="developer")&&leading){//开头的system -> instructions；中途的原位保留，否则每轮改写前缀会打掉上游缓存
            for(json_arr_iter parts_iter(c2r_parts(content,false));parts_iter.next();)if(parts_iter.value()["text"].IsString())instructions+=(instructions.empty()?"":"\n\n")+string(parts_iter.value()["text"].valuestring());
            continue;
        }
        leading=false;
        if(role=="tool"||role=="function"){//tool结果 -> 顶层的function_call_output条目
            string id=m[role=="tool"?"tool_call_id":"name"].valuestring();
            if(!called.count(id))continue;
            json_mut item=doc.make_object(),parts=c2r_parts(content,false);
            item.put("type",custom.count(id)?"custom_tool_call_output":"function_call_output");
            item.put("call_id",id);
            string text;
            bool media=false;
            for(json_arr_iter parts_iter(parts);parts_iter.next();){
                json_mut p=parts_iter.value();
                if(p["text"].IsString())text+=(text.empty()?"":"\n")+string(p["text"].valuestring());
                else media=true;
            }
            if(media)item.put_nocpy("output",parts);//带图片/文件时用内容块数组，纯文本合并成字符串（中转普遍只认字符串）
            else item.put("output",text);
            input.push_back_nocpy(item);
        }else if(role=="assistant"){
            json_mut parts=c2r_parts(content,true);
            c2r_add(parts,"refusal","refusal",m["refusal"].valuestring());
            push_msg(role,std::move(parts));
            //tool_calls从消息里"提升"为顶层的function_call条目
            for(json_arr_iter calls_iter(m["tool_calls"]);calls_iter.next();){
                json_mut tc=calls_iter.value();
                string id=tc["id"].valuestring();
                if(tc["type"]=="custom"){
                    custom.insert(id);
                    push_call(id,"custom_tool_call",tc["custom"]["name"].valuestring(),"input",tc["custom"]["input"].valuestring());
                }else push_call(id,"function_call",tc["function"]["name"].valuestring(),"arguments",c2r_args(tc["function"]["arguments"]));
            }
            json_mut fc=m["function_call"];//旧格式
            if(!m["tool_calls"].size()&&fc.IsObject())push_call(fc["name"].valuestring(),"function_call",fc["name"].valuestring(),"arguments",c2r_args(fc["arguments"]));
        }else push_msg(role=="system"||role=="developer"?role:"user",c2r_parts(content,false));
    }
    if(u["model"].IsString())r.put("model",u["model"].valuestring());
    if(!instructions.empty())r.put("instructions",instructions);
    r.put_nocpy("input",input);
    json_mut mt=u["max_completion_tokens"].IsNumber()?u["max_completion_tokens"]:u["max_tokens"];
    if(mt.IsNumber()){
        if(mt.valuedouble()<C2R_MIN_MAX_TOKENS)r.put("max_output_tokens",C2R_MIN_MAX_TOKENS);
        else r.put("max_output_tokens",mt);
    }
    for(const char* k:{"temperature","top_p","stream","metadata","user","service_tier","prompt_cache_key","prompt_cache_retention","safety_identifier"})if(u.has(k)&&!u[k].IsNull())r.put(k,u[k]);
    //completions默认不在服务端留存，responses默认留存，用户没指定时按completions的语义来
    if(u["store"].IsBool())r.put("store",u["store"]);
    else r.put("store",false);
    //reasoning_effort -> reasoning.effort；认识的推理模型要摘要，否则拿不到reasoning_content（上游不允许摘要时用渠道append覆盖reasoning）
    json_mut rs=u["reasoning"].IsObject()?u["reasoning"].clone():doc.make_object();
    if(u["reasoning_effort"].IsString())rs.put("effort",u["reasoning_effort"]);
    if(!rs.has("summary")&&c2r_reasoning_model(model&&*model?model:st->model))rs.put("summary","auto");
    if(rs.size())r.put_nocpy("reasoning",rs);
    //response_format -> text.format，json_schema的name/schema/strict拍平到format里
    json_mut text=doc.make_object(),rf=u["response_format"];
    if(rf["type"]=="json_schema"&&rf["json_schema"].IsObject()){
        json_mut f=rf["json_schema"].clone();
        f.put("type","json_schema");
        text.put_nocpy("format",f);
    }else if(rf["type"]=="json_object")text.put_nocpy("format",doc.parse("{\"type\":\"json_object\"}"));
    if(u["verbosity"].IsString())text.put("verbosity",u["verbosity"]);
    if(text.size())r.put_nocpy("text",text);
    //tools: {type:function,function:{name,description,parameters,strict}} -> {type:function,name,description,parameters,strict}
    json_mut tools=doc.make_array();
    auto add_def=[&](const json_mut& fn){
        if(!fn.IsObject()||!*fn["name"].valuestring())return;
        json_mut t=doc.parse("{\"type\":\"function\"}");
        t.put("name",fn["name"].valuestring());
        if(fn["description"].IsString())t.put("description",fn["description"].valuestring());//description:null会被严格上游拒绝
        t.put_nocpy("parameters",fn["parameters"].IsObject()?fn["parameters"].clone():doc.parse("{\"type\":\"object\",\"properties\":{}}"));
        //responses把省略的strict按true处理，可选参数会被强制输出；completions默认是false，显式写出来
        t.put("strict",fn["strict"]==true);
        tools.push_back_nocpy(t);
    };
    for(json_arr_iter tools_iter(u["tools"]);tools_iter.next();){
        json_mut t=tools_iter.value();
        string type=t["type"].valuestring();
        if(t["function"].IsObject())add_def(t["function"]);
        else if(type=="custom"&&t["custom"].IsObject()){//{type:custom,custom:{name,description,format}} -> 拍平
            json_mut c=t["custom"].clone(),g=c["format"]["grammar"];
            c.put("type","custom");
            if(!c["description"].IsString())c.erase("description");
            if(g.IsObject()){//format:{type:grammar,grammar:{syntax,definition}} -> format:{type:grammar,syntax,definition}
                json_mut f=g.clone();
                f.put("type","grammar");
                c.put_nocpy("format",f);
            }
            tools.push_back_nocpy(c);
        }else if(!type.empty()&&type!="function"&&type!="custom")tools.push_back(t);//已经是responses写法的托管工具(web_search等)原样透传
    }
    for(json_arr_iter functions(u["functions"]);functions.next();)add_def(functions.value());//旧格式
    if(tools.size()){//没有tools时严格上游不接受tool_choice和parallel_tool_calls
        r.put_nocpy("tools",tools);
        //tool_choice: {type:function,function:{name}} -> {type:function,name}，字符串形式(auto/none/required)两边一致
        json_mut tc=u["tool_choice"];
        string tct=tc["type"].valuestring();
        if((tct=="function"||tct=="custom")&&tc[tct].IsObject()){
            json_mut choice=doc.make_object();
            choice.put("type",tct);
            choice.put("name",tc[tct]["name"].valuestring());
            r.put_nocpy("tool_choice",choice);
        }else if(tc&&!tc.IsNull())r.put("tool_choice",tc);
        if(u["parallel_tool_calls"].IsBool())r.put("parallel_tool_calls",u["parallel_tool_calls"]);
    }
    u.replace_nocpy(r);
}

// ===== 响应转换 responses -> completions =====
static void c2r_meta(c2r_state* st,const json_mut& rp){
    if(*rp["id"].valuestring())st->id=rp["id"].valuestring();
    if(*rp["model"].valuestring())st->model=rp["model"].valuestring();
    if(rp["created_at"].valuedouble()>0)st->created=(ll)rp["created_at"].valuedouble();
}
//responses的usage -> completions的usage，两边的input都含缓存
static json_mut c2r_usage(const json_mut& u){
    json_doc& doc=*u.f;
    ll input=u["input_tokens"].valuedouble(),output=u["output_tokens"].valuedouble(),total=u["total_tokens"].valuedouble();
    json_mut details=u["input_tokens_details"];
    json_mut r=doc.parse("{\"prompt_tokens_details\":{},\"completion_tokens_details\":{}}");
    r.put("prompt_tokens",input);
    r.put("completion_tokens",output);
    r.put("total_tokens",(total?total:input+output));
    r["prompt_tokens_details"].put("cached_tokens",details["cached_tokens"].valueint());
    if(details["cache_write_tokens"].IsNumber())r["prompt_tokens_details"].put("cache_write_tokens",details["cache_write_tokens"]);
    r["completion_tokens_details"].put("reasoning_tokens",u["output_tokens_details"]["reasoning_tokens"].valueint());
    return r;
}
//status/incomplete_details -> finish_reason（cc-switch map_responses_stop_reason）
static const char* c2r_finish(c2r_state* st,const json_mut& rp){
    if(rp["status"]=="incomplete")return rp["incomplete_details"]["reason"]=="content_filter"?"content_filter":"length";
    return st->ntool?"tool_calls":"stop";//responses有工具调用时status仍是completed
}
//responses的各种错误形态 -> completions的 {error:{message,type,code,param}}，type供下游判断rate_limit_error/model_not_found切渠道
static json_mut c2r_error(const json_mut& src){
    json_doc& doc=*src.f;
    json_mut r=doc.parse("{\"error\":{}}");
    json_mut e=r["error"];
    string code=src["code"].valuestring();
    e.put("message",src.IsString()?src.valuestring():src["message"].IsString()?src["message"].valuestring():src.stringify_string());
    //response.failed里的error只有code和message，没有type
    e.put("type",src["type"].IsString()&&!(src["type"]=="error")?src["type"].valuestring():code=="rate_limit_exceeded"?"rate_limit_error":code=="model_not_found"?"model_not_found":"upstream_error");
    e.put_nocpy("code",src["code"]?src["code"].clone():doc.make_null());
    e.put_nocpy("param",src["param"]?src["param"].clone():doc.make_null());
    return r;
}
//reasoning条目的文本：summary各段拼起来，没有摘要时取原始思考(reasoning_text)
static string c2r_summary(const json_mut& item){
    string r;
    for(const char* k:{"summary","content"}){
        for(json_arr_iter parts_iter(item[k]);parts_iter.next();)if(*parts_iter.value()["text"].valuestring())r+=(r.empty()?"":"\n\n")+string(parts_iter.value()["text"].valuestring());
        if(!r.empty())break;
    }
    return r;
}
//function_call/custom_tool_call -> completions的tool_call；head给出时带id和名字，index<0时不带index（非流式）
static json_mut c2r_call(int index,bool custom,const json_mut& head,const string& text){
    json_doc& doc=*head.f;
    const char* k=custom?"custom":"function";
    json_mut call=doc.make_object(),body=doc.make_object();
    if(index>=0)call.put("index",index);
    if(head){
        call.put("id",head["call_id"].valuestring());
        call.put("type",k);
        body.put("name",head["name"].valuestring());
    }
    body.put(custom?"input":"arguments",text);
    call.put_nocpy(k,body);
    return call;
}
static json_mut c2r_chunk(json_doc& doc,c2r_state* st){
    json_mut c=doc.make_object();
    c.put("id",st->id);
    c.put("object","chat.completion.chunk");
    c.put("created",st->created);
    c.put("model",st->model);
    c.put_nocpy("choices",doc.parse("[{\"index\":0,\"delta\":{},\"finish_reason\":null}]"));
    return c;
}
//下游默认一行data只有一个JSON；一行上游事件变成多个chunk时中间自己补空行，最后一个的空行沿用上游的
static void c2r_emit(string& out,c2r_state* st,json_mut& c){
    if(!st->role_sent)c["choices"][(size_t)0]["delta"].put("role","assistant");
    st->role_sent=true;
    if(!out.empty())out+="\n";
    out+="data: "+c.stringify_string()+"\n";
}
static void c2r_delta(string& out,c2r_state* st,const char* key,const string& text){
    json_doc doc;
    if(text.empty())return;
    json_mut c=c2r_chunk(doc,st);
    c["choices"][(size_t)0]["delta"].put(key,text);
    c2r_emit(out,st,c);
}
static void c2r_reasoning(string& out,c2r_state* st,const string& text){
    if(text.empty())return;
    c2r_delta(out,st,"reasoning_content",st->sep?"\n\n"+text:text);//摘要的各段之间补空行
    st->reasoned=true;
    st->sep=false;
}
static void c2r_call_delta(string& out,c2r_state* st,int index,bool custom,const json_mut& head,const string& text){
    json_doc& doc=*head.f;
    json_mut c=c2r_chunk(doc,st);
    c["choices"][(size_t)0]["delta"].put_nocpy("tool_calls",doc.make_array());
    c["choices"][(size_t)0]["delta"]["tool_calls"].push_back_nocpy(c2r_call(index,custom,head,text));
    c2r_emit(out,st,c);
}
//output条目：added时登记工具调用；done或终态时补发没有以增量形式出现过的内容（有的上游不发delta，或参数只在done里给全）
static void c2r_item_event(string& out,c2r_state* st,const string& key,const json_mut& item,bool done){
    json_doc& doc=*item.f;
    c2r_item& it=st->items[key];
    if(it.done)return;
    it.done=done;
    string type=item["type"].valuestring();
    bool custom=type=="custom_tool_call";
    if(type=="function_call"||custom){
        string text=item[custom?"input":"arguments"].valuestring();
        bool fresh=it.tool<0,late=done&&!it.args&&!text.empty();
        if(fresh)it.tool=st->ntool++;
        if(fresh||late)c2r_call_delta(out,st,it.tool,custom,fresh?item:json_mut{nullptr,&doc},late?text:string());
        if(late)it.args=true;
    }else if(!done)return;
    else if(type=="message"){
        if(!it.text)for(json_arr_iter parts_iter(item["content"]);parts_iter.next();){
            json_mut p=parts_iter.value();
            if(p["type"]=="output_text")c2r_delta(out,st,"content",p["text"].valuestring());
            else if(p["type"]=="refusal")c2r_delta(out,st,"refusal",p["refusal"].valuestring());
        }
    }else if(type=="reasoning"&&!it.reasoning){
        st->sep=st->reasoned;
        c2r_reasoning(out,st,c2r_summary(item));
    }
    //web_search_call等托管工具的条目completions无对应，丢弃
}
static string c2r_key(const json_mut& a){
    if(a["output_index"].IsNumber())return to_string((ll)a["output_index"].valuedouble());
    return a["item_id"].IsString()?a["item_id"].valuestring():a["item"]["id"].valuestring();
}
//一行SSE（responses格式）-> 若干行 data:（completions格式）
static void c2r_sse_line(string& resp,c2r_state* st){
    if(resp.compare(0,6,"event:")==0){resp.clear();return;}//completions没有event行
    if(resp.compare(0,5,"data:")!=0)return;//空行原样保留，作为事件分隔
    json_doc doc(resp.data()+5,resp.size()-5);
    json_mut a=doc;
    resp.clear();
    if(st->done||!a.IsObject())return;//中转自己加的[DONE]等，结束标记统一在终态事件里发
    string type=a["type"].valuestring(),delta=a["delta"].valuestring(),key=c2r_key(a);
    json_mut rp=a["response"];
    if(type=="response.created"||type=="response.in_progress")c2r_meta(st,rp);
    else if(type=="response.output_item.added"||type=="response.output_item.done")c2r_item_event(resp,st,key,a["item"],type=="response.output_item.done");
    else if(type=="response.output_text.delta"||type=="response.refusal.delta"){
        st->items[key].text=true;
        c2r_delta(resp,st,type=="response.refusal.delta"?"refusal":"content",delta);
    }else if(type=="response.reasoning_summary_part.added")st->sep=st->reasoned;
    else if(type=="response.reasoning_summary_text.delta"||type=="response.reasoning_text.delta"){
        st->items[key].reasoning=true;
        c2r_reasoning(resp,st,delta);
    }else if(type=="response.function_call_arguments.delta"||type=="response.custom_tool_call_input.delta"){
        c2r_item& it=st->items[key];
        if(it.tool<0||delta.empty())return;
        it.args=true;
        c2r_call_delta(resp,st,it.tool,type=="response.custom_tool_call_input.delta",json_mut{nullptr,&doc},delta);
    }else if(type=="response.completed"||type=="response.incomplete"){//结束原因+完整usage合并到同一个chunk
        c2r_meta(st,rp);
        int i=0;
        for(json_arr_iter items(rp["output"]);items.next();){//整个流没发过的条目在这里补发
            json_mut item=items.value();
            string k=to_string(i++),id=item["id"].valuestring();
            c2r_item_event(resp,st,!st->items.count(k)&&st->items.count(id)?id:k,item,true);
        }
        json_mut c=c2r_chunk(doc,st);
        c["choices"][(size_t)0].put("finish_reason",c2r_finish(st,rp));
        c.put_nocpy("usage",c2r_usage(rp["usage"]));
        c2r_emit(resp,st,c);
        resp+="\ndata: [DONE]\n\n";
        st->done=true;
    }else if(type=="response.failed"||type=="error"){
        json_mut e=type=="error"?a["error"]:rp["error"];
        resp="data: "+c2r_error(e.IsObject()?e:type=="error"?a:rp).stringify_string()+"\n";
        st->done=true;
    }
    //content_part.added/output_text.done等不输出
}
//非流式 response -> chat.completion
static void c2r_whole(string& resp,c2r_state* st){
    json_doc doc(resp.data(),resp.size());
    json_mut a=doc;
    if(!a.IsObject())return;
    if(a["error"]&&!a["error"].IsNull()){//status=failed时error也在这里
        resp=c2r_error(a["error"]).stringify_string();
        return;
    }
    if(!a["output"].IsArray())return;
    c2r_meta(st,a);
    string text,refusal,reasoning;
    json_mut calls=doc.make_array();
    for(json_arr_iter items(a["output"]);items.next();){
        json_mut item=items.value();
        string type=item["type"].valuestring();
        bool custom=type=="custom_tool_call";
        if(type=="message")for(json_arr_iter parts_iter(item["content"]);parts_iter.next();){
            json_mut p=parts_iter.value();
            if(p["type"]=="output_text")text+=p["text"].valuestring();
            else if(p["type"]=="refusal")refusal+=p["refusal"].valuestring();
        }else if(type=="reasoning"){
            string t=c2r_summary(item);
            if(!t.empty())reasoning+=(reasoning.empty()?"":"\n\n")+t;
        }else if(type=="function_call"||custom){
            calls.push_back_nocpy(c2r_call(-1,custom,item,custom?item["input"].valuestring():c2r_args(item["arguments"])));
            st->ntool++;
        }
    }
    json_mut msg=doc.parse("{\"role\":\"assistant\"}");
    if(text.empty()&&(calls.size()||!refusal.empty()))msg.put_nocpy("content",doc.make_null());
    else msg.put("content",text);
    if(!refusal.empty())msg.put("refusal",refusal);
    if(!reasoning.empty())msg.put("reasoning_content",reasoning);
    if(calls.size())msg.put_nocpy("tool_calls",calls);
    json_mut r=doc.make_object();
    r.put("id",st->id);
    r.put("object","chat.completion");
    r.put("created",st->created);
    r.put("model",st->model);
    json_mut choice=doc.parse("{\"index\":0}");
    choice.put_nocpy("message",msg);
    choice.put("finish_reason",c2r_finish(st,a));
    r.put_nocpy("choices",doc.make_array());
    r["choices"].push_back_nocpy(choice);
    r.put_nocpy("usage",c2r_usage(a["usage"]));
    resp=r.stringify_string();
}

void completions2responses_response(string& resp,void* internal,bool issse){
    c2r_state local;
    c2r_state* st=internal?(c2r_state*)internal:&local;
    bool end=resp.empty();//空串表示结束：流式输出收尾，然后释放internal
    if(!st->created)st->created=time(0);
    if(issse)c2r_sse_line(resp,st);
    else if(!end)c2r_whole(resp,st);
    if(end)delete (c2r_state*)internal;
}
