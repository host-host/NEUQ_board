#include "completions2gemini.h"
#include <cctype>
#include <cstring>
#include <ctime>
#include <map>
#include <random>
#include <set>
#include <string>
#include <strings.h>
using namespace std;
#define ll long long
//completions侧的读法同completions2claude.cpp，gemini侧规则参考 cc-switch proxy/providers/transform_gemini.rs、streaming_gemini.rs、gemini_schema.rs
static const char* C2G_SYNTH="call_c2g_";//gemini没给functionCall.id时自己合成的id前缀，回传上游时要去掉
static const char* C2G_SKIP_SIG="skip_thought_signature_validator";//gemini文档给的跳过签名校验占位值，只在真签名找不回时兜底
struct c2g_state{
    string id,model,finish,block;
    ll created=0;
    ll prompt=0,cached=0,candidates=0,thoughts=0,total=0;
    int ntool=0;
    bool seen=false,role_sent=false,content_sent=false,done=false;
};

// ===== 模型名规则 =====
struct c2g_think{
    int kind=0;//0不发thinkingConfig 1用thinkingBudget(2.5) 2用thinkingLevel(3及以后)
    int off=0;//kind==1时关思考发的值
    bool minimal=false,medium=false;//kind==2时是否收这一档
    int major=0;//gemini大版本号，>=3才校验工具调用签名
};
//cc-switch gemini_thinking_control + requires_gemini_thought_signature，带前缀的名字(models/x、google/x)按最后一段判断
static c2g_think c2g_think_control(const char* model){
    c2g_think r;
    string name=model?model:"";
    size_t p=name.rfind('/');
    if(p!=string::npos)name=name.substr(p+1);
    for(char& c:name)c=tolower((unsigned char)c);
    if(name.compare(0,7,"gemini-"))return r;
    size_t i=7;
    int major=0,minor=0;
    if(i>=name.size()||!isdigit((unsigned char)name[i]))return r;
    while(i<name.size()&&isdigit((unsigned char)name[i])&&major<1000)major=major*10+name[i++]-'0';
    r.major=major;
    if(i<name.size()&&name[i]=='.'){
        i++;
        if(i>=name.size()||!isdigit((unsigned char)name[i]))return r;
        while(i<name.size()&&isdigit((unsigned char)name[i])&&minor<1000)minor=minor*10+name[i++]-'0';
    }
    if(i>=name.size()||name[i]!='-')return r;
    string family=name.substr(i+1);
    //生图/语音/实时/转写模型，以及名字末尾自带档位的中转别名（档位由中转定）不发
    static const set<string> non_chat={"image","tts","live","audio","transcribe","translate","embedding"};
    string seg;
    for(size_t k=0;k<=name.size();k++){
        if(k<name.size()&&name[k]!='-'){seg+=name[k];continue;}
        if(non_chat.count(seg))return r;
        if(k==name.size()&&(seg=="minimal"||seg=="low"||seg=="medium"||seg=="high"))return r;
        seg.clear();
    }
    bool flash=family.compare(0,5,"flash")==0,pro=family.compare(0,3,"pro")==0;
    if(major>=3){
        r.kind=2;
        r.minimal=family.compare(0,10,"flash-lite")==0||(flash&&major==3&&(minor==0||minor==6));
        r.medium=!(major==3&&minor==0&&pro);
    }else if(major==2&&minor==5&&(pro||flash)){
        r.kind=1;
        r.off=pro?128:0;//2.5 pro关不掉思考，预算下限128
    }
    return r;
}
//reasoning_effort -> -1没给或不认识 0关 1low 2medium 3high
static int c2g_effort(const json_mut& u){
    string e=u["reasoning_effort"].IsString()?u["reasoning_effort"].valuestring():u["reasoning"]["effort"].valuestring();
    for(char& c:e)c=tolower((unsigned char)c);
    if(e=="none"||e=="minimal")return 0;
    if(e=="low")return 1;
    if(e=="medium")return 2;
    if(e=="high"||e=="xhigh"||e=="max")return 3;
    return -1;
}

// ===== 请求转换 completions -> gemini =====
static void c2g_add_text(json_mut& parts,const string& text){
    json_doc& doc=*parts.f;
    if(text.empty())return;
    json_mut p=doc.make_object();
    p.put("text",text);
    parts.push_back_nocpy(p);
}
//data:mime;base64,xxxx -> inlineData；其他url -> fileData（gemini能否抓取取决于上游，未实测）
static void c2g_add_data(json_mut& parts,const string& url,const char* default_mime){
    json_doc& doc=*parts.f;
    if(url.empty())return;
    if(strncasecmp(url.c_str(),"data:",5)){
        json_mut p=doc.parse("{\"fileData\":{}}");
        p["fileData"].put("fileUri",url);
        parts.push_back_nocpy(p);
        return;
    }
    size_t comma=url.find(',');
    if(comma==string::npos||comma+1>=url.size())return;
    string meta=url.substr(5,comma-5);
    for(char& c:meta)c=tolower((unsigned char)c);
    if(meta.find(";base64")==string::npos)return;
    string mime=meta.substr(0,meta.find(';'));
    json_mut p=doc.parse("{\"inlineData\":{}}");
    p["inlineData"].put("mimeType",mime.empty()?default_mime:mime.c_str());
    p["inlineData"].put("data",url.substr(comma+1));
    parts.push_back_nocpy(p);
}
//completions的content(字符串或parts数组) -> gemini parts数组
static json_mut c2g_parts(const json_mut& content,bool text_only){
    json_doc& doc=*content.f;
    json_mut parts=doc.make_array();
    if(content.IsString()){
        c2g_add_text(parts,content.valuestring());
        return parts;
    }
    for(json_arr_iter parts_iter(content);parts_iter.next();){
        json_mut p=parts_iter.value();
        if(p.IsString()){
            c2g_add_text(parts,p.valuestring());
            continue;
        }
        string type=p["type"].valuestring();
        if(type=="text")c2g_add_text(parts,p["text"].valuestring());
        else if(text_only)continue;
        else if(type=="image_url"){
            json_mut iu=p["image_url"];
            c2g_add_data(parts,iu.IsString()?iu.valuestring():iu["url"].valuestring(),"image/png");
        }else if(type=="input_audio"){
            string data=p["input_audio"]["data"].valuestring(),format=p["input_audio"]["format"].valuestring();
            if(data.empty())continue;
            json_mut a=doc.parse("{\"inlineData\":{}}");
            a["inlineData"].put("mimeType","audio/"+(format.empty()?string("wav"):format));
            a["inlineData"].put("data",data);
            parts.push_back_nocpy(a);
        }else if(type=="file")c2g_add_data(parts,p["file"]["file_data"].valuestring(),"application/pdf");
    }
    return parts;
}
//去掉gemini不认的 $schema/$id（cc-switch normalize_json_schema）
static void c2g_schema_clean(json_mut s){
    if(s.IsArray()){
        for(json_arr_iter entries(s);entries.next();)c2g_schema_clean(entries.value());
        return;
    }
    if(!s.IsObject())return;
    s.erase("$schema");
    s.erase("$id");
    for(json_obj_iter fields(s["properties"]);fields.next();)c2g_schema_clean(fields.value());
    for(const char* k:{"anyOf","oneOf","allOf","prefixItems"})if(s[k].IsArray())c2g_schema_clean(s[k]);
    for(const char* k:{"items","not","if","then","else","additionalProperties"})c2g_schema_clean(s[k]);
}
//parameters只收OpenAPI子集，出现它不认的关键字时改用parametersJsonSchema（cc-switch requires_parameters_json_schema）
static bool c2g_need_json_schema(const json_mut& s){
    if(s.IsArray()){
        for(json_arr_iter entries(s);entries.next();)if(c2g_need_json_schema(entries.value()))return true;
        return false;
    }
    if(!s.IsObject())return false;
    static const set<string> plain={"format","title","description","nullable","maxItems","minItems","required","minProperties","maxProperties",
        "minLength","maxLength","pattern","example","propertyOrdering","default","minimum","maximum"};
    for(json_obj_iter fields(s);fields.next();){
        json_mut v=fields.value();
        string k=fields.key().valuestring();
        if(plain.count(k))continue;
        if(k=="type"){
            if(!v.IsString())return true;
        }else if(k=="enum"){//parameters的enum只收字符串（cc-switch transform_codex_chat_gemini_schema.rs）
            if(!v.IsArray())return true;
            for(json_arr_iter entries(v);entries.next();)if(!entries.value().IsString())return true;
        }else if(k=="properties"){
            if(!v.IsObject())return true;
            for(json_obj_iter properties(v);properties.next();)if(c2g_need_json_schema(properties.value()))return true;
        }else if(k=="items"){
            if(!v.IsObject()||c2g_need_json_schema(v))return true;
        }else if(k=="anyOf"){
            if(!v.IsArray()||c2g_need_json_schema(v))return true;
        }else return true;//$ref/additionalProperties/oneOf/const等，以及不认识的关键字
    }
    return false;
}

void completions2gemini_request(json_mut& u,void*& internal,const char* model){
    json_doc& doc=*u.f;
    c2g_state* st=new c2g_state();
    st->created=time(0);
    st->model=u["model"].valuestring();
    internal=st;
    c2g_think tk=c2g_think_control(model&&*model?model:st->model.c_str());
    json_mut r=doc.make_object(),sys=doc.make_array(),contents=doc.make_array(),pending=doc.make_array();
    map<string,string> tool_name;//tool_call_id -> 函数名，functionResponse必须带name
    for(json_arr_iter messages(u["messages"]);messages.next();)for(json_arr_iter calls_iter(messages.value()["tool_calls"]);calls_iter.next();){
        json_mut tc=calls_iter.value();
        string id=tc["id"].valuestring(),name=tc["function"]["name"].valuestring();
        if(!id.empty()&&!name.empty())tool_name[id]=name;
    }
    bool leading=true,last_call=false,last_resp=false;//最后一条content是否含functionCall / 是否全是functionResponse
    int turn_start=0;//当前轮（最后一条独立user消息之后）在contents里的起点，gemini只校验这之后的签名
    auto push=[&](const char* role,json_mut parts){
        json_mut c=doc.make_object();
        c.put("role",role);
        c.put_nocpy("parts",parts);
        contents.push_back_nocpy(c);
    };
    auto flush=[&](){
        while(pending.size())contents.push_back_nocpy(pending.pop_front());
        turn_start=contents.size();
        last_call=last_resp=false;
    };
    for(json_arr_iter messages(u["messages"]);messages.next();){
        json_mut m=messages.value();
        string role=m["role"].valuestring();
        json_mut content=m["content"];
        bool tool=role=="tool"||role=="function";
        //functionCall后必须紧跟functionResponse，夹在中间的system要等结果发完再放
        if(pending.size()&&!last_call&&!(tool&&last_resp))flush();
        if(role=="system"||role=="developer"){
            json_mut parts=c2g_parts(content,true);
            if(leading)while(parts.size())sys.push_back_nocpy(parts.pop_front());
            else if(parts.size()){//只提开头的system；中途的原位转成user，否则每轮改写前缀会打掉上游缓存
                json_mut c=doc.parse("{\"role\":\"user\"}");
                c.put_nocpy("parts",parts);
                pending.push_back_nocpy(c);
            }
            continue;
        }
        leading=false;
        if(tool){
            string id=m["tool_call_id"].valuestring(),name=role=="tool"?tool_name[id]:m["name"].valuestring();
            if(name.empty())name=m["name"].valuestring();
            if(name.empty())name=id;
            string text;
            if(content.IsString())text=content.valuestring();
            else for(json_arr_iter parts_iter(c2g_parts(content,true));parts_iter.next();)text+=(text.empty()?"":"\n")+string(parts_iter.value()["text"].valuestring());//tool结果里的图片等丢弃
            json_mut part=doc.parse("{\"functionResponse\":{\"response\":{}}}");
            json_mut fr=part["functionResponse"];
            fr.put("name",name);
            fr["response"].put("content",text);
            if(!id.empty()&&id.compare(0,strlen(C2G_SYNTH),C2G_SYNTH))fr.put("id",id);
            //并行工具的多个结果必须在同一条content里，且不能和text混放
            if(last_resp){
                contents[contents.size()-1]["parts"].push_back_nocpy(part);
            }else{
                json_mut parts=doc.make_array();
                parts.push_back_nocpy(part);
                push("user",std::move(parts));
            }
            last_call=false;
            last_resp=true;
        }else if(role=="assistant"){
            //reasoning_content没有签名，gemini无法回放，丢弃
            json_mut parts=c2g_parts(content,true);
            bool has_call=false;
            auto add_call=[&](const string& id,const json_mut& fn,const string& sig){
                json_mut part=doc.parse("{\"functionCall\":{}}");
                json_mut fc=part["functionCall"];
                fc.put("name",fn["name"].valuestring());
                json_mut args=fn["arguments"];
                json_mut input=args.IsObject()?args.clone():doc.parse(args.valuestring());
                if(!input.IsObject())input=doc.make_object();//解析失败给空对象
                fc.put_nocpy("args",input);
                if(!id.empty()&&id.compare(0,strlen(C2G_SYNTH),C2G_SYNTH))fc.put("id",id);
                if(!sig.empty())part.put("thoughtSignature",sig);//签名挂在part上，与functionCall同级
                parts.push_back_nocpy(part);
                has_call=true;
            };
            for(json_arr_iter calls_iter(m["tool_calls"]);calls_iter.next();)add_call(calls_iter.value()["id"].valuestring(),calls_iter.value()["function"],calls_iter.value()["extra_content"]["google"]["thought_signature"].valuestring());
            if(!has_call&&m["function_call"].IsObject())add_call("",m["function_call"],"");//旧格式
            if(!parts.size())continue;
            push("model",std::move(parts));
            last_call=has_call;
            last_resp=false;
        }else{
            json_mut parts=c2g_parts(content,false);
            if(!parts.size())continue;
            turn_start=contents.size()+1;
            push("user",std::move(parts));
            last_call=last_resp=false;
        }
    }
    if(pending.size())flush();
    //gemini3及以后校验当前轮每个model步骤里第一个functionCall的签名，客户端没带回来的填占位值（并行的后续调用不用带）
    if(tk.major>=3){
        int n=0;
        for(json_arr_iter entries(contents);entries.next();){
            json_mut c=entries.value();
            if(n++<turn_start||!(c["role"]=="model"))continue;
            for(json_arr_iter parts_iter(c["parts"]);parts_iter.next();){
                json_mut p=parts_iter.value();
                if(!p["functionCall"].IsObject())continue;
                if(!*p["thoughtSignature"].valuestring())p.put("thoughtSignature",C2G_SKIP_SIG);
                break;
            }
        }
    }
    if(sys.size()){
        json_mut si=doc.make_object();
        si.put_nocpy("parts",sys);
        r.put_nocpy("systemInstruction",si);
    }
    r.put_nocpy("contents",contents);
    //采样参数 -> generationConfig
    json_mut gc=doc.make_object();
    json_mut mt=u["max_completion_tokens"].IsNumber()?u["max_completion_tokens"]:u["max_tokens"];
    if(mt.IsNumber())gc.put("maxOutputTokens",mt);//gemini非必填，用户没给就不发
    static const char* const num[][2]={{"temperature","temperature"},{"top_p","topP"},{"top_k","topK"},{"seed","seed"}};
    for(auto& k:num)if(u[k[0]].IsNumber())gc.put(k[1],u[k[0]]);
    if(u["stop"].IsString()&&*u["stop"].valuestring()){
        json_mut s=doc.make_array();
        s.push_back(u["stop"].valuestring());
        gc.put_nocpy("stopSequences",s);
    }else if(u["stop"].IsArray()&&u["stop"].size())gc.put("stopSequences",u["stop"]);
    json_mut rf=u["response_format"];
    if(rf["type"]=="json_object"||rf["type"]=="json_schema"){
        gc.put("responseMimeType","application/json");
        if(rf["json_schema"]["schema"].IsObject())gc.put("responseJsonSchema",rf["json_schema"]["schema"]);
    }
    //thinking：2.5用thinkingBudget，3及以后用thinkingLevel，两个同时发会400（档位换算同cc-switch build_thinking_config）
    //认得出的思考模型一律要includeThoughts，否则拿不到reasoning_content；用户没给effort时不指定档位，保持模型默认
    if(tk.kind){
        json_mut tc=doc.parse("{\"includeThoughts\":true}");
        int e=c2g_effort(u);
        if(e>=0&&tk.kind==1){
            static const int budget[]={0,1024,8192,24576};
            tc.put("thinkingBudget",(e?budget[e]:tk.off));
        }else if(e>=0)tc.put("thinkingLevel",e==0?(tk.minimal?"minimal":"low"):e==1?"low":e==2&&tk.medium?"medium":"high");
        gc.put_nocpy("thinkingConfig",tc);
    }
    if(gc.size())r.put_nocpy("generationConfig",gc);
    //tools: {type:function,function:{name,description,parameters}} -> functionDeclarations
    json_mut decls=doc.make_array();
    auto add_def=[&](const json_mut& fn){
        if(!fn.IsObject()||!*fn["name"].valuestring())return;
        json_mut d=doc.make_object();
        d.put("name",fn["name"].valuestring());
        if(*fn["description"].valuestring())d.put("description",fn["description"].valuestring());
        json_mut schema=fn["parameters"].IsObject()?fn["parameters"].clone():doc.make_object();
        c2g_schema_clean(schema);
        if(!schema.has("type"))schema.put("type","object");//gemini要求根schema显式是object
        if(schema["type"]=="object"&&!schema.has("properties"))schema.put_nocpy("properties",doc.make_object());
        d.put_nocpy(c2g_need_json_schema(schema)?"parametersJsonSchema":"parameters",schema);
        decls.push_back_nocpy(d);
    };
    for(json_arr_iter tools_iter(u["tools"]);tools_iter.next();)add_def(tools_iter.value()["function"]);
    for(json_arr_iter functions(u["functions"]);functions.next();)add_def(functions.value());//旧格式
    if(decls.size()){
        json_mut tools=doc.parse("[{}]");
        tools[(size_t)0].put_nocpy("functionDeclarations",decls);
        r.put_nocpy("tools",tools);
        //tool_choice: auto/none/required/{type:function,function:{name}} -> functionCallingConfig.mode AUTO/NONE/ANY
        json_mut tc=u["tool_choice"];
        string tcs=tc.IsString()?tc.valuestring():tc["type"].valuestring();
        const char* mode=tcs=="auto"?"AUTO":tcs=="none"?"NONE":tcs=="required"||tcs=="function"?"ANY":0;
        if(mode){
            json_mut cfg=doc.parse("{\"functionCallingConfig\":{}}");
            cfg["functionCallingConfig"].put("mode",mode);
            string name=tc["function"]["name"].valuestring();
            if(tcs=="function"&&!name.empty()){
                json_mut names=doc.make_array();
                names.push_back(name);
                cfg["functionCallingConfig"].put_nocpy("allowedFunctionNames",names);
            }
            r.put_nocpy("toolConfig",cfg);
        }
    }
    u.replace_nocpy(r);//model在url里、stream由端点决定，都不进body
}

// ===== 响应转换 gemini -> completions =====
static string c2g_hex(int n){
    static thread_local mt19937_64 gen(random_device{}());
    string s;
    while((int)s.size()<n)s+="0123456789abcdef"[gen()&15];
    return s;
}
//finishReason -> finish_reason（cc-switch streaming_gemini.rs map_finish_reason）
static const char* c2g_finish(c2g_state* st){
    const string& f=st->finish;
    if(!st->block.empty())return "content_filter";
    if(f=="MAX_TOKENS")return "length";
    if(f=="SAFETY"||f=="RECITATION"||f=="SPII"||f=="BLOCKLIST"||f=="PROHIBITED_CONTENT"||f=="IMAGE_SAFETY"||f=="IMAGE_PROHIBITED_CONTENT")return "content_filter";
    if(st->ntool)return "tool_calls";//gemini有functionCall时finishReason仍是STOP
    return "stop";
}
static inline ll c2g_max(ll a,double b){return a<(ll)b?(ll)b:a;}
static void c2g_read_meta(c2g_state* st,const json_mut& a){
    st->seen=true;
    if(st->id.empty())st->id=a["responseId"].valuestring();
    if(st->id.empty())st->id="chatcmpl-"+c2g_hex(24);
    if(*a["modelVersion"].valuestring())st->model=a["modelVersion"].valuestring();
    string block=a["promptFeedback"]["blockReason"].valuestring();
    if(!block.empty())st->block=block;
    string finish=a["candidates"][(size_t)0]["finishReason"].valuestring();
    if(!finish.empty())st->finish=finish;
    json_mut usage=a["usageMetadata"];//每帧都是整次请求的快照，结尾可能单独来一帧只带usage
    if(!usage.IsObject())return;
    st->prompt=c2g_max(st->prompt,usage["promptTokenCount"].valuedouble());
    st->cached=c2g_max(st->cached,usage["cachedContentTokenCount"].valuedouble());
    st->candidates=c2g_max(st->candidates,usage["candidatesTokenCount"].valuedouble());
    st->thoughts=c2g_max(st->thoughts,usage["thoughtsTokenCount"].valuedouble());
    st->total=c2g_max(st->total,usage["totalTokenCount"].valuedouble());
}
//promptTokenCount已含缓存命中，与completions的prompt_tokens同口径；输出=candidates+thoughts（同gpt6_parse_gemini）
static json_mut c2g_usage(json_doc& doc,c2g_state* st){
    ll completion=st->candidates+st->thoughts,total=st->prompt+completion;
    json_mut u=doc.parse("{\"prompt_tokens_details\":{},\"completion_tokens_details\":{}}");
    u.put("prompt_tokens",st->prompt);
    u.put("completion_tokens",completion);
    u.put("total_tokens",(st->total>total?st->total:total));
    u["prompt_tokens_details"].put("cached_tokens",st->cached);
    u["completion_tokens_details"].put("reasoning_tokens",st->thoughts);
    return u;
}
static json_mut c2g_chunk(json_doc& doc,c2g_state* st){
    json_mut c=doc.make_object();
    c.put("id",st->id);
    c.put("object","chat.completion.chunk");
    c.put("created",st->created);
    c.put("model",st->model);
    c.put_nocpy("choices",doc.parse("[{\"index\":0,\"delta\":{},\"finish_reason\":null}]"));
    return c;
}
//gemini的 {code,message,status} -> completions的error，type供下游判断rate_limit_error/model_not_found切渠道
static json_mut c2g_error(const json_mut& e){
    json_doc& doc=*e.f;
    json_mut r=doc.parse("{\"error\":{}}");
    json_mut o=r["error"];
    if(!e.IsObject()){
        o.put("message",e.IsString()?e.valuestring():e.stringify_string());
        o.put("type","api_error");
        return r;
    }
    if(e["type"].IsString()&&!e["status"].IsString()){//中转已经给了completions风格的error，原样保留
        r.put("error",e);
        return r;
    }
    string s=e["status"].valuestring();
    o.put("message",e["message"].valuestring());
    o.put("type",s=="RESOURCE_EXHAUSTED"?"rate_limit_error":s=="NOT_FOUND"?"model_not_found":s=="INVALID_ARGUMENT"||s=="FAILED_PRECONDITION"?"invalid_request_error":
        s=="UNAUTHENTICATED"||s=="PERMISSION_DENIED"?"authentication_error":"api_error");
    if(e["code"].IsNumber())o.put("code",e["code"]);
    if(!s.empty())o.put("status",s);
    return r;
}
//parts -> 正文、思考、tool_calls；流式时tool_calls带index
static void c2g_read_parts(c2g_state* st,const json_mut& parts,string& text,string& thought,json_mut& calls,bool stream){
    json_doc& doc=*parts.f;
    for(json_arr_iter parts_iter(parts);parts_iter.next();){
        json_mut p=parts_iter.value();
        json_mut fc=p["functionCall"];
        if(fc.IsObject()){//functionCall一次给全，不像completions那样分片
            json_mut call=doc.make_object();
            if(stream)call.put("index",st->ntool);
            st->ntool++;
            string id=fc["id"].valuestring();
            call.put("id",id.empty()?C2G_SYNTH+c2g_hex(24):id);//有的中转给"id":""，同样当作没给
            call.put("type","function");
            json_mut fn=doc.make_object();
            fn.put("name",fc["name"].valuestring());
            fn.put("arguments",fc["args"].IsObject()?fc["args"].stringify_string():string("{}"));
            call.put_nocpy("function",fn);
            string sig=p["thoughtSignature"].IsString()?p["thoughtSignature"].valuestring():p["thought_signature"].valuestring();
            if(!sig.empty()){//签名没有completions对应字段，按google兼容层的约定放extra_content，下一轮由客户端带回
                json_mut ec=doc.parse("{\"google\":{}}");
                ec["google"].put("thought_signature",sig);
                call.put_nocpy("extra_content",ec);
            }
            calls.push_back_nocpy(call);
        }else if(p["text"].IsString())(p["thought"]==true?thought:text)+=p["text"].valuestring();
        //inlineData等completions无对应，丢弃
    }
}
static string c2g_block_text(c2g_state* st){
    return "Request blocked by Gemini safety filters: "+st->block;
}
//流结束：gemini没有结束事件，usage也可能在finishReason之后才给全，所以结束chunk统一在这里发
static void c2g_sse_end(string& resp,c2g_state* st){
    json_doc doc;
    resp.clear();
    if(st->done||!st->seen)return;
    if(st->finish.empty()&&st->block.empty())return;//上游流被截断，不伪造正常结束
    st->done=true;
    json_mut c=c2g_chunk(doc,st);
    json_mut d=c["choices"][(size_t)0]["delta"];
    if(!st->role_sent)d.put("role","assistant");
    if(!st->content_sent&&!st->block.empty())d.put("content",c2g_block_text(st));
    c["choices"][(size_t)0].put("finish_reason",c2g_finish(st));
    c.put_nocpy("usage",c2g_usage(doc,st));
    resp="data: "+c.stringify_string()+"\n\ndata: [DONE]\n\n";
}
//一行SSE（gemini格式）-> 最多一行 data:（completions格式）；按增量处理，每帧的parts都是新片段（同gpt6_parse_gemini）
static void c2g_sse_line(string& resp,c2g_state* st){
    if(resp.empty())return c2g_sse_end(resp,st);
    if(resp.compare(0,5,"data:")!=0)return;//空行原样保留，作为事件分隔
    json_doc doc(resp.data()+5,resp.size()-5);
    json_mut a=doc;
    if(!a.IsObject()){resp.clear();return;}//中转自己加的[DONE]等，结束标记统一由c2g_sse_end发
    if(a["error"]){
        resp="data: "+c2g_error(a["error"]).stringify_string()+"\n";
        return;
    }
    c2g_read_meta(st,a);
    string text,thought;
    json_mut calls=doc.make_array();
    c2g_read_parts(st,a["candidates"][(size_t)0]["content"]["parts"],text,thought,calls,true);
    if(text.empty()&&thought.empty()&&!calls.size()){resp.clear();return;}
    json_mut c=c2g_chunk(doc,st);
    json_mut d=c["choices"][(size_t)0]["delta"];
    if(!st->role_sent)d.put("role","assistant");
    if(!thought.empty())d.put("reasoning_content",thought);
    if(!text.empty())d.put("content",text);
    if(calls.size())d.put_nocpy("tool_calls",calls);
    st->role_sent=st->content_sent=true;
    resp="data: "+c.stringify_string()+"\n";
}
//非流式 GenerateContentResponse -> chat.completion
static void c2g_whole(string& resp,c2g_state* st){
    json_doc doc(resp.data(),resp.size());
    json_mut a=doc;
    if(a.IsArray()){//有的上游把错误包在数组里
        a=a[(size_t)0];
    }
    if(!a.IsObject())return;
    if(a["error"]){
        resp=c2g_error(a["error"]).stringify_string();
        return;
    }
    if(!a["candidates"].IsArray()&&!a["promptFeedback"].IsObject())return;
    c2g_read_meta(st,a);
    string text,thought;
    json_mut calls=doc.make_array();
    c2g_read_parts(st,a["candidates"][(size_t)0]["content"]["parts"],text,thought,calls,false);
    if(text.empty()&&!calls.size()&&!st->block.empty())text=c2g_block_text(st);
    json_mut msg=doc.parse("{\"role\":\"assistant\"}");
    if(text.empty()&&calls.size())msg.put_nocpy("content",doc.make_null());
    else msg.put("content",text);
    if(!thought.empty())msg.put("reasoning_content",thought);
    if(calls.size())msg.put_nocpy("tool_calls",calls);
    json_mut r=doc.make_object();
    r.put("id",st->id);
    r.put("object","chat.completion");
    r.put("created",st->created);
    r.put("model",st->model);
    json_mut choice=doc.parse("{\"index\":0}");
    choice.put_nocpy("message",msg);
    choice.put("finish_reason",c2g_finish(st));
    r.put_nocpy("choices",doc.make_array());
    r["choices"].push_back_nocpy(choice);
    r.put_nocpy("usage",c2g_usage(doc,st));
    resp=r.stringify_string();
}

void completions2gemini_response(string& resp,void* internal,bool issse){
    c2g_state local;
    c2g_state* st=internal?(c2g_state*)internal:&local;
    bool end=resp.empty();//空串表示结束：流式输出收尾，然后释放internal
    if(!st->created)st->created=time(0);
    if(issse)c2g_sse_line(resp,st);
    else if(!end)c2g_whole(resp,st);
    if(end)delete (c2g_state*)internal;
}
