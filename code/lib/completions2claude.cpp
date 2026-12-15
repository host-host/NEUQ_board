#include "completions2claude.h"
#include <cctype>
#include <cstring>
#include <ctime>
#include <map>
#include <set>
#include <string>
#include <vector>
using namespace std;
#define ll long long
//映射规则参考 cc-switch proxy/providers/transform.rs(anthropic_to_openai/openai_to_anthropic)、streaming.rs，这里取反方向
//请求侧的历史清理、thinking开关规则参考 transform_codex_anthropic.rs（Responses->Anthropic，与本文件同方向）
static const int C2C_DEFAULT_MAX_TOKENS=128000;//claude必填，用户未给时的默认值，可用渠道append覆盖
struct c2c_state{
    string id,model;
    ll created=0;
    ll input=0,cache_read=0,cache_creation=0,output=0;
    int ntool=0;
    map<int,int> tool_index;//claude content block index -> completions tool_calls index
};

// ===== 请求转换 completions -> claude =====
static bool c2c_meaningful(const string& s){//cc-switch is_meaningful_text
    return s.find_first_not_of(" \t\r\n")!=string::npos;
}
static void c2c_add_text(json_mut& blocks,const string& text,const json_mut& cc){
    json_doc& doc=*blocks.f;
    if(!c2c_meaningful(text))return;//claude拒绝空或纯空白的text块
    json_mut b=doc.parse("{\"type\":\"text\"}");
    b.put("text",text);
    if(cc.IsObject())b.put("cache_control",cc);//保留客户端的缓存标记
    blocks.push_back_nocpy(b);
}
static void c2c_add_image(json_mut& blocks,const string& url,const json_mut& cc){
    json_doc& doc=*blocks.f;
    if(url.empty())return;
    json_mut b=doc.parse("{\"type\":\"image\",\"source\":{}}");
    json_mut src=b["source"];
    if(url.compare(0,5,"data:")==0){//data:image/png;base64,xxxx
        size_t pos=url.find(";base64,");
        if(pos==string::npos)return;
        src.put("type","base64");
        src.put("media_type",url.substr(5,pos-5));
        src.put("data",url.substr(pos+8));
    }else{
        src.put("type","url");
        src.put("url",url);
    }
    if(cc.IsObject())b.put("cache_control",cc);
    blocks.push_back_nocpy(b);
}
//completions的content(字符串或parts数组) -> claude content块数组
static json_mut c2c_blocks(const json_mut& content){
    json_doc& doc=*content.f;
    json_mut blocks=doc.make_array();
    if(content.IsString()){
        c2c_add_text(blocks,content.valuestring(),json_mut{nullptr,&doc});
        return blocks;
    }
    for(json_arr_iter parts_iter(content);parts_iter.next();){
        json_mut p=parts_iter.value();
        if(p.IsString()){
            c2c_add_text(blocks,p.valuestring(),json_mut{nullptr,&doc});
            continue;
        }
        string type=p["type"].valuestring();
        if(type=="text")c2c_add_text(blocks,p["text"].valuestring(),p["cache_control"]);
        else if(type=="image_url"){
            json_mut iu=p["image_url"];
            c2c_add_image(blocks,iu.IsString()?iu.valuestring():iu["url"].valuestring(),p["cache_control"]);
        }
        //input_audio/file 等claude不支持，丢弃
    }
    return blocks;
}
//追加一个块，若上一条消息同角色则合并（并行工具的多个tool_result必须在同一条user消息里）
static void c2c_push_block(json_mut& msgs,const string& role,json_mut block){
    json_doc& doc=*msgs.f;
    int n=msgs.size();
    if(n){
        json_mut last=msgs[n-1];
        if(last["role"]==role){
            last["content"].push_back_nocpy(block);
            return;
        }
    }
    json_mut m=doc.make_object();
    m.put("role",role);
    m.put_nocpy("content",doc.make_array());
    m["content"].push_back_nocpy(block);
    msgs.push_back_nocpy(m);
}
// ----- 历史清理（cc-switch transform_codex_anthropic.rs 同名逻辑） -----
static vector<string> c2c_ids(const json_mut& m,const char* type,const char* field){
    vector<string> r;
    for(json_arr_iter blocks_iter(m["content"]);blocks_iter.next();)if(blocks_iter.value()["type"]==type)r.push_back(blocks_iter.value()[field].valuestring());
    return r;
}
//mode 0:去掉tool_result块  mode 1:tool_result块排到最前（claude要求tool_result先于text/image）
static void c2c_filter_blocks(json_mut message,int mode){
    json_mut content=message["content"],results=message.f->make_array();
    for(json_arr_iter blocks(content);blocks.next();){
        if(!(blocks.value()["type"]=="tool_result"))continue;
        json_mut result=blocks.erase();
        if(mode==1)results.push_front_nocpy(result);
    }
    while(results.size())content.push_front_nocpy(results.pop_front());
}
//assistant的tool_use必须在紧随其后的user消息里全部有对应tool_result，否则整轮丢弃；孤立的tool_result也丢弃
static void c2c_drop_incomplete_tool_turns(json_mut& msgs){
    json_doc& doc=*msgs.f;
    json_mut out=doc.make_array();
    while(msgs.size()){
        json_mut m=msgs.pop_front();
        vector<string> uses=m["role"]=="assistant"?c2c_ids(m,"tool_use","id"):vector<string>();
        if(!uses.empty()){
            json_mut next=msgs[(size_t)0];
            bool paired=next["role"]=="user";
            vector<string> res=paired?c2c_ids(next,"tool_result","tool_use_id"):vector<string>();
            set<string> su(uses.begin(),uses.end()),sr(res.begin(),res.end());
            bool complete=paired&&!su.count("")&&!sr.count("")&&su.size()==uses.size()&&sr.size()==res.size()&&su==sr;
            if(complete){
                out.push_back_nocpy(m);
                out.push_back_nocpy(msgs.pop_front());
            }else if(paired){
                msgs.pop_front();
                c2c_filter_blocks(next,0);
                if(next["content"].size())out.push_back_nocpy(next);
            }
            continue;
        }
        if(m["role"]=="user")c2c_filter_blocks(m,0);
        if(m["content"].size())out.push_back_nocpy(m);
    }
    msgs=out;
}
static void c2c_drop_empty(json_mut& msgs){
    for(json_arr_iter messages(msgs);messages.next();)if(!messages.value()["content"].size())messages.erase();
}
static void c2c_ensure_leading_user(json_mut& msgs){//claude要求第一条是user
    json_doc& doc=*msgs.f;
    if(!msgs.size()||msgs[(size_t)0]["role"]=="user")return;
    msgs.push_front_nocpy(doc.parse("{\"role\":\"user\",\"content\":[{\"type\":\"text\",\"text\":\"(continuing the conversation)\"}]}"));
}
static void c2c_trim_trailing_assistant(json_mut& msgs){//claude拒绝以空白结尾的assistant预填
    int n=msgs.size();
    if(!n)return;
    json_mut last=msgs[n-1];
    if(!(last["role"]=="assistant"))return;
    json_mut c=last["content"];
    int k=c.size();
    if(!k)return;
    json_mut b=c[k-1];
    if(!(b["type"]=="text"))return;
    string t=b["text"].valuestring();
    size_t e=t.find_last_not_of(" \t\r\n");
    if(e==string::npos)c.pop_back();
    else if(e+1!=t.size())b.put("text",t.substr(0,e+1));
}
//最后一轮是新的user提问才可开thinking；若是tool_result续写，紧邻的assistant必须带签名thinking块
static bool c2c_trailing_supports_thinking(const json_mut& msgs){
    int n=msgs.size();
    if(!n)return false;
    json_mut last=msgs[n-1];
    if(!(last["role"]=="user"))return false;
    vector<string> res=c2c_ids(last,"tool_result","tool_use_id");
    if(res.empty())return true;
    for(auto& id:res)if(id.empty())return false;
    if(n<2)return false;
    json_mut pa=msgs[n-2];
    if(!(pa["role"]=="assistant"))return false;
    bool has_signed=false;
    set<string> uses;
    for(json_arr_iter blocks_iter(pa["content"]);blocks_iter.next();){
        json_mut b=blocks_iter.value();
        string t=b["type"].valuestring();
        if(t=="thinking"||t=="redacted_thinking")has_signed=true;
        if(t=="tool_use")uses.insert(b["id"].valuestring());
    }
    if(!has_signed)return false;
    for(auto& id:res)if(!uses.count(id))return false;
    return true;
}
static void c2c_normalize(json_mut& msgs){
    for(json_arr_iter messages(msgs);messages.next();)if(messages.value()["role"]=="user")c2c_filter_blocks(messages.value(),1);
    c2c_drop_incomplete_tool_turns(msgs);
    c2c_drop_empty(msgs);
    c2c_ensure_leading_user(msgs);
    c2c_trim_trailing_assistant(msgs);
    c2c_drop_empty(msgs);
}
//effort -> claude档位（cc-switch codex_effort_to_anthropic），空串表示不认识
static string c2c_effort(string e){
    for(char& ch:e)ch=tolower((unsigned char)ch);
    if(e=="minimal"||e=="low")return "low";
    if(e=="medium")return "medium";
    if(e=="high")return "high";
    if(e=="xhigh"||e=="max"||e=="ultra")return "max";
    return "";
}

void completions2claude_request(json_mut& u,void*& internal){
    json_doc& doc=*u.f;
    c2c_state* st=new c2c_state();
    st->created=time(0);
    st->model=u["model"].valuestring();
    internal=st;
    json_mut r=doc.make_object(),system=doc.make_array(),msgs=doc.make_array();
    if(u["model"].IsString())r.put("model",u["model"].valuestring());
    for(json_arr_iter messages(u["messages"]);messages.next();){
        json_mut m=messages.value();
        string role=m["role"].valuestring();
        json_mut content=m["content"];
        if(role=="system"||role=="developer"){//claude的system在顶层
            json_mut b=c2c_blocks(content);
            while(b.size())system.push_back_nocpy(b.pop_front());
        }else if(role=="tool"||role=="function"){//tool结果 -> user消息里的tool_result块
            json_mut tr=doc.parse("{\"type\":\"tool_result\"}");
            tr.put("tool_use_id",m[role=="tool"?"tool_call_id":"name"].valuestring());
            json_mut b=c2c_blocks(content);
            if(b.size())tr.put_nocpy("content",b);
            c2c_push_block(msgs,"user",std::move(tr));
        }else if(role=="assistant"){
            //reasoning_content没有signature，claude无法回传thinking块，丢弃（cc-switch同样只在特定上游保留）
            json_mut b=c2c_blocks(content);
            while(b.size())c2c_push_block(msgs,"assistant",b.pop_front());
            auto add_tool=[&](const string& id,const json_mut& fn){
                json_mut tu=doc.parse("{\"type\":\"tool_use\"}");
                tu.put("id",id);
                tu.put("name",fn["name"].valuestring());
                json_mut args=fn["arguments"];
                json_mut input=args.IsObject()?args.clone():doc.parse(args.valuestring());
                if(!input.IsObject())input=doc.make_object();//解析失败给空对象
                tu.put_nocpy("input",input);
                c2c_push_block(msgs,"assistant",std::move(tu));
            };
            for(json_arr_iter calls_iter(m["tool_calls"]);calls_iter.next();)add_tool(calls_iter.value()["id"].valuestring(),calls_iter.value()["function"]);
            if(!m["tool_calls"].size()&&m["function_call"].IsObject())add_tool(m["function_call"]["name"].valuestring(),m["function_call"]);//旧格式
        }else{
            json_mut b=c2c_blocks(content);
            while(b.size())c2c_push_block(msgs,"user",b.pop_front());
        }
    }
    c2c_normalize(msgs);//去掉不完整的工具轮次、空消息，保证首条是user
    bool thinking_ok=c2c_trailing_supports_thinking(msgs);
    if(system.size())r.put_nocpy("system",system);
    r.put_nocpy("messages",msgs);
    json_mut mt=u["max_completion_tokens"].IsNumber()?u["max_completion_tokens"]:u["max_tokens"];
    for(const char* k:{"temperature","top_p","top_k","stream"})if(u.has(k)&&!u[k].IsNull())r.put(k,u[k]);
    if(u["stop"].IsString()&&*u["stop"].valuestring()){
        json_mut s=doc.make_array();
        s.push_back(u["stop"].valuestring());
        r.put_nocpy("stop_sequences",s);
    }else if(u["stop"].IsArray()&&u["stop"].size())r.put("stop_sequences",u["stop"]);
    if(u["user"].IsString()&&*u["user"].valuestring()){
        json_mut md=doc.make_object();
        md.put("user_id",u["user"].valuestring());
        r.put_nocpy("metadata",md);
    }
    //tools: {type:function,function:{name,description,parameters}} -> {name,description,input_schema}
    json_mut tools=doc.make_array();
    auto add_def=[&](const json_mut& fn){
        if(!fn.IsObject()||!*fn["name"].valuestring())return;
        json_mut ct=doc.make_object();
        ct.put("name",fn["name"].valuestring());
        if(fn["description"].IsString())ct.put("description",fn["description"].valuestring());
        json_mut schema=fn["parameters"].IsObject()&&fn["parameters"].size()?fn["parameters"].clone():doc.parse("{\"type\":\"object\",\"properties\":{}}");
        if(!(schema["type"]=="object"))schema.put("type","object");//claude要求根schema是object
        ct.put_nocpy("input_schema",schema);
        if(fn["strict"].IsBool())ct.put("strict",fn["strict"]);
        tools.push_back_nocpy(ct);
    };
    for(json_arr_iter tools_iter(u["tools"]);tools_iter.next();)add_def(tools_iter.value()["function"]);
    for(json_arr_iter functions(u["functions"]);functions.next();)add_def(functions.value());//旧格式
    //tool_choice: auto/required/none/{type:function,function:{name}} -> {type:auto/any/none/tool}
    json_mut tc=u["tool_choice"].IsNull()?json_mut{nullptr,&doc}:u["tool_choice"],choice{nullptr,&doc};
    string tcs=tc.IsString()?tc.valuestring():tc["type"].valuestring();
    if(tcs=="auto")choice=doc.parse("{\"type\":\"auto\"}");
    else if(tcs=="required")choice=doc.parse("{\"type\":\"any\"}");
    else if(tcs=="none")choice=doc.parse("{\"type\":\"none\"}");
    else if(tcs=="function"){
        choice=doc.parse("{\"type\":\"tool\"}");
        choice.put("name",tc["function"]["name"].valuestring());
    }else if(tc)choice=doc.parse("{\"type\":\"auto\"}");//不认识的形式降级为auto，避免400
    if(u["parallel_tool_calls"].IsBool()&&u["parallel_tool_calls"]==false&&tools.size()){
        if(!choice)choice=doc.parse("{\"type\":\"auto\"}");
        if(!(choice["type"]=="none"))choice.put("disable_parallel_tool_use",true);
    }
    if(tools.size()){//没有tools时claude不接受tool_choice
        r.put_nocpy("tools",tools);
        if(choice)r.put_nocpy("tool_choice",choice);
    }
    //thinking：优先透传客户端的thinking/output_config；否则reasoning_effort(或reasoning.effort) -> adaptive + output_config.effort
    //claude-5.x 不能关thinking（发disabled会400），所有"关闭"一律改成 adaptive+low（cc-switch thinking_cannot_be_disabled 同）
    const char* LOW="{\"effort\":\"low\"}";
    json_mut thinking{nullptr,&doc},oc{nullptr,&doc};
    if(u["thinking"].IsObject()){
        thinking=u["thinking"].clone();
        if(u["output_config"].IsObject())oc=u["output_config"].clone();
        if(thinking["type"]=="disabled"){
            thinking=doc.parse("{\"type\":\"adaptive\"}");
            oc=doc.parse(LOW);
        }
    }else{
        string raw=u["reasoning_effort"].IsString()?u["reasoning_effort"].valuestring():u["reasoning"]["effort"].valuestring();
        string effort=c2c_effort(raw);
        if(!effort.empty()){
            thinking=doc.parse("{\"type\":\"adaptive\"}");
            oc=doc.make_object();
            oc.put("effort",effort);
        }else if(raw=="none"){
            thinking=doc.parse("{\"type\":\"adaptive\"}");
            oc=doc.parse(LOW);
        }
        //不认识的effort不开thinking，保留采样参数（cc-switch同）
    }
    bool on=thinking.IsObject()&&!(thinking["type"]=="disabled");
    //工具续写轮即使没有签名thinking块也保持adaptive（关不掉），能否被上游接受待实测
    (void)thinking_ok;
    //开着thinking时claude不接受强制tool_choice(any/tool)：降级为auto，保留thinking和disable_parallel_tool_use
    string ct=r["tool_choice"]["type"].valuestring();
    if(on&&(ct=="any"||ct=="tool")){
        json_mut tcj=r["tool_choice"];
        tcj.put("type","auto");
        tcj.erase("name");
    }
    if(thinking)r.put_nocpy("thinking",thinking);
    if(oc)r.put_nocpy("output_config",oc);
    if(on){//开启thinking时claude不允许改采样参数（cc-switch同样去掉temperature/top_p）
        r.erase("temperature");
        r.erase("top_p");
        r.erase("top_k");
    }
    if(mt.IsNumber())r.put("max_tokens",mt);
    else r.put("max_tokens",C2C_DEFAULT_MAX_TOKENS);
    u.replace_nocpy(r);
}

// ===== 响应转换 claude -> completions =====
//stop_reason -> finish_reason（cc-switch map_stop_reason 的反方向）
static const char* c2c_finish(const string& r){
    if(r.empty())return 0;
    if(r=="max_tokens")return "length";
    if(r=="tool_use")return "tool_calls";
    if(r=="refusal")return "content_filter";
    return "stop";//end_turn/stop_sequence/pause_turn
}
static inline ll c2c_max(ll a,double b){return a<(ll)b?(ll)b:a;}
static void c2c_read_usage(c2c_state* st,const json_mut& usage){
    if(!usage.IsObject())return;
    st->input=c2c_max(st->input,usage["input_tokens"].valuedouble());
    st->cache_read=c2c_max(st->cache_read,usage["cache_read_input_tokens"].valuedouble());
    st->cache_creation=c2c_max(st->cache_creation,usage["cache_creation_input_tokens"].valuedouble());
    st->output=c2c_max(st->output,usage["output_tokens"].valuedouble());
}
//claude的input不含缓存，completions的prompt_tokens含缓存（与cc-switch build_anthropic_usage_json相反）
static json_mut c2c_usage(json_doc& doc,c2c_state* st){
    ll prompt=st->input+st->cache_read+st->cache_creation;
    json_mut u=doc.parse("{\"prompt_tokens_details\":{}}");
    u.put("prompt_tokens",prompt);
    u.put("completion_tokens",st->output);
    u.put("total_tokens",(prompt+st->output));
    u["prompt_tokens_details"].put("cached_tokens",st->cache_read);
    u["prompt_tokens_details"].put("cache_write_tokens",st->cache_creation);
    return u;
}
static json_mut c2c_chunk(json_doc& doc,c2c_state* st){
    json_mut c=doc.make_object();
    c.put("id",st->id);
    c.put("object","chat.completion.chunk");
    c.put("created",st->created);
    c.put("model",st->model);
    c.put_nocpy("choices",doc.parse("[{\"index\":0,\"delta\":{},\"finish_reason\":null}]"));
    return c;
}
static json_mut c2c_error(const json_mut& a){
    json_doc& doc=*a.f;
    json_mut e=doc.make_object();
    e.put("error",a["error"].IsObject()?a["error"]:a);//保留error.type，下游据此判断rate_limit_error等
    return e;
}
//一行SSE（claude格式）-> 最多一行 data:（completions格式），下游默认一行只有一个JSON
static void c2c_sse_line(string& resp,c2c_state* st){
    if(resp.compare(0,6,"event:")==0){resp.clear();return;}//completions没有event行
    if(resp.compare(0,6,"data: ")!=0)return;//空行原样保留，作为事件分隔
    json_doc doc(resp.data()+6,resp.size()-6);
    json_mut a=doc;
    if(!a.IsObject())return;
    string type=a["type"].valuestring();
    json_mut c{nullptr,&doc};
    if(type=="message_start"){
        json_mut m=a["message"];
        if(*m["id"].valuestring())st->id=m["id"].valuestring();
        if(*m["model"].valuestring())st->model=m["model"].valuestring();
        c2c_read_usage(st,m["usage"]);
        c=c2c_chunk(doc,st);
        c["choices"][(size_t)0]["delta"].put("role","assistant");
        c["choices"][(size_t)0]["delta"].put("content","");
    }else if(type=="content_block_start"){
        json_mut b=a["content_block"];
        string bt=b["type"].valuestring();
        if(bt=="tool_use"){
            int idx=st->ntool++;
            st->tool_index[(int)a["index"].valuedouble()]=idx;
            json_mut call=doc.parse("{\"type\":\"function\",\"function\":{\"arguments\":\"\"}}");
            call.put("index",idx);
            call.put("id",b["id"].valuestring());
            call["function"].put("name",b["name"].valuestring());
            c=c2c_chunk(doc,st);
            c["choices"][(size_t)0]["delta"].put_nocpy("tool_calls",doc.make_array());
            c["choices"][(size_t)0]["delta"]["tool_calls"].push_back_nocpy(call);
        }else if(bt=="text"&&*b["text"].valuestring()){
            c=c2c_chunk(doc,st);
            c["choices"][(size_t)0]["delta"].put("content",b["text"].valuestring());
        }else if(bt=="thinking"&&*b["thinking"].valuestring()){
            c=c2c_chunk(doc,st);
            c["choices"][(size_t)0]["delta"].put("reasoning_content",b["thinking"].valuestring());
        }
    }else if(type=="content_block_delta"){
        json_mut d=a["delta"];
        string dt=d["type"].valuestring();
        if(dt=="text_delta"){
            c=c2c_chunk(doc,st);
            c["choices"][(size_t)0]["delta"].put("content",d["text"].valuestring());
        }else if(dt=="thinking_delta"){
            c=c2c_chunk(doc,st);
            c["choices"][(size_t)0]["delta"].put("reasoning_content",d["thinking"].valuestring());
        }else if(dt=="input_json_delta"){
            auto it=st->tool_index.find((int)a["index"].valuedouble());
            if(it!=st->tool_index.end()&&*d["partial_json"].valuestring()){
                json_mut call=doc.parse("{\"function\":{}}");
                call.put("index",it->second);
                call["function"].put("arguments",d["partial_json"].valuestring());
                c=c2c_chunk(doc,st);
                c["choices"][(size_t)0]["delta"].put_nocpy("tool_calls",doc.make_array());
                c["choices"][(size_t)0]["delta"]["tool_calls"].push_back_nocpy(call);
            }
        }
        //signature_delta 等completions无对应，丢弃
    }else if(type=="message_delta"){//结束原因+完整usage合并到同一个chunk
        c2c_read_usage(st,a["usage"]);
        c=c2c_chunk(doc,st);
        const char* fr=c2c_finish(a["delta"]["stop_reason"].valuestring());
        if(fr)c["choices"][(size_t)0].put("finish_reason",fr);
        c.put_nocpy("usage",c2c_usage(doc,st));
    }else if(type=="message_stop"){
        resp="data: [DONE]\n";
        return;
    }else if(type=="error")c=c2c_error(a);
    //ping/content_block_stop 不输出
    resp=c?"data: "+c.stringify_string()+"\n":string();
}
//非流式 claude message -> chat.completion（cc-switch openai_to_anthropic 的反方向）
static void c2c_whole(string& resp,c2c_state* st){
    json_doc doc(resp.data(),resp.size());
    json_mut a=doc;
    if(!a.IsObject())return;
    if(a["type"]=="error"||a["error"].IsObject()){
        resp=c2c_error(a).stringify_string();
        return;
    }
    if(!(a["type"]=="message"))return;
    if(*a["id"].valuestring())st->id=a["id"].valuestring();
    if(*a["model"].valuestring())st->model=a["model"].valuestring();
    c2c_read_usage(st,a["usage"]);
    string text,thinking;
    json_mut calls=doc.make_array();
    for(json_arr_iter blocks_iter(a["content"]);blocks_iter.next();){
        json_mut b=blocks_iter.value();
        string bt=b["type"].valuestring();
        if(bt=="text")text+=b["text"].valuestring();
        else if(bt=="thinking")thinking+=b["thinking"].valuestring();
        else if(bt=="tool_use"){
            json_mut call=doc.parse("{\"type\":\"function\",\"function\":{}}");
            call.put("id",b["id"].valuestring());
            call["function"].put("name",b["name"].valuestring());
            call["function"].put("arguments",b["input"]?b["input"].stringify_string():string("{}"));
            calls.push_back_nocpy(call);
        }
    }
    json_mut msg=doc.parse("{\"role\":\"assistant\"}");
    if(text.empty()&&calls.size())msg.put_nocpy("content",doc.make_null());
    else msg.put("content",text);
    if(!thinking.empty())msg.put("reasoning_content",thinking);
    if(calls.size())msg.put_nocpy("tool_calls",calls);
    json_mut r=doc.make_object();
    r.put("id",st->id);
    r.put("object","chat.completion");
    r.put("created",st->created);
    r.put("model",st->model);
    json_mut choice=doc.parse("{\"index\":0}");
    choice.put_nocpy("message",msg);
    const char* fr=c2c_finish(a["stop_reason"].valuestring());
    choice.put("finish_reason",fr?fr:"stop");
    r.put_nocpy("choices",doc.make_array());
    r["choices"].push_back_nocpy(choice);
    r.put_nocpy("usage",c2c_usage(doc,st));
    resp=r.stringify_string();
}

void completions2claude_response(string& resp,void* internal,bool issse){
    c2c_state local;
    c2c_state* st=internal?(c2c_state*)internal:&local;
    bool end=resp.empty();//空串表示结束：流式输出收尾，然后释放internal
    if(!st->created)st->created=time(0);
    if(issse)c2c_sse_line(resp,st);
    else if(!end)c2c_whole(resp,st);
    if(end)delete (c2c_state*)internal;
}
