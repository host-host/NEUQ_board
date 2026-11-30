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
static const double C2R_MIN_MAX_TOKENS=16;//responses拒绝小于16的max_output_tokens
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
static void c2r_add(cppJSON& parts,const char* type,const char* key,const string& text){
    if(text.empty())return;
    cppJSON p("{}");
    p.insert("type",type);
    p.insert(key,text);
    parts.push_back(std::move(p));
}
//completions的content(字符串或parts数组) -> responses内容块数组；assistant的文本是output_text且不能带媒体
static cppJSON c2r_parts(const cppJSON& content,bool assistant){
    const char* text_type=assistant?"output_text":"input_text";
    cppJSON parts("[]");
    if(content.IsString()){
        c2r_add(parts,text_type,"text",content.valuestring());
        return parts;
    }
    for(cppJSON p:content){
        if(p.IsString()){
            c2r_add(parts,text_type,"text",p.valuestring());
            continue;
        }
        string type=p["type"];
        if(type=="text")c2r_add(parts,text_type,"text",p["text"].valuestring());
        else if(assistant){
            if(type=="refusal")c2r_add(parts,"refusal","refusal",p["refusal"].valuestring());
        }else if(type=="image_url"){//{image_url:{url,detail}} -> {image_url:url,detail}
            cppJSON iu=p["image_url"];
            cppJSON b("{\"type\":\"input_image\"}");
            b.insert("image_url",iu.IsString()?iu.valuestring():iu["url"].valuestring());
            if(iu["detail"].IsString())b.insert("detail",iu["detail"]);
            if(!b["image_url"].valuestring().empty())parts.push_back(std::move(b));
        }else if(type=="file"){//{file:{file_id/file_data/filename}} -> 拍平
            cppJSON b("{\"type\":\"input_file\"}");
            for(const char* k:{"file_id","file_data","filename"})if(p["file"][k].IsString())b.insert(k,p["file"][k]);
            if(b.size()>1)parts.push_back(std::move(b));
        }else if(type=="input_audio"&&p["input_audio"].IsObject()){
            cppJSON b("{\"type\":\"input_audio\"}");
            b.insert("input_audio",p["input_audio"]);
            parts.push_back(std::move(b));
        }
    }
    return parts;
}
static string c2r_args(const cppJSON& v){//工具参数统一成字符串，空的给"{}"
    if(v.IsString())return v.valuestring().find_first_not_of(" \t\r\n")==string::npos?"{}":v.valuestring();
    return v.IsObject()?v.stringify_Unformatted():string("{}");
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

void completions2responses_request(cppJSON& u,void*& internal,const char* model){
    completions2responses_clean(internal);
    c2r_state* st=new c2r_state();
    st->created=time(0);
    st->model=u["model"].valuestring();
    internal=st;
    //responses对配不上对的function_call/function_call_output直接400，先统计两边的id
    set<string> called,answered,custom;
    for(cppJSON m:u["messages"]){
        if(m["role"]=="tool")answered.insert(m["tool_call_id"].valuestring());
        else if(m["role"]=="function")answered.insert(m["name"].valuestring());//旧格式没有id，用函数名
        for(cppJSON tc:m["tool_calls"])called.insert(tc["id"].valuestring());
        if(!m["tool_calls"].size()&&m["function_call"].IsObject())called.insert(m["function_call"]["name"].valuestring());
    }
    called.erase("");
    answered.erase("");
    string instructions;
    cppJSON r("{}"),input("[]");
    bool leading=true;
    auto push_msg=[&](const string& role,cppJSON&& parts){
        if(!parts.size())return;
        cppJSON item("{\"type\":\"message\"}");
        item.insert("role",role);
        item.insert("content",std::move(parts));
        input.push_back(std::move(item));
    };
    auto push_call=[&](const string& id,const char* type,const string& name,const char* key,const string& text){
        if(!answered.count(id))return;
        cppJSON item("{}");
        item.insert("type",type);
        item.insert("call_id",id);
        item.insert("name",name);
        item.insert(key,text);
        input.push_back(std::move(item));
    };
    for(cppJSON m:u["messages"]){
        string role=m["role"];
        cppJSON content=m["content"];
        if((role=="system"||role=="developer")&&leading){//开头的system -> instructions；中途的原位保留，否则每轮改写前缀会打掉上游缓存
            for(cppJSON p:c2r_parts(content,false))if(p["text"].IsString())instructions+=(instructions.empty()?"":"\n\n")+p["text"].valuestring();
            continue;
        }
        leading=false;
        if(role=="tool"||role=="function"){//tool结果 -> 顶层的function_call_output条目
            string id=m[role=="tool"?"tool_call_id":"name"];
            if(!called.count(id))continue;
            cppJSON item("{}"),parts=c2r_parts(content,false);
            item.insert("type",custom.count(id)?"custom_tool_call_output":"function_call_output");
            item.insert("call_id",id);
            string text;
            bool media=false;
            for(cppJSON p:parts){
                if(p["text"].IsString())text+=(text.empty()?"":"\n")+p["text"].valuestring();
                else media=true;
            }
            if(media)item.insert("output",std::move(parts));//带图片/文件时用内容块数组，纯文本合并成字符串（中转普遍只认字符串）
            else item.insert("output",text);
            input.push_back(std::move(item));
        }else if(role=="assistant"){
            cppJSON parts=c2r_parts(content,true);
            c2r_add(parts,"refusal","refusal",m["refusal"].valuestring());
            push_msg(role,std::move(parts));
            //tool_calls从消息里"提升"为顶层的function_call条目
            for(cppJSON tc:m["tool_calls"]){
                string id=tc["id"];
                if(tc["type"]=="custom"){
                    custom.insert(id);
                    push_call(id,"custom_tool_call",tc["custom"]["name"].valuestring(),"input",tc["custom"]["input"].valuestring());
                }else push_call(id,"function_call",tc["function"]["name"].valuestring(),"arguments",c2r_args(tc["function"]["arguments"]));
            }
            cppJSON fc=m["function_call"];//旧格式
            if(!m["tool_calls"].size()&&fc.IsObject())push_call(fc["name"].valuestring(),"function_call",fc["name"].valuestring(),"arguments",c2r_args(fc["arguments"]));
        }else push_msg(role=="system"||role=="developer"?role:"user",c2r_parts(content,false));
    }
    if(u["model"].IsString())r.insert("model",u["model"].valuestring());
    if(!instructions.empty())r.insert("instructions",instructions);
    r.insert("input",std::move(input));
    cppJSON mt=u["max_completion_tokens"].IsNumber()?u["max_completion_tokens"]:u["max_tokens"];
    if(mt.IsNumber())r.insert("max_output_tokens",mt.valuedouble()<C2R_MIN_MAX_TOKENS?C2R_MIN_MAX_TOKENS:mt.valuedouble());
    for(const char* k:{"temperature","top_p","stream","metadata","user","service_tier","prompt_cache_key","prompt_cache_retention","safety_identifier"})if(u.has(k)&&!u[k].IsNull())r.insert(k,u[k]);
    //completions默认不在服务端留存，responses默认留存，用户没指定时按completions的语义来
    if(u["store"].IsBool())r.insert("store",u["store"]);
    else r.insert("store",false);
    //reasoning_effort -> reasoning.effort；认识的推理模型要摘要，否则拿不到reasoning_content（上游不允许摘要时用渠道append覆盖reasoning）
    cppJSON rs=u["reasoning"].IsObject()?u["reasoning"].clone():cppJSON("{}");
    if(u["reasoning_effort"].IsString())rs.insert("effort",u["reasoning_effort"]);
    if(!rs.has("summary")&&c2r_reasoning_model(model&&*model?model:st->model))rs.insert("summary","auto");
    if(rs.size())r.insert("reasoning",std::move(rs));
    //response_format -> text.format，json_schema的name/schema/strict拍平到format里
    cppJSON text("{}"),rf=u["response_format"];
    if(rf["type"]=="json_schema"&&rf["json_schema"].IsObject()){
        cppJSON f=rf["json_schema"].clone();
        f.insert("type","json_schema");
        text.insert("format",std::move(f));
    }else if(rf["type"]=="json_object")text.insert("format",cppJSON("{\"type\":\"json_object\"}"));
    if(u["verbosity"].IsString())text.insert("verbosity",u["verbosity"]);
    if(text.size())r.insert("text",std::move(text));
    //tools: {type:function,function:{name,description,parameters,strict}} -> {type:function,name,description,parameters,strict}
    cppJSON tools("[]");
    auto add_def=[&](const cppJSON& fn){
        if(!fn.IsObject()||fn["name"].valuestring().empty())return;
        cppJSON t("{\"type\":\"function\"}");
        t.insert("name",fn["name"].valuestring());
        if(fn["description"].IsString())t.insert("description",fn["description"].valuestring());//description:null会被严格上游拒绝
        t.insert("parameters",fn["parameters"].IsObject()?fn["parameters"].clone():cppJSON("{\"type\":\"object\",\"properties\":{}}"));
        //responses把省略的strict按true处理，可选参数会被强制输出；completions默认是false，显式写出来
        t.insert("strict",fn["strict"]==true);
        tools.push_back(std::move(t));
    };
    for(cppJSON t:u["tools"]){
        string type=t["type"];
        if(t["function"].IsObject())add_def(t["function"]);
        else if(type=="custom"&&t["custom"].IsObject()){//{type:custom,custom:{name,description,format}} -> 拍平
            cppJSON c=t["custom"].clone(),g=c["format"]["grammar"];
            c.insert("type","custom");
            if(!c["description"].IsString())c.erase("description");
            if(g.IsObject()){//format:{type:grammar,grammar:{syntax,definition}} -> format:{type:grammar,syntax,definition}
                cppJSON f=g.clone();
                f.insert("type","grammar");
                c.insert("format",std::move(f));
            }
            tools.push_back(std::move(c));
        }else if(!type.empty()&&type!="function"&&type!="custom")tools.push_back(t);//已经是responses写法的托管工具(web_search等)原样透传
    }
    for(cppJSON f:u["functions"])add_def(f);//旧格式
    if(tools.size()){//没有tools时严格上游不接受tool_choice和parallel_tool_calls
        r.insert("tools",std::move(tools));
        //tool_choice: {type:function,function:{name}} -> {type:function,name}，字符串形式(auto/none/required)两边一致
        cppJSON tc=u["tool_choice"];
        string tct=tc["type"];
        if((tct=="function"||tct=="custom")&&tc[tct].IsObject()){
            cppJSON choice("{}");
            choice.insert("type",tct);
            choice.insert("name",tc[tct]["name"].valuestring());
            r.insert("tool_choice",std::move(choice));
        }else if(tc&&!tc.IsNull())r.insert("tool_choice",tc);
        if(u["parallel_tool_calls"].IsBool())r.insert("parallel_tool_calls",u["parallel_tool_calls"]);
    }
    u.replace(r);
}

// ===== 响应转换 responses -> completions =====
static void c2r_meta(c2r_state* st,const cppJSON& rp){
    if(!rp["id"].valuestring().empty())st->id=rp["id"].valuestring();
    if(!rp["model"].valuestring().empty())st->model=rp["model"].valuestring();
    if(rp["created_at"].valuedouble()>0)st->created=(ll)rp["created_at"].valuedouble();
}
//responses的usage -> completions的usage，两边的input都含缓存
static cppJSON c2r_usage(const cppJSON& u){
    ll input=u["input_tokens"].valuedouble(),output=u["output_tokens"].valuedouble(),total=u["total_tokens"].valuedouble();
    cppJSON details=u["input_tokens_details"];
    cppJSON r("{\"prompt_tokens_details\":{},\"completion_tokens_details\":{}}");
    r.insert("prompt_tokens",(double)input);
    r.insert("completion_tokens",(double)output);
    r.insert("total_tokens",(double)(total?total:input+output));
    r["prompt_tokens_details"].insert("cached_tokens",details["cached_tokens"].valuedouble());
    if(details["cache_write_tokens"].IsNumber())r["prompt_tokens_details"].insert("cache_write_tokens",details["cache_write_tokens"]);
    r["completion_tokens_details"].insert("reasoning_tokens",u["output_tokens_details"]["reasoning_tokens"].valuedouble());
    return r;
}
//status/incomplete_details -> finish_reason（cc-switch map_responses_stop_reason）
static const char* c2r_finish(c2r_state* st,const cppJSON& rp){
    if(rp["status"]=="incomplete")return rp["incomplete_details"]["reason"]=="content_filter"?"content_filter":"length";
    return st->ntool?"tool_calls":"stop";//responses有工具调用时status仍是completed
}
//responses的各种错误形态 -> completions的 {error:{message,type,code,param}}，type供下游判断rate_limit_error/model_not_found切渠道
static cppJSON c2r_error(const cppJSON& src){
    cppJSON r("{\"error\":{}}");
    cppJSON e=r["error"];
    string code=src["code"].valuestring();
    e.insert("message",src.IsString()?src.valuestring():src["message"].IsString()?src["message"].valuestring():src.stringify_Unformatted());
    //response.failed里的error只有code和message，没有type
    e.insert("type",src["type"].IsString()&&!(src["type"]=="error")?src["type"].valuestring():code=="rate_limit_exceeded"?"rate_limit_error":code=="model_not_found"?"model_not_found":"upstream_error");
    e.insert("code",src["code"]);
    e.insert("param",src["param"]);
    return r;
}
//reasoning条目的文本：summary各段拼起来，没有摘要时取原始思考(reasoning_text)
static string c2r_summary(const cppJSON& item){
    string r;
    for(const char* k:{"summary","content"}){
        for(cppJSON p:item[k])if(!p["text"].valuestring().empty())r+=(r.empty()?"":"\n\n")+p["text"].valuestring();
        if(!r.empty())break;
    }
    return r;
}
//function_call/custom_tool_call -> completions的tool_call；head给出时带id和名字，index<0时不带index（非流式）
static cppJSON c2r_call(int index,bool custom,const cppJSON& head,const string& text){
    const char* k=custom?"custom":"function";
    cppJSON call("{}"),body("{}");
    if(index>=0)call.insert("index",(double)index);
    if(head){
        call.insert("id",head["call_id"].valuestring());
        call.insert("type",k);
        body.insert("name",head["name"].valuestring());
    }
    body.insert(custom?"input":"arguments",text);
    call.insert(k,std::move(body));
    return call;
}
static cppJSON c2r_chunk(c2r_state* st){
    cppJSON c("{}");
    c.insert("id",st->id);
    c.insert("object","chat.completion.chunk");
    c.insert("created",(double)st->created);
    c.insert("model",st->model);
    c.insert("choices",cppJSON("[{\"index\":0,\"delta\":{},\"finish_reason\":null}]"));
    return c;
}
//下游默认一行data只有一个JSON；一行上游事件变成多个chunk时中间自己补空行，最后一个的空行沿用上游的
static void c2r_emit(string& out,c2r_state* st,cppJSON& c){
    if(!st->role_sent)c["choices"][0]["delta"].insert("role","assistant");
    st->role_sent=true;
    if(!out.empty())out+="\n";
    out+="data: "+c.stringify_Unformatted()+"\n";
}
static void c2r_delta(string& out,c2r_state* st,const char* key,const string& text){
    if(text.empty())return;
    cppJSON c=c2r_chunk(st);
    c["choices"][0]["delta"].insert(key,text);
    c2r_emit(out,st,c);
}
static void c2r_reasoning(string& out,c2r_state* st,const string& text){
    if(text.empty())return;
    c2r_delta(out,st,"reasoning_content",st->sep?"\n\n"+text:text);//摘要的各段之间补空行
    st->reasoned=true;
    st->sep=false;
}
static void c2r_call_delta(string& out,c2r_state* st,int index,bool custom,const cppJSON& head,const string& text){
    cppJSON c=c2r_chunk(st);
    c["choices"][0]["delta"].insert("tool_calls",cppJSON("[]"));
    c["choices"][0]["delta"]["tool_calls"].push_back(c2r_call(index,custom,head,text));
    c2r_emit(out,st,c);
}
//output条目：added时登记工具调用；done或终态时补发没有以增量形式出现过的内容（有的上游不发delta，或参数只在done里给全）
static void c2r_item_event(string& out,c2r_state* st,const string& key,const cppJSON& item,bool done){
    c2r_item& it=st->items[key];
    if(it.done)return;
    it.done=done;
    string type=item["type"];
    bool custom=type=="custom_tool_call";
    if(type=="function_call"||custom){
        string text=item[custom?"input":"arguments"];
        bool fresh=it.tool<0,late=done&&!it.args&&!text.empty();
        if(fresh)it.tool=st->ntool++;
        if(fresh||late)c2r_call_delta(out,st,it.tool,custom,fresh?item:cppJSON(),late?text:string());
        if(late)it.args=true;
    }else if(!done)return;
    else if(type=="message"){
        if(!it.text)for(cppJSON p:item["content"]){
            if(p["type"]=="output_text")c2r_delta(out,st,"content",p["text"].valuestring());
            else if(p["type"]=="refusal")c2r_delta(out,st,"refusal",p["refusal"].valuestring());
        }
    }else if(type=="reasoning"&&!it.reasoning){
        st->sep=st->reasoned;
        c2r_reasoning(out,st,c2r_summary(item));
    }
    //web_search_call等托管工具的条目completions无对应，丢弃
}
static string c2r_key(const cppJSON& a){
    if(a["output_index"].IsNumber())return to_string((ll)a["output_index"].valuedouble());
    return a["item_id"].IsString()?a["item_id"].valuestring():a["item"]["id"].valuestring();
}
//一行SSE（responses格式）-> 若干行 data:（completions格式）
static void c2r_sse_line(string& resp,c2r_state* st){
    if(resp.compare(0,6,"event:")==0){resp.clear();return;}//completions没有event行
    if(resp.compare(0,5,"data:")!=0)return;//空行原样保留，作为事件分隔
    cppJSON a(resp.c_str()+5);
    resp.clear();
    if(st->done||!a.IsObject())return;//中转自己加的[DONE]等，结束标记统一在终态事件里发
    string type=a["type"],delta=a["delta"].valuestring(),key=c2r_key(a);
    cppJSON rp=a["response"];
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
        c2r_call_delta(resp,st,it.tool,type=="response.custom_tool_call_input.delta",cppJSON(),delta);
    }else if(type=="response.completed"||type=="response.incomplete"){//结束原因+完整usage合并到同一个chunk
        c2r_meta(st,rp);
        int i=0;
        for(cppJSON item:rp["output"]){//整个流没发过的条目在这里补发
            string k=to_string(i++),id=item["id"];
            c2r_item_event(resp,st,!st->items.count(k)&&st->items.count(id)?id:k,item,true);
        }
        cppJSON c=c2r_chunk(st);
        c["choices"][0].insert("finish_reason",c2r_finish(st,rp));
        c.insert("usage",c2r_usage(rp["usage"]));
        c2r_emit(resp,st,c);
        resp+="\ndata: [DONE]\n\n";
        st->done=true;
    }else if(type=="response.failed"||type=="error"){
        cppJSON e=type=="error"?a["error"]:rp["error"];
        resp="data: "+c2r_error(e.IsObject()?e:type=="error"?cppJSON(a.a,false):rp).stringify_Unformatted()+"\n";
        st->done=true;
    }
    //content_part.added/output_text.done等不输出
}
//非流式 response -> chat.completion
static void c2r_whole(string& resp,c2r_state* st){
    cppJSON a(resp.c_str());
    if(!a.IsObject())return;
    if(a["error"]&&!a["error"].IsNull()){//status=failed时error也在这里
        resp=c2r_error(a["error"]).stringify_Unformatted();
        return;
    }
    if(!a["output"].IsArray())return;
    c2r_meta(st,a);
    string text,refusal,reasoning;
    cppJSON calls("[]");
    for(cppJSON item:a["output"]){
        string type=item["type"];
        bool custom=type=="custom_tool_call";
        if(type=="message")for(cppJSON p:item["content"]){
            if(p["type"]=="output_text")text+=p["text"].valuestring();
            else if(p["type"]=="refusal")refusal+=p["refusal"].valuestring();
        }else if(type=="reasoning"){
            string t=c2r_summary(item);
            if(!t.empty())reasoning+=(reasoning.empty()?"":"\n\n")+t;
        }else if(type=="function_call"||custom){
            calls.push_back(c2r_call(-1,custom,item,custom?item["input"].valuestring():c2r_args(item["arguments"])));
            st->ntool++;
        }
    }
    cppJSON msg("{\"role\":\"assistant\"}");
    if(text.empty()&&(calls.size()||!refusal.empty()))msg.insert("content",(const char*)0);
    else msg.insert("content",text);
    if(!refusal.empty())msg.insert("refusal",refusal);
    if(!reasoning.empty())msg.insert("reasoning_content",reasoning);
    if(calls.size())msg.insert("tool_calls",std::move(calls));
    cppJSON r("{}");
    r.insert("id",st->id);
    r.insert("object","chat.completion");
    r.insert("created",(double)st->created);
    r.insert("model",st->model);
    cppJSON choice("{\"index\":0}");
    choice.insert("message",std::move(msg));
    choice.insert("finish_reason",c2r_finish(st,a));
    r.insert("choices",cppJSON("[]"));
    r["choices"].push_back(std::move(choice));
    r.insert("usage",c2r_usage(a["usage"]));
    resp=r.stringify_Unformatted();
}

void completions2responses_response(string& resp,void* internal,bool issse){
    c2r_state local;
    c2r_state* st=internal?(c2r_state*)internal:&local;
    if(!st->created)st->created=time(0);
    if(issse)c2r_sse_line(resp,st);
    else c2r_whole(resp,st);
}

void completions2responses_clean(void* internal){
    delete (c2r_state*)internal;
}
