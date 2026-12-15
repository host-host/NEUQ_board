#include "responses2completions.h"
#include <algorithm>
#include <cctype>
#include <cstring>
#include <ctime>
#include <map>
#include <openssl/sha.h>
#include <random>
#include <set>
#include <string>
#include <vector>
using namespace std;
#define ll long long
//映射规则参考 cc-switch proxy/providers/transform_codex_chat.rs（请求、非流式响应）、streaming_codex_chat.rs（流式响应）、
//codex_chat_common.rs、codex_chat_tool_history.rs、codex_compaction.rs、inline_think.rs、codex_responses_sse.rs
//与cc-switch的差异：
//1.不做JSON键排序（canonical_json_string）：客户端每轮回放的字节相同，转换结果本来就稳定，重新序列化反而可能丢大整数精度
//2.工具结果里的媒体只识别内容块数组里的input_image/input_file（codex实际形态），不做深层遍历和base64截断
//3.没有CodexChatHistoryStore（进程内缓存），思考靠reasoning条目的summary回传
//4.没有供应商推理配置，reasoning.effort只对认识的模型透传，其余上游用渠道append指定
static const size_t R2C_NAME_MAX=64;//completions的工具名上限
static const char* R2C_TOOL_SEARCH="tool_search";
static const char* R2C_ORPHAN="[tool_result without a matching tool_call]";
static const char* R2C_MEDIA_MOVED="[tool result media moved to the following user message]";
static const char* R2C_MEDIA_ATTACHED="[tool result media attached as native media]";
static const char* R2C_COMPACT_PREFIX="nit-compaction-v1:";//自己签发的压缩条目，encrypted_content=前缀+base64url(摘要)
static const char* R2C_COMPACT_PROMPT="You are performing a CONTEXT CHECKPOINT COMPACTION. Create a handoff summary for another LLM that will resume the task.\n\n"
    "Include:\n- Current progress and key decisions made\n- Important context, constraints, or user preferences\n- What remains to be done (clear next steps)\n"
    "- Any critical data, examples, or references needed to continue\n\nBe concise, structured, and focused on helping the next LLM seamlessly continue the work.\n";
static const char* R2C_SUMMARY_PREFIX="Another language model started to solve this problem and produced a summary of its thinking process. "
    "You also have access to the state of the tools that were used by that language model. Use this to build on the work that has already been done and avoid duplicating work. "
    "Here is the summary produced by the other language model, use the information in this summary to assist with your own analysis:";
static const char* R2C_OPAQUE_COMPACTION="[earlier conversation was compacted; the summary is stored in a format this model cannot read]";
struct r2c_tool{
    int kind=0;//0 function 1 namespace里的function 2 custom 3 tool_search
    string name,ns;//responses侧的原名和namespace
};
struct r2c_part{
    int oi=0;
    string id,text;
    bool added=false,done=false;
};
struct r2c_call{
    int oi=0;
    string item_id,call_id,name,args,reasoning;
    explicit r2c_call(json_doc& doc):extra(nullptr,&doc){}
    json_mut extra;//上游tool call的extra_content（gemini thought signature），完成时原样挂回
    bool added=false,done=false;
};
struct r2c_state{
    json_doc saved;
    //请求侧登记，响应侧用来还原工具名
    map<string,r2c_tool> tools;//completions工具名 -> responses工具
    map<pair<string,string>,string> ident;//(namespace,name) -> completions工具名
    bool compaction=false;//codex远程压缩请求（input里有compaction_trigger）
    //流式响应状态
    bool started=false,completed=false,has_finish=false;
    string id="resp_r2c",model,finish,event;
    ll created=0;
    int next_oi=0,dropped=0;
    r2c_part text,reasoning;
    int tmode=0;//内联<think>拆分：0检测中 1思考中 2正文
    string tbuf;
    bool tstrip=false;
    map<ll,r2c_call> calls;//completions tool_calls index -> 调用
    ll next_call=0;
    vector<pair<int,json_mut>> out;//已完成的output条目
    json_mut usage{nullptr,&saved};
};

// ===== 通用小工具 =====
static const char* R2C_WS=" \t\r\n\f\v";
static string r2c_ltrim(const string& s){
    size_t b=s.find_first_not_of(R2C_WS);
    return b==string::npos?string():s.substr(b);
}
static string r2c_trim(const string& s){
    size_t b=s.find_first_not_of(R2C_WS);
    if(b==string::npos)return string();
    return s.substr(b,s.find_last_not_of(R2C_WS)-b+1);
}
static bool r2c_blank(const string& s){
    return s.find_first_not_of(R2C_WS)==string::npos;
}
static string r2c_lower(string s){
    for(char& c:s)c=tolower((unsigned char)c);
    return s;
}
static bool r2c_starts(const string& s,const char* p){
    return s.compare(0,strlen(p),p)==0;
}
static string r2c_hex(int n){
    static thread_local mt19937_64 gen(random_device{}());
    string s;
    while((int)s.size()<n)s+="0123456789abcdef"[gen()&15];
    return s;
}
static string r2c_sha16(const string& s){//cc-switch short_sha256_hex：sha256前8字节
    unsigned char d[SHA256_DIGEST_LENGTH];
    SHA256((const unsigned char*)s.data(),s.size(),d);
    char b[17];
    for(int i=0;i<8;i++)sprintf(b+i*2,"%02x",d[i]);
    return string(b,16);
}
static const char* R2C_B64="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
static string r2c_b64_encode(const string& s){//base64url，不带填充
    string r;
    for(size_t i=0;i<s.size();i+=3){
        unsigned v=(unsigned char)s[i]<<16;
        if(i+1<s.size())v|=(unsigned char)s[i+1]<<8;
        if(i+2<s.size())v|=(unsigned char)s[i+2];
        r+=R2C_B64[v>>18&63];
        r+=R2C_B64[v>>12&63];
        if(i+1<s.size())r+=R2C_B64[v>>6&63];
        if(i+2<s.size())r+=R2C_B64[v&63];
    }
    return r;
}
static bool r2c_b64_decode(const string& s,string& r){
    unsigned v=0;
    int bits=0;
    for(char c:s){
        const char* p=strchr(R2C_B64,c);
        if(!p||!c)return false;
        v=v<<6|(unsigned)(p-R2C_B64);
        bits+=6;
        if(bits>=8){
            bits-=8;
            r+=(char)(v>>bits&255);
        }
    }
    return true;
}
static json_mut r2c_text_part(json_doc& doc,const string& text){
    json_mut b=doc.parse("{\"type\":\"text\"}");
    b.put("text",text);
    return b;
}
static json_mut r2c_msg(const string& role,json_mut content){//content为空时写成null
    json_doc& doc=*content.f;
    json_mut m=doc.make_object();
    m.put("role",role);
    m.put_nocpy("content",content?content:doc.make_null());
    return m;
}
static json_mut r2c_msg_text(json_doc& doc,const string& role,const string& text){
    json_mut m=doc.make_object();
    m.put("role",role);
    m.put("content",text);
    return m;
}

// ===== 请求转换：工具 =====
//namespace工具拍平成 ns__name，超长时截断并带上hash
static string r2c_flatten(const string& ns,const string& name){
    string full=ns+"__"+name;
    if(full.size()<=R2C_NAME_MAX)return full;
    string suffix="__"+r2c_sha16(full);
    size_t n=R2C_NAME_MAX-suffix.size();
    while(n&&((unsigned char)full[n]&0xC0)==0x80)n--;//不切断UTF-8字符
    return full.substr(0,n)+suffix;
}
//重名或超长的工具：前缀+按(namespace,name)算的hash，保证每轮得到同一个名字
static string r2c_disambiguate(const string& ns,const string& name,int attempt){
    string raw=ns.empty()?name:ns+"__"+name;
    string suffix="__"+r2c_sha16(ns.empty()?"none::"+name:to_string(ns.size())+":"+ns+":"+name);
    if(attempt)suffix+="_"+to_string(attempt);
    size_t max=R2C_NAME_MAX-suffix.size();
    string prefix;
    for(unsigned char ch:raw){
        if(prefix.size()>=max)break;
        if((ch&0xC0)==0x80)continue;//多字节字符只换成一个下划线
        prefix+=isalnum(ch)||ch=='_'||ch=='-'?(char)ch:'_';
    }
    if(prefix.empty())prefix="t";
    return prefix+suffix;
}
//参数schema清理：严格的completions上游不接受 parameters:null、required:null、codex的encrypted标记等
static void r2c_schema(json_mut s,bool root);
static void r2c_schema_value(json_mut v){
    if(v.IsObject())r2c_schema(v,false);
    else if(v.IsArray())for(json_arr_iter entries(v);entries.next();)r2c_schema_value(entries.value());
}
static void r2c_schema(json_mut s,bool root){
    json_doc& doc=*s.f;
    if(!s.IsObject())return;
    s.erase("encrypted");
    if(root&&!(s["type"]=="object"))s.put("type","object");
    json_mut req=s["required"];
    if((req&&!req.IsArray())||(!req&&s["additionalProperties"].IsBool()&&s["additionalProperties"]==false))s.put_nocpy("required",doc.make_array());
    //只沿着值本身是schema的关键字往下走，default/examples里的普通JSON不动
    for(const char* k:{"properties","patternProperties","$defs","definitions","dependentSchemas","dependencies"})if(s[k].IsObject())for(json_obj_iter fields(s[k]);fields.next();)r2c_schema_value(fields.value());
    for(const char* k:{"items","additionalItems","contains","propertyNames","additionalProperties","unevaluatedItems","unevaluatedProperties","contentSchema","not","if","then","else"})r2c_schema_value(s[k]);
    for(const char* k:{"prefixItems","allOf","anyOf","oneOf"})if(s[k].IsArray())for(json_arr_iter entries(s[k]);entries.next();)r2c_schema_value(entries.value());
}
static json_mut r2c_params(const json_mut& p){
    json_doc& doc=*p.f;
    json_mut r=p.IsObject()?p.clone():doc.parse("{\"type\":\"object\",\"properties\":{}}");
    r2c_schema(r,true);
    return r;
}
//{type:function,name,description,parameters,strict} -> {type:function,function:{...}}
static json_mut r2c_function_tool(const json_mut& tool,const string& chat_name){
    json_doc& doc=*tool.f;
    json_mut fn=doc.make_object();
    if(tool["function"].IsObject()){//已经是completions的嵌套写法
        fn=tool["function"].clone();
        fn.put_nocpy("parameters",r2c_params(fn["parameters"]));
        fn.put("name",chat_name);
        if(tool.has("strict")&&!fn.has("strict"))fn.put("strict",tool["strict"]);
    }else{
        fn.put("name",chat_name);
        if(tool["description"]&&!tool["description"].IsNull())fn.put("description",tool["description"]);//description:null会被严格上游拒绝
        fn.put_nocpy("parameters",r2c_params(tool["parameters"]));
        if(tool.has("strict"))fn.put("strict",tool["strict"]);
    }
    json_mut t=doc.parse("{\"type\":\"function\"}");
    t.put_nocpy("function",fn);
    return t;
}
//custom(自由格式)工具 -> 只有一个input字符串参数的function，原定义放进description
static json_mut r2c_custom_tool(const json_mut& tool,const string& chat_name){
    json_doc& doc=*tool.f;
    json_mut t=doc.parse("{\"type\":\"function\",\"function\":{\"parameters\":{\"type\":\"object\",\"properties\":{\"input\":{\"type\":\"string\",\"description\":"
        "\"Raw string input for the original custom tool. Preserve formatting exactly and follow the original tool definition embedded in the description.\"}},\"required\":[\"input\"]}}}");
    t["function"].put("name",chat_name);
    t["function"].put("description","Original tool definition:\n```json\n"+tool.stringify_string()+"\n```");
    return t;
}
static json_mut r2c_tool_search_tool(json_doc& doc,const string& chat_name){
    json_mut t=doc.parse("{\"type\":\"function\",\"function\":{\"description\":\"Search and load Codex tools, plugins, connectors, and MCP namespaces for the current task.\","
        "\"parameters\":{\"type\":\"object\",\"properties\":{\"query\":{\"type\":\"string\",\"description\":\"Search query for tools or connectors to load.\"},"
        "\"limit\":{\"type\":\"integer\",\"description\":\"Maximum number of tool groups to return.\"}},\"required\":[\"query\"]}}}");
    t["function"].put("name",chat_name);
    return t;
}
struct r2c_pending{
    string ns,name,prefer;
    int kind;
    json_mut tool;
};
static string r2c_tool_name(const json_mut& tool){
    json_mut n=tool["function"]["name"];
    if(!n)n=tool["name"];
    return r2c_trim(n.valuestring());
}
static void r2c_collect_tool(const json_mut& tool,set<pair<string,string>>& seen,vector<r2c_pending>& out){
    json_doc& doc=*tool.f;
    if(tool.IsString()){//只给名字的按custom工具处理
        json_mut t=doc.parse("{\"type\":\"custom\"}");
        t.put("name",tool.valuestring());
        r2c_collect_tool(t,seen,out);
        return;
    }
    if(!tool.IsObject())return;
    string type=tool["type"].valuestring();
    if(type=="function"||type=="custom"){
        string name=r2c_tool_name(tool);
        if(name.empty()||!seen.insert({"",name}).second)return;
        out.push_back({"",name,name,type=="custom"?2:0,tool.clone()});
    }else if(type=="tool_search"){
        if(!seen.insert({"",R2C_TOOL_SEARCH}).second)return;
        out.push_back({"",R2C_TOOL_SEARCH,R2C_TOOL_SEARCH,3,json_mut{nullptr,&doc}});
    }else if(type=="namespace"){
        string ns=r2c_trim(tool["name"].valuestring());
        if(ns.empty())return;
        for(json_arr_iter children(tool.has("tools")?tool["tools"]:tool["children"]);children.next();){
            json_mut child=children.value();
            if(!(child["type"]=="function"))continue;
            string name=r2c_tool_name(child);
            if(name.empty()||!seen.insert({ns,name}).second)continue;
            out.push_back({ns,name,r2c_flatten(ns,name),1,child.clone()});
        }
    }
    //web_search等托管工具completions没有对应，丢弃
}
//input里随条目声明的工具：tool_search_output(动态加载的工具组)、additional_tools(codex 0.154+)
static void r2c_collect_input_tools(const json_mut& v,set<pair<string,string>>& seen,vector<r2c_pending>& out){
    if(v.IsArray()){
        for(json_arr_iter entries(v);entries.next();)r2c_collect_input_tools(entries.value(),seen,out);
        return;
    }
    if(!v.IsObject())return;
    if((v["type"]=="tool_search_output"||v["type"]=="additional_tools")&&v["tools"].IsArray())for(json_arr_iter tools_iter(v["tools"]);tools_iter.next();)r2c_collect_tool(tools_iter.value(),seen,out);
    for(json_obj_iter fields(v);fields.next();)r2c_collect_input_tools(fields.value(),seen,out);
}
//登记所有工具并给每个工具定一个completions工具名，返回completions的tools数组
static json_mut r2c_build_tools(r2c_state* st,const json_mut& u){
    json_doc& doc=*u.f;
    set<pair<string,string>> seen;
    vector<r2c_pending> pend;
    for(json_arr_iter tools_iter(u["tools"]);tools_iter.next();)r2c_collect_tool(tools_iter.value(),seen,pend);
    r2c_collect_input_tools(u["input"],seen,pend);
    map<string,int> count;
    set<string> used;
    for(auto& p:pend)count[p.prefer]++;
    vector<string> names(pend.size());
    //不超长、不冲突的先占用原名（顶层工具与namespace工具撞名时顶层的保留原名）
    for(size_t i=0;i<pend.size();i++){
        r2c_pending& p=pend[i];
        if(!r2c_blank(p.prefer)&&p.prefer.size()<=R2C_NAME_MAX&&(count[p.prefer]==1||p.ns.empty())&&used.insert(p.prefer).second)names[i]=p.prefer;
    }
    for(size_t i=0;i<pend.size();i++){
        if(!names[i].empty())continue;
        for(int k=0;;k++){
            string cand=r2c_disambiguate(pend[i].ns,pend[i].name,k);
            if(used.insert(cand).second){names[i]=cand;break;}
        }
    }
    json_mut tools=doc.make_array();
    for(size_t i=0;i<pend.size();i++){
        r2c_pending& p=pend[i];
        tools.push_back_nocpy(p.kind==2?r2c_custom_tool(p.tool,names[i]):p.kind==3?r2c_tool_search_tool(doc,names[i]):r2c_function_tool(p.tool,names[i]));
        st->ident[{p.ns,p.name}]=names[i];
        r2c_tool spec;
        spec.kind=p.kind;
        spec.name=p.name;
        spec.ns=p.ns;
        st->tools[names[i]]=spec;
    }
    return tools;
}
//历史里的function_call、tool_choice用的名字 -> completions工具名
static string r2c_chat_name(r2c_state* st,const string& name,const string& ns_raw){
    string ns=r2c_trim(ns_raw),t=r2c_trim(name);
    if(!t.empty()){
        auto it=st->ident.find({ns,t});
        if(it!=st->ident.end())return it->second;
    }
    if(!ns.empty())return r2c_flatten(ns,t);
    if(t.size()>R2C_NAME_MAX)return r2c_disambiguate("",t,0);
    return name;
}

// ===== 请求转换：思考文本 =====
static string r2c_detail_part(const json_mut& v){
    for(const char* k:{"text","content","summary"})if(*v[k].valuestring())return v[k].valuestring();
    string r;
    for(json_arr_iter parts_iter(v["parts"]);parts_iter.next();){
        json_mut p=parts_iter.value();
        string t=r2c_detail_part(p);
        if(!t.empty())r+=(r.empty()?"":"\n\n")+t;
    }
    return r;
}
//穷举上游/客户端可能的思考字段：reasoning_content > reasoning(字符串/对象) > reasoning_details
static string r2c_reasoning_field(const json_mut& v){
    for(const char* k:{"reasoning_content","reasoning"})if(*v[k].valuestring())return v[k].valuestring();
    json_mut r=v["reasoning"];
    for(const char* k:{"content","text","summary"})if(*r[k].valuestring())return r[k].valuestring();
    json_mut d=v["reasoning_details"];
    if(d.IsString())return d.valuestring();
    if(d.IsObject())return r2c_detail_part(d);
    string s;
    for(json_arr_iter parts_iter(d);parts_iter.next();){
        json_mut p=parts_iter.value();
        string t=r2c_detail_part(p);
        if(!t.empty())s+=(s.empty()?"":"\n\n")+t;
    }
    return s;
}
//reasoning条目的文本：优先直接字段，否则把summary各段拼起来
static string r2c_summary_text(const json_mut& v){
    for(const char* k:{"reasoning_content","content","text"})if(*v[k].valuestring())return v[k].valuestring();
    json_mut s=v["summary"];
    if(s.IsString())return s.valuestring();
    string r;
    for(json_arr_iter parts_iter(s);parts_iter.next();){
        json_mut p=parts_iter.value();
        string t=p["text"].IsString()?p["text"].valuestring():p["content"].IsString()?p["content"].valuestring():p.valuestring();
        if(!t.empty())r+=(r.empty()?"":"\n\n")+t;
    }
    return r;
}
static void r2c_add_reasoning(string& pending,const string& raw,bool unique){
    string r=r2c_trim(raw);
    if(r.empty()||(unique&&pending.find(r)!=string::npos))return;
    pending+=(pending.empty()?"":"\n\n")+r;
}
static void r2c_set_reasoning(json_mut& m,const string& raw){//已有reasoning_content时追加
    string r=r2c_trim(raw);
    if(r.empty())return;
    string old=m["reasoning_content"].valuestring();
    m.put("reasoning_content",old.empty()?r:old+"\n\n"+r);
}
static void r2c_attach(json_mut& m,string& pending){
    string r;
    r.swap(pending);
    r2c_set_reasoning(m,r);
}
static vector<string> r2c_segments(const string& s){
    vector<string> r;
    for(size_t b=0;b<=s.size();){
        size_t e=s.find("\n\n",b);
        if(e==string::npos)e=s.size();
        string t=r2c_trim(s.substr(b,e-b));
        if(!t.empty())r.push_back(t);
        b=e+2;
    }
    return r;
}
//按段去重后追加（工具调用条目各自带着同一段思考时不重复）
static void r2c_attach_unique(json_mut& m,string& pending){
    string r;
    r.swap(pending);
    vector<string> have=r2c_segments(m["reasoning_content"].valuestring()),all=have;
    for(auto& s:r2c_segments(r))if(find(have.begin(),have.end(),s)==have.end())all.push_back(s);
    if(all.size()==have.size())return;
    string merged;
    for(auto& s:all)merged+=(merged.empty()?"":"\n\n")+s;
    m.put("reasoning_content",merged);
}

// ===== 请求转换：内容块 =====
static json_mut r2c_image_part(const json_mut& p){
    json_doc& doc=*p.f;
    json_mut iu=p["image_url"];
    if(!iu)return json_mut{nullptr,&doc};
    json_mut b=doc.parse("{\"type\":\"image_url\"}");
    if(iu.IsObject())b.put("image_url",iu);
    else{
        b.put_nocpy("image_url",doc.make_object());
        b["image_url"].put("url",iu.valuestring());
    }
    return b;
}
static json_mut r2c_file_part(const json_mut& p){
    json_doc& doc=*p.f;
    if(!p.has("file_id")&&!p.has("file_data"))return json_mut{nullptr,&doc};
    json_mut b=doc.parse("{\"type\":\"file\",\"file\":{}}");
    for(const char* k:{"file_id","file_data","filename"})if(p.has(k))b["file"].put(k,p[k]);
    return b;
}
static string r2c_role(const string& role){
    if(role=="system"||role=="developer")return "system";
    if(role=="assistant"||role=="tool")return role;
    return "user";
}
//responses的content(字符串或内容块数组) -> completions的content；没有图片等非文本块时合并成一个字符串
static json_mut r2c_content(const json_mut& content){
    json_doc& doc=*content.f;
    if(!content.IsArray())return content.clone();
    json_mut parts=doc.make_array();
    bool media=false;
    for(json_arr_iter parts_iter(content);parts_iter.next();){
        json_mut p=parts_iter.value();
        string type=p["type"].valuestring();
        json_mut b{nullptr,&doc};
        if(type=="input_text"||type=="output_text"||type=="text"||type=="refusal"){
            string t=p[type=="refusal"?"refusal":"text"].valuestring();
            if(!t.empty())parts.push_back_nocpy(r2c_text_part(doc,t));
            continue;
        }else if(type=="input_image")b=r2c_image_part(p);
        else if(type=="input_file")b=r2c_file_part(p);
        else if(type=="input_audio"&&p["input_audio"]){
            b=doc.parse("{\"type\":\"input_audio\"}");
            b.put("input_audio",p["input_audio"]);
        }
        if(!b)continue;
        parts.push_back_nocpy(b);
        media=true;
    }
    if(media)return parts;
    string text;
    bool first=true;
    for(json_arr_iter parts_iter(parts);parts_iter.next();){
        json_mut p=parts_iter.value();
        if(!first)text+="\n";
        first=false;
        text+=p["text"].valuestring();
    }
    return doc.make(text);
}
//把工具结果里的图片/文件块换成占位文本，媒体本体收集到parts（completions的tool消息只能是文本）
static int r2c_strip_media(json_mut output,json_mut& parts,const char* marker){
    json_doc& doc=*output.f;
    if(!output.IsArray())return 0;
    int n=0;
    for(json_arr_iter parts_iter(output);parts_iter.next();){
        json_mut p=parts_iter.value();
        json_mut m=p["type"]=="input_image"?r2c_image_part(p):p["type"]=="input_file"?r2c_file_part(p):json_mut{nullptr,&doc};
        if(!m)continue;
        parts.push_back_nocpy(m);
        p.replace_nocpy(r2c_text_part(doc,marker));
        n++;
    }
    return n;
}
static string r2c_output_text(const json_mut& out){
    if(out.IsString())return out.valuestring();
    return out?out.stringify_string():string();
}
static string r2c_args(const json_mut& v){//工具参数统一成字符串，空的给"{}"
    if(v.IsString())return r2c_blank(v.valuestring())?"{}":v.valuestring();
    return v?v.stringify_string():string("{}");
}

// ===== 请求转换：input条目 -> messages =====
struct r2c_conv{
    json_doc& doc;
    explicit r2c_conv(json_doc& doc):doc(doc){}
    r2c_state* st=0;
    vector<json_mut> msgs;
    vector<json_mut> calls;//还没落到assistant消息上的tool_calls
    vector<json_mut> media;//上一批工具结果里搬出来的媒体，等工具结果段结束后作为user消息发出
    vector<json_mut> orphans;//没有配对tool_calls的工具结果，等回合边界降级成user消息
    string reasoning;//还没归属的思考，前向附挂到其后的assistant消息/工具调用
    int last_assistant=-1;
    set<string> known;//已登记的tool_call id
};
static bool r2c_is_system(const json_mut& m){
    return m["role"]=="system"&&m["content"].IsString();
}
static bool r2c_is_result(const json_mut& item){
    return item["type"]=="function_call_output"||item["type"]=="custom_tool_call_output"||item["type"]=="tool_search_output";
}
static bool r2c_is_part_type(const string& type){
    return type=="input_text"||type=="input_image"||type=="input_file"||type=="input_audio";
}
//system/developer的纯文本消息单独拿出来（之后由r2c_collapse_system决定并入首条还是原位改成user）
static json_mut r2c_hoisted(const json_mut& item){
    json_doc& doc=*item.f;
    static const set<string> skip={"function_call","custom_tool_call","tool_search_call","function_call_output","custom_tool_call_output","tool_search_output",
        "reasoning","compaction_trigger","compaction","compaction_summary","context_compaction","additional_tools"};
    string type=item["type"].valuestring();
    if(skip.count(type)||!item["role"].IsString()||r2c_role(item["role"].valuestring())!="system")return json_mut{nullptr,&doc};
    json_mut content{nullptr,&doc};
    if(r2c_is_part_type(type)){
        json_mut arr=doc.make_array();
        arr.push_back(item);
        content=r2c_content(arr);
    }else content=r2c_content(item["content"]);
    if(!content.IsString())return json_mut{nullptr,&doc};
    return r2c_msg("system",std::move(content));
}
static void r2c_flush_media(r2c_conv& c){
    json_doc& doc=c.doc;
    if(c.media.empty())return;
    json_mut parts=doc.make_array();
    for(auto& p:c.media)parts.push_back_nocpy(p);
    c.media.clear();
    c.msgs.push_back(r2c_msg("user",std::move(parts)));
}
static void r2c_queue_media(r2c_conv& c,const string& call_id,const json_mut& parts){
    json_doc& doc=c.doc;
    if(!parts.size())return;
    c.media.push_back(r2c_text_part(doc,"[media output of tool call "+call_id+"]"));
    for(json_arr_iter parts_iter(parts);parts_iter.next();)c.media.push_back(parts_iter.value());
}
static void r2c_attach_prev(r2c_conv& c){//尾部/回合边界的思考回溯挂到上一条assistant，挂不上就丢弃，不跨user回合
    string r;
    r.swap(c.reasoning);
    if(c.last_assistant<0||c.last_assistant>=(int)c.msgs.size())return;
    json_mut& m=c.msgs[c.last_assistant];
    if(m["role"]=="assistant")r2c_set_reasoning(m,r);
}
static void r2c_flush_calls(r2c_conv& c){
    json_doc& doc=c.doc;
    if(c.calls.empty())return;
    json_mut arr=doc.make_array();
    for(auto& t:c.calls)arr.push_back_nocpy(t);
    c.calls.clear();
    //同一轮里先说明文字再调工具：合并到紧邻的assistant消息上，单独一条纯文本assistant会教模型说完就停
    int idx=-1;
    for(int i=(int)c.msgs.size()-1;i>=0;i--)if(!r2c_is_system(c.msgs[i])){idx=i;break;}
    if(idx>=0&&c.msgs[idx]["role"]=="assistant"&&!c.msgs[idx]["tool_calls"].size()){
        c.msgs[idx].put_nocpy("tool_calls",arr);
        r2c_attach_unique(c.msgs[idx],c.reasoning);
        c.last_assistant=idx;
        return;
    }
    r2c_flush_media(c);//上一批工具结果的媒体要在新一轮assistant之前
    json_mut m=doc.parse("{\"role\":\"assistant\",\"content\":null}");
    m.put_nocpy("tool_calls",arr);
    r2c_attach(m,c.reasoning);
    c.last_assistant=c.msgs.size();
    c.msgs.push_back(m);
}
static void r2c_push(r2c_conv& c,json_mut m){
    string role=m["role"].valuestring();
    if(role=="assistant")c.last_assistant=c.msgs.size();
    else if(role!="tool")c.last_assistant=-1;
    c.msgs.push_back(m);
}
static void r2c_flush_orphans(r2c_conv& c){
    json_doc& doc=c.doc;
    for(auto& item:c.orphans){
        string id=item["call_id"].valuestring(),text=R2C_ORPHAN;
        if(!id.empty())text+=" (call_id: "+id+")";
        json_mut out=item["output"].clone(),parts=doc.make_array();
        bool has_media=r2c_strip_media(out,parts,R2C_MEDIA_ATTACHED)>0;
        text+="\n"+r2c_output_text(out);
        if(!has_media){
            c.msgs.push_back(r2c_msg_text(doc,"user",text));
            continue;
        }
        json_mut content=doc.make_array();
        content.push_back_nocpy(r2c_text_part(doc,text));
        for(json_arr_iter parts_iter(parts);parts_iter.next();)content.push_back(parts_iter.value());
        c.msgs.push_back(r2c_msg("user",std::move(content)));
    }
    c.orphans.clear();
}
static json_mut r2c_user_item(json_doc& doc,const string& text){
    json_mut m=doc.parse("{\"type\":\"message\",\"role\":\"user\",\"content\":[{\"type\":\"input_text\"}]}");
    m["content"][(size_t)0].put("text",text);
    return m;
}
static void r2c_item(r2c_conv& c,const json_mut& item){
    json_doc& doc=c.doc;
    string type=item["type"].valuestring();
    if(type=="function_call"||type=="custom_tool_call"||type=="tool_search_call"){
        r2c_add_reasoning(c.reasoning,r2c_reasoning_field(item),true);
        string id=item["call_id"]?item["call_id"].valuestring():item["id"].valuestring(),name,args;
        if(type=="function_call"){
            name=r2c_chat_name(c.st,item["name"].valuestring(),item["namespace"].valuestring());
            args=r2c_args(item["arguments"]);
        }else if(type=="custom_tool_call"){
            name=r2c_chat_name(c.st,item["name"].valuestring(),"");
            json_mut arg=doc.make_object();
            if(item.has("input"))arg.put("input",item["input"]);
            else arg.put("input","");
            args=arg.stringify_string();
        }else{
            name=R2C_TOOL_SEARCH;
            args=item["arguments"]?item["arguments"].stringify_string():string("{}");
        }
        json_mut call=doc.parse("{\"type\":\"function\",\"function\":{}}");
        call.put("id",id);
        call["function"].put("name",name);
        call["function"].put("arguments",args);
        json_mut extra=item["extra_content"];
        if(extra.IsObject()&&extra.size())call.put("extra_content",extra);
        if(!id.empty())c.known.insert(id);
        c.calls.push_back(call);
    }else if(r2c_is_result(item)){
        string id=item["call_id"].valuestring();
        if(id.empty()||!c.known.count(id)){
            //立刻降级输出会夹在并行工具结果中间形成 tool,user,tool，严格上游会400
            c.orphans.push_back(item);
            return;
        }
        r2c_flush_calls(c);
        json_mut parts=doc.make_array();
        string content;
        if(type=="function_call_output"){
            if(item["output"].IsArray()){
                json_mut out=item["output"].clone();
                if(r2c_strip_media(out,parts,R2C_MEDIA_MOVED))content=out.stringify_string();
            }
            if(!parts.size())content=r2c_output_text(item["output"]);
        }else{//custom_tool_call_output/tool_search_output保留整个条目
            if(item["output"].IsArray()){
                json_mut whole=item.clone();
                if(r2c_strip_media(whole["output"],parts,R2C_MEDIA_MOVED))content=whole.stringify_string();
            }
            if(!parts.size())content=item.stringify_string();
        }
        r2c_queue_media(c,id,parts);
        json_mut m=doc.parse("{\"role\":\"tool\"}");
        m.put("tool_call_id",id);
        m.put("content",content);
        c.msgs.push_back(m);
    }else if(type=="reasoning"){
        r2c_add_reasoning(c.reasoning,r2c_summary_text(item),false);
    }else if(type=="compaction_trigger"){//压缩触发条目换成压缩提示词
        r2c_item(c,r2c_user_item(doc,R2C_COMPACT_PROMPT));
    }else if(type=="compaction"||type=="compaction_summary"||type=="context_compaction"){//历史里的压缩条目换成摘要正文
        string enc=item["encrypted_content"].valuestring(),summary;
        if(enc.empty())return;
        size_t n=strlen(R2C_COMPACT_PREFIX);
        bool own=enc.compare(0,n,R2C_COMPACT_PREFIX)==0&&r2c_b64_decode(enc.substr(n),summary);
        r2c_item(c,r2c_user_item(doc,own?R2C_SUMMARY_PREFIX+("\n"+summary):string(R2C_OPAQUE_COMPACTION)));
    }else if(type=="additional_tools"){
        //只是工具声明的载体（已在r2c_build_tools里登记），不是消息
    }else{
        json_mut sys=r2c_hoisted(item);
        if(sys){
            r2c_flush_calls(c);
            c.msgs.push_back(sys);
            return;
        }
        bool part=r2c_is_part_type(type);//裸内容块当作一条消息
        if(!part&&!item.has("role")&&!item.has("content")){
            if(c.media.empty())r2c_flush_calls(c);
            return;
        }
        r2c_flush_calls(c);
        r2c_flush_media(c);
        string role=r2c_role(item["role"].valuestring());
        json_mut content{nullptr,&doc};
        if(part){
            json_mut arr=doc.make_array();
            arr.push_back(item);
            content=r2c_content(arr);
        }else content=r2c_content(item["content"]);
        json_mut m=r2c_msg(role,std::move(content));
        if(role=="assistant"){
            if(!part)r2c_add_reasoning(c.reasoning,r2c_reasoning_field(item),false);
            r2c_attach(m,c.reasoning);
        }else r2c_attach_prev(c);
        r2c_push(c,std::move(m));
    }
}

// ===== 请求转换：messages整理 =====
static void r2c_append_context(json_mut& m,const string& text){
    json_doc& doc=*m.f;
    json_mut content=m["content"];
    if(content.IsString())m.put("content",string(content.valuestring())+(!*content.valuestring()?"":"\n\n")+text);
    else if(content.IsArray())content.push_back_nocpy(r2c_text_part(doc,text));
    else m.put("content",text);
}
//历史里参数不是合法JSON对象的工具调用（比如被截断）会让严格上游之后每一轮都400：调用和它的结果都改成文字留在原assistant消息里
static void r2c_fix_invalid_calls(json_doc& doc,vector<json_mut>& msgs){
    vector<json_mut> out;
    map<string,int> owners;
    for(auto& m:msgs){
        if(m["role"]=="assistant"&&m["tool_calls"].IsArray()){
            json_mut keep=doc.make_array();
            vector<string> notes;
            for(json_arr_iter calls_iter(m["tool_calls"]);calls_iter.next();){
                json_mut call=calls_iter.value();
                json_mut idj=call["id"],args=call["function"]["arguments"];
                string id=idj.valuestring();
                if(idj.IsString())owners.erase(id);//之后合法的调用可能复用同一个id
                if(!(call["type"]=="function")||args.IsObject()||(args.IsString()&&doc.parse(args.valuestring()).IsObject())){
                    keep.push_back(call);
                    continue;
                }
                if(!id.empty())owners[id]=out.size();
                string name=call["function"]["name"].IsString()?call["function"]["name"].valuestring():"<unknown>";
                notes.push_back("[Historical tool call with invalid arguments; context only, not a new tool invocation]\nname: "+name+"\ncall_id: "+(idj.IsString()?id:"<missing>")+
                    "\narguments: "+(args.IsString()?args.valuestring():args?args.stringify_string():"<missing>"));
            }
            if(!notes.empty()){
                if(keep.size())m.put_nocpy("tool_calls",keep);
                else m.erase("tool_calls");
                for(auto& n:notes)r2c_append_context(m,n);
            }
        }else if(m["role"]=="tool"&&m["tool_call_id"].IsString()){
            auto it=owners.find(m["tool_call_id"].valuestring());
            if(it!=owners.end()){
                json_mut content=m["content"];
                r2c_append_context(out[it->second],"[Historical tool result for invalid call "+it->first+"; context only]\n"+
                    (content.IsString()?content.valuestring():content?content.stringify_string():"<missing>"));
                continue;
            }
        }
        out.push_back(m);
    }
    msgs.swap(out);
}
static bool r2c_empty_content(const json_mut& c){
    return !c||c.IsNull()||(c.IsString()&&!*c.valuestring())||(c.IsArray()&&!c.size());
}
static json_mut r2c_as_parts(const json_mut& c){
    json_doc& doc=*c.f;
    if(c.IsArray())return c.clone();
    json_mut a=doc.make_array();
    if(c.IsString())a.push_back_nocpy(r2c_text_part(doc,c.valuestring()));
    else a.push_back(c);
    return a;
}
static void r2c_merge_content(json_mut& target,const json_mut& content){
    if(r2c_empty_content(content))return;
    json_mut old=target["content"];
    if(r2c_empty_content(old)){
        target.put("content",content);
        return;
    }
    if(old.IsString()&&content.IsString()){
        target.put("content",string(old.valuestring())+"\n"+string(content.valuestring()));
        return;
    }
    json_mut parts=r2c_as_parts(old);
    for(json_arr_iter parts_iter(r2c_as_parts(content));parts_iter.next();)parts.push_back(parts_iter.value());
    target.put_nocpy("content",parts);
}
//deepseek严格校验工具结果必须紧跟在带tool_calls的assistant之后：结果没到齐前回放的assistant内容并到那条消息上
static void r2c_coalesce_tool_turns(json_doc& doc,vector<json_mut>& msgs){
    vector<json_mut> out;
    int open=-1;
    set<string> pend;
    for(auto& m:msgs){
        string role=m["role"].valuestring();
        if(role=="assistant"){
            for(json_arr_iter calls_iter(m["tool_calls"]);calls_iter.next();)if(*calls_iter.value()["id"].valuestring())pend.insert(calls_iter.value()["id"].valuestring());
            if(open>=0){
                json_mut& t=out[open];
                r2c_merge_content(t,m["content"]);
                string r=m["reasoning_content"].valuestring();
                r2c_attach_unique(t,r);
                if(m["tool_calls"].size()){
                    if(!t["tool_calls"].IsArray())t.put_nocpy("tool_calls",doc.make_array());
                    for(json_arr_iter calls_iter(m["tool_calls"]);calls_iter.next();)t["tool_calls"].push_back(calls_iter.value());
                }
                continue;
            }
            if(!pend.empty())open=out.size();
        }else if(role=="tool"){
            pend.erase(m["tool_call_id"].valuestring());
            if(pend.empty())open=-1;
        }else{
            open=-1;
            pend.clear();
        }
        out.push_back(m);
    }
    msgs.swap(out);
}
//MiniMax等只允许首条是system：开头的system合并成首条；会话中途、后面紧接user的system（codex新回合开头插的developer指令）原位改成user，
//不拼进首条以免改动已发过的前缀导致上游缓存失效；其余中途system（夹在工具循环里）仍拼进首条
static void r2c_collapse_system(json_doc& doc,vector<json_mut>& msgs){
    int n=msgs.size();
    vector<bool> followed(n,false);
    bool next_user=false;
    for(int i=n-1;i>=0;i--){
        followed[i]=next_user;
        if(!r2c_is_system(msgs[i]))next_user=msgs[i]["role"]=="user";
    }
    string head;
    vector<json_mut> out;
    bool seen=false;
    out.push_back(json_mut{nullptr,&doc});//首条system的位置
    for(int i=0;i<n;i++){
        if(!r2c_is_system(msgs[i])){
            seen=true;
            out.push_back(std::move(msgs[i]));
            continue;
        }
        string text=msgs[i]["content"].valuestring();
        if(r2c_blank(text))continue;
        if(seen&&followed[i])out.push_back(r2c_msg_text(doc,"user",text));
        else head+=(head.empty()?"":"\n\n")+text;
    }
    if(head.empty())out.erase(out.begin());
    else out[0]=r2c_msg_text(doc,"system",head);
    msgs.swap(out);
}
static bool r2c_o_series(const string& model){//o1/o3/o4-mini等
    return model.size()>1&&model[0]=='o'&&isdigit((unsigned char)model[1]);
}
//认识的、支持reasoning_effort的模型：o系列、gpt-5及以后、grok-4.5及以后、grok-build
static bool r2c_supports_effort(const string& model){
    string m=r2c_lower(model);
    if(r2c_o_series(m))return true;
    if(r2c_starts(m,"gpt-")&&m.size()>4&&isdigit((unsigned char)m[4])&&m[4]>='5')return true;
    if(r2c_starts(m,"grok-4.")&&m.size()>7&&isdigit((unsigned char)m[7])&&atoi(m.c_str()+7)>=5)return true;
    return r2c_starts(m,"grok-build-");
}
static bool r2c_is_deepseek(const string& model){
    string name=r2c_lower(model);
    size_t p=name.rfind('/');
    if(p!=string::npos)name=name.substr(p+1);
    return name=="deepseek"||r2c_starts(name,"deepseek-");
}

void responses2completions_request(json_mut& u,void*& internal,const char* model_name){
    json_doc& doc=*u.f;
    r2c_state* st=new r2c_state();
    st->created=time(0);
    string model=model_name&&*model_name?model_name:u["model"].valuestring();
    st->model=model;
    internal=st;
    json_mut tools=r2c_build_tools(st,u),input=u["input"];
    r2c_conv c(doc);
    c.st=st;
    //instructions -> 首条system
    string instructions=u["instructions"].valuestring();
    for(json_arr_iter parts_iter(u["instructions"]);parts_iter.next();){
        json_mut p=parts_iter.value();
        string t=p["text"].IsString()?p["text"].valuestring():p.valuestring();
        if(!t.empty())instructions+=(instructions.empty()?"":"\n\n")+t;
    }
    if(!instructions.empty())c.msgs.push_back(r2c_msg_text(doc,"system",instructions));
    if(input.IsString())c.msgs.push_back(r2c_msg_text(doc,"user",input.valuestring()));
    else if(input.IsArray())for(json_arr_iter items(input);items.next();){
        json_mut item=items.value();
        if(item["type"]=="compaction_trigger")st->compaction=true;
        if(!r2c_is_result(item)&&!r2c_hoisted(item))r2c_flush_orphans(c);//非工具结果条目即回合边界
        r2c_item(c,item);
    }else if(input.IsObject())r2c_item(c,input);
    r2c_flush_orphans(c);
    r2c_flush_media(c);
    r2c_flush_calls(c);
    r2c_attach_prev(c);
    r2c_fix_invalid_calls(doc,c.msgs);
    if(r2c_is_deepseek(model))r2c_coalesce_tool_turns(doc,c.msgs);
    //kimi、deepseek等思考模型要求带tool_calls的assistant消息必须有非空reasoning_content，历史里没有思考时补占位
    for(auto& m:c.msgs)if(m["role"]=="assistant"&&m["tool_calls"].size()&&r2c_blank(m["reasoning_content"].valuestring()))m.put("reasoning_content","tool call");
    r2c_collapse_system(doc,c.msgs);
    json_mut msgs=doc.make_array();
    for(auto& m:c.msgs){
        //压缩后只有图片的用户消息会变成空文本，严格上游报message content cannot be empty
        if(m["role"]=="user"&&((m["content"].IsString()&&!*m["content"].valuestring())||(m["content"].IsArray()&&!m["content"].size())))continue;
        msgs.push_back_nocpy(m);
    }
    json_mut r=doc.make_object();
    auto copy=[&](const char* from,const char* to){
        if(u.has(from)&&!u[from].IsNull())r.put(to,u[from]);
    };
    copy("model","model");
    r.put_nocpy("messages",msgs);
    copy("max_output_tokens",r2c_o_series(model)?"max_completion_tokens":"max_tokens");
    for(const char* k:{"max_tokens","max_completion_tokens","temperature","top_p","stream"})copy(k,k);
    if(r2c_supports_effort(model))if(u["reasoning"]["effort"].IsString())r.put("reasoning_effort",u["reasoning"]["effort"]);
    //压缩回合只要一段摘要，不带工具和结构化输出
    bool has_tools=tools.size()&&!st->compaction;
    if(has_tools){
        r.put_nocpy("tools",tools);
        //tool_choice: {type:function/custom/tool_search,name} -> {type:function,function:{name}}，字符串形式(auto/none/required)两边一致
        json_mut tc=u["tool_choice"];
        string tct=tc["type"].valuestring();
        if(tct=="function"||tct=="custom"||tct=="tool_search"){
            json_mut choice=doc.parse("{\"type\":\"function\",\"function\":{}}");
            choice["function"].put("name",tct=="tool_search"?string(R2C_TOOL_SEARCH):r2c_chat_name(st,tc["name"].valuestring(),tct=="function"?tc["namespace"].valuestring():string()));
            r.put_nocpy("tool_choice",choice);
        }else copy("tool_choice","tool_choice");
        copy("parallel_tool_calls","parallel_tool_calls");//没有tools时严格上游不接受这两个字段
    }
    for(const char* k:{"frequency_penalty","logit_bias","logprobs","metadata","n","presence_penalty","response_format","seed","service_tier","stop","stream_options","top_logprobs","user"}){
        if(st->compaction&&!strcmp(k,"response_format"))continue;
        copy(k,k);
    }
    //stream_options.reasoning_summary_delivery是responses的字段，严格上游收到会422
    if(r["stream_options"].IsObject()){
        r["stream_options"].erase("reasoning_summary_delivery");
        if(!r["stream_options"].size())r.erase("stream_options");
    }
    u.replace_nocpy(r);
}

// ===== 响应转换 completions -> responses =====
static ll r2c_num(const json_mut& v){
    return v.IsNumber()&&v.valuedouble()>0?(ll)v.valuedouble():0;
}
//completions的usage -> responses的usage，两边的input都含缓存
static json_mut r2c_usage(json_doc& doc,const json_mut& u){
    ll input=r2c_num(u.has("prompt_tokens")?u["prompt_tokens"]:u["input_tokens"]),output=r2c_num(u.has("completion_tokens")?u["completion_tokens"]:u["output_tokens"]);
    ll cached=0,write=0;
    //显式0按未上报处理继续往后找（部分中转把靠前的字段写死为0），最后是deepseek文档里的prompt_cache_hit_tokens
    for(json_mut v:{u["cache_read_input_tokens"],u["prompt_tokens_details"]["cached_tokens"],u["input_tokens_details"]["cached_tokens"],u["prompt_cache_hit_tokens"]})if(!cached)cached=r2c_num(v);
    for(json_mut v:{u["cache_creation_input_tokens"],u["input_tokens_details"]["cache_write_tokens"],u["prompt_tokens_details"]["cache_write_tokens"]})if(v.IsNumber())write=r2c_num(v);
    json_mut r=doc.parse("{\"input_tokens_details\":{}}");
    r.put("input_tokens",input);
    r["input_tokens_details"].put("cached_tokens",cached);
    if(write)r["input_tokens_details"].put("cache_write_tokens",write);
    r.put("output_tokens",output);
    json_mut details=u["completion_tokens_details"].IsObject()?u["completion_tokens_details"].clone(doc):doc.make_object();
    if(!details.has("reasoning_tokens"))details.put("reasoning_tokens",0);
    r.put_nocpy("output_tokens_details",details);
    r.put("total_tokens",(u["total_tokens"].IsNumber()?r2c_num(u["total_tokens"]):input+output));
    return r;
}
static string r2c_response_id(const string& id){
    return r2c_starts(id,"resp_")?id:"resp_"+id;
}
//message条目的id必须以msg_开头，否则codex回放给原生responses上游时会被拒
static string r2c_message_id(const string& response_id){
    return "msg_"+(r2c_starts(response_id,"resp_")?response_id.substr(5):response_id);
}
//思考条目的id：rs_<回复id>_<输出序号>，末尾带序号才不会被官方当成自己签发的去回查
static string r2c_reasoning_id(const string& response_id,int oi){
    return "rs_"+response_id+"_"+to_string(oi);
}
static bool r2c_is_custom(r2c_state* st,const string& chat_name){
    auto it=st->tools.find(chat_name);
    return it!=st->tools.end()&&it->second.kind==2;
}
//custom工具的arguments是{"input":"..."}，取回原始字符串
static string r2c_custom_input(const string& args){
    if(r2c_blank(args))return string();
    json_doc doc(args.data(),args.size());
    json_const a=doc;
    return a.IsObject()&&a["input"].IsString()?a["input"].valuestring():args;
}
//completions的工具调用 -> responses的function_call/custom_tool_call/tool_search_call条目，名字按请求时的登记还原
static json_mut r2c_call_item(r2c_state* st,const string& call_id,const char* status,const string& chat_name,const string& args,const string& reasoning){
    json_doc& doc=st->saved;
    auto it=st->tools.find(chat_name);
    int kind=it==st->tools.end()?0:it->second.kind;
    json_mut item=doc.make_object();
    if(kind!=3)item.put("id",(kind==2?"ctc_":"fc_")+call_id);
    item.put("type",kind==3?"tool_search_call":kind==2?"custom_tool_call":"function_call");
    item.put("status",status);
    item.put("call_id",call_id);
    if(kind==3){
        item.put("execution","client");
        json_mut parsed=doc.parse(args);
        if(r2c_blank(args))parsed=doc.make_object();
        else if(!parsed.IsObject()){
            parsed=doc.make_object();
            parsed.put("query",args);
        }
        item.put_nocpy("arguments",parsed);
    }else if(kind==2){
        item.put("name",it->second.name);
        item.put("input",r2c_custom_input(args));
    }else{
        item.put("name",it==st->tools.end()?chat_name:it->second.name);
        item.put("arguments",args);
        if(it!=st->tools.end()&&!it->second.ns.empty())item.put("namespace",it->second.ns);
    }
    string r=r2c_trim(reasoning);
    if(!r.empty())item.put("reasoning_content",r);
    return item;
}
//上游的各种错误体 -> responses的 {error:{message,type,code,param}}，保留type供下游判断rate_limit_error等
static json_mut r2c_error(const json_mut& body){
    json_doc& doc=*body.f;
    json_mut src=body["error"]?body["error"]:body;
    string message;
    for(json_mut v:{src["message"],src["detail"],src["status_msg"],src["base_resp"]["status_msg"],src})if(message.empty()&&v.IsString())message=v.valuestring();
    if(message.empty())message=src.stringify_string();//提取不出文本就把整个JSON带回去，方便排查
    json_mut r=doc.parse("{\"error\":{}}");
    json_mut e=r["error"];
    e.put("message",message);
    e.put("type",src["type"].IsString()?src["type"].valuestring():"upstream_error");
    //gemini超长时只给数字码，codex只认context_length_exceeded才会触发压缩
    if(r2c_lower(message).find("input token count exceeds the maximum number of tokens allowed")!=string::npos)e.put("code","context_length_exceeded");
    else{
        json_mut code=src.has("code")?src["code"]:src["base_resp"]["status_code"];
        e.put_nocpy("code",code?code.clone():doc.make_null());
    }
    e.put_nocpy("param",src["param"]?src["param"].clone():doc.make_null());
    return r;
}

// ----- 内联<think>拆分（MiniMax、deepseek系等把思考写在正文开头） -----
static const char* R2C_OPEN[2]={"<think>","<thinking>"};
static const char* R2C_CLOSE[2]={"</think>","</thinking>"};
static const char* R2C_SEP="\r\n";//标签与内容之间的分隔符只认换行，空格可能是正文缩进
static bool r2c_strip_open(const string& text,string& rest){
    string t=r2c_ltrim(text);
    for(const char* o:R2C_OPEN)if(r2c_starts(t,o)){
        rest=t.substr(strlen(o));
        return true;
    }
    return false;
}
static size_t r2c_find_close(const string& text,size_t& len){//最早出现的闭合标签，容忍开闭不配对
    size_t best=string::npos;
    for(const char* c:R2C_CLOSE){
        size_t p=text.find(c);
        if(p<best){
            best=p;
            len=strlen(c);
        }
    }
    return best;
}
static string r2c_rtrim_sep(const string& s){
    size_t e=s.find_last_not_of(R2C_SEP);
    return e==string::npos?string():s.substr(0,e+1);
}
static string r2c_ltrim_sep(const string& s){
    size_t b=s.find_first_not_of(R2C_SEP);
    return b==string::npos?string():s.substr(b);
}
//非流式：正文开头的think块拆成(思考,正文)；开头不是think块或没闭合时返回false
static bool r2c_split_think(const string& text,string& thinking,string& answer){
    string body;
    size_t len=0;
    if(!r2c_strip_open(text,body))return false;
    size_t p=r2c_find_close(body,len);
    if(p==string::npos)return false;
    thinking=r2c_ltrim_sep(r2c_rtrim_sep(body.substr(0,p)));
    answer=r2c_ltrim_sep(body.substr(p+len));
    return true;
}
static void r2c_think_text(r2c_state* st,const string& delta,string& text){
    if(!st->tstrip){
        text+=delta;
        return;
    }
    size_t b=delta.find_first_not_of(R2C_SEP);
    if(b==string::npos)return;//整个增量都是分隔符，正文还没开始
    st->tstrip=false;
    text+=delta.substr(b);
}
//思考态推进：闭合标签完整出现就拆块转正文；否则除了可能是闭合标签前缀的短尾，思考内容全部即时下发
static void r2c_think_drain(r2c_state* st,string& thinking,string& text){
    string& buf=st->tbuf;
    if(st->tstrip){
        buf.erase(0,min(buf.find_first_not_of(R2C_SEP),buf.size()));
        if(buf.empty())return;
        st->tstrip=false;
    }
    size_t len=0,p=r2c_find_close(buf,len);
    if(p!=string::npos){
        string b;
        b.swap(buf);
        st->tmode=2;
        st->tstrip=true;
        thinking+=r2c_rtrim_sep(b.substr(0,p));
        r2c_think_text(st,b.substr(p+len),text);
        return;
    }
    size_t partial=0;
    for(const char* c:R2C_CLOSE)for(size_t n=strlen(c)-1;n>partial;n--)if(buf.size()>=n&&buf.compare(buf.size()-n,n,c,n)==0){
        partial=n;
        break;
    }
    size_t keep=r2c_rtrim_sep(buf.substr(0,buf.size()-partial)).size();
    thinking+=buf.substr(0,keep);
    buf.erase(0,keep);
}
//喂入一个content增量，得到思考增量和正文增量
static void r2c_think_push(r2c_state* st,const string& delta,string& thinking,string& text){
    if(st->tmode==2)return r2c_think_text(st,delta,text);
    st->tbuf+=delta;
    if(st->tmode==1)return r2c_think_drain(st,thinking,text);
    string t=r2c_ltrim(st->tbuf),rest;
    if(t.empty())return;
    if(r2c_strip_open(st->tbuf,rest)){
        st->tmode=1;
        st->tstrip=true;
        st->tbuf=rest;
        return r2c_think_drain(st,thinking,text);
    }
    for(const char* o:R2C_OPEN)if(t.size()<strlen(o)&&!strncmp(o,t.c_str(),t.size()))return;//可能是开标签的前缀，继续等
    st->tmode=2;
    text+=st->tbuf;
    st->tbuf.clear();
}
//边界（工具调用/结束）冲刷残留：没闭合的think块按思考下发，检测中的缓冲按正文下发
static void r2c_think_flush(r2c_state* st,string& thinking,string& text){
    (st->tmode==1?thinking:text)+=st->tbuf;
    st->tbuf.clear();
    st->tmode=2;
    st->tstrip=false;
}

// ----- responses的SSE事件 -----
static json_mut r2c_event(json_doc& doc,const char* type){
    json_mut d=doc.make_object();
    d.put("type",type);
    return d;
}
static json_mut r2c_item_event(json_doc& doc,const char* type,int oi,const string& item_id){
    json_mut d=r2c_event(doc,type);
    d.put("item_id",item_id);
    d.put("output_index",oi);
    return d;
}
static void r2c_emit(string& out,const json_mut& d){
    out+="event: "+string(d["type"].valuestring())+"\ndata: "+d.stringify_string()+"\n\n";
}
static void r2c_emit_item(string& out,const char* type,int oi,const json_mut& item){
    json_doc& doc=*item.f;
    json_mut d=r2c_event(doc,type);
    d.put("output_index",oi);
    d.put("item",item);
    r2c_emit(out,d);
}
static json_mut r2c_response(r2c_state* st,const char* status,bool with_output){
    json_doc& doc=st->saved;
    json_mut r=doc.make_object();
    r.put("id",st->id);
    r.put("object","response");
    r.put("created_at",st->created);
    r.put("status",status);
    r.put("model",st->model);
    r.put_nocpy("output",doc.make_array());
    if(with_output){
        stable_sort(st->out.begin(),st->out.end(),[](const pair<int,json_mut>& a,const pair<int,json_mut>& b){return a.first<b.first;});
        for(auto& i:st->out)r["output"].push_back(i.second);
    }
    r.put_nocpy("usage",st->usage?st->usage.clone():r2c_usage(doc,json_mut{nullptr,&doc}));
    return r;
}
static void r2c_emit_response(string& out,r2c_state* st,const char* type,json_mut response){
    json_doc& doc=*response.f;
    json_mut d=r2c_event(doc,type);
    d.put_nocpy("response",response);
    r2c_emit(out,d);
}
static void r2c_start(string& out,r2c_state* st){
    if(st->started)return;
    st->started=true;
    r2c_emit_response(out,st,"response.created",r2c_response(st,"in_progress",false));
    r2c_emit_response(out,st,"response.in_progress",r2c_response(st,"in_progress",false));
}
static void r2c_failed(string& out,r2c_state* st,json_mut error){
    json_mut code=error["code"];
    if(code&&!code.IsString()&&!code.IsNull())error.put("code",code.stringify_string());//codex只认字符串的code
    st->completed=true;
    json_mut response=r2c_response(st,"failed",true);
    response.put("error",error);
    r2c_emit_response(out,st,"response.failed",std::move(response));
}
static void r2c_failed_text(string& out,r2c_state* st,const string& message,const char* type){
    json_doc doc;
    json_mut e=doc.make_object();
    e.put("message",message);
    e.put("type",type);
    r2c_failed(out,st,std::move(e));
}
static void r2c_reasoning_delta(string& out,r2c_state* st,const string& delta){
    json_doc doc;
    r2c_part& p=st->reasoning;
    if(p.done)return;//思考条目已经收尾（正文或工具调用已开始），之后的思考只记到工具调用上
    if(!p.added){
        p.added=true;
        p.oi=st->next_oi++;
        p.id=r2c_reasoning_id(st->id,p.oi);
        json_mut item=doc.parse("{\"type\":\"reasoning\",\"status\":\"in_progress\",\"summary\":[]}");
        item.put("id",p.id);
        r2c_emit_item(out,"response.output_item.added",p.oi,item);
        json_mut d=r2c_item_event(doc,"response.reasoning_summary_part.added",p.oi,p.id);
        d.put("summary_index",0);
        d.put_nocpy("part",doc.parse("{\"type\":\"summary_text\",\"text\":\"\"}"));
        r2c_emit(out,d);
    }
    p.text+=delta;
    json_mut d=r2c_item_event(doc,"response.reasoning_summary_text.delta",p.oi,p.id);
    d.put("summary_index",0);
    d.put("delta",delta);
    r2c_emit(out,d);
}
static void r2c_finalize_reasoning(string& out,r2c_state* st){
    json_doc& doc=st->saved;
    r2c_part& p=st->reasoning;
    if(!p.added||p.done)return;
    p.done=true;
    json_mut part=doc.parse("{\"type\":\"summary_text\"}"),item=doc.parse("{\"type\":\"reasoning\",\"summary\":[]}");
    part.put("text",p.text);
    item.put("id",p.id);
    item["summary"].push_back(part);
    json_mut d=r2c_item_event(doc,"response.reasoning_summary_text.done",p.oi,p.id);
    d.put("summary_index",0);
    d.put("text",p.text);
    r2c_emit(out,d);
    d=r2c_item_event(doc,"response.reasoning_summary_part.done",p.oi,p.id);
    d.put("summary_index",0);
    d.put_nocpy("part",part);
    r2c_emit(out,d);
    r2c_emit_item(out,"response.output_item.done",p.oi,item);
    st->out.emplace_back(p.oi,std::move(item));
}
static json_mut r2c_out_text(json_doc& doc,const string& text){
    json_mut part=doc.parse("{\"type\":\"output_text\",\"annotations\":[]}");
    part.put("text",text);
    return part;
}
static void r2c_text_delta(string& out,r2c_state* st,const string& delta){
    json_doc doc;
    r2c_part& p=st->text;
    if(!p.added){
        p.added=true;
        p.oi=st->next_oi++;
        p.id=r2c_message_id(st->id);
        json_mut item=doc.parse("{\"type\":\"message\",\"status\":\"in_progress\",\"role\":\"assistant\",\"content\":[]}");
        item.put("id",p.id);
        r2c_emit_item(out,"response.output_item.added",p.oi,item);
        json_mut d=r2c_item_event(doc,"response.content_part.added",p.oi,p.id);
        d.put("content_index",0);
        d.put_nocpy("part",r2c_out_text(doc,""));
        r2c_emit(out,d);
    }
    p.text+=delta;
    json_mut d=r2c_item_event(doc,"response.output_text.delta",p.oi,p.id);
    d.put("content_index",0);
    d.put("delta",delta);
    r2c_emit(out,d);
}
static void r2c_finalize_text(string& out,r2c_state* st){
    json_doc& doc=st->saved;
    r2c_part& p=st->text;
    if(!p.added||p.done)return;
    p.done=true;
    json_mut item=doc.parse("{\"type\":\"message\",\"status\":\"completed\",\"role\":\"assistant\",\"content\":[]}");
    item.put("id",p.id);
    item["content"].push_back_nocpy(r2c_out_text(doc,p.text));
    json_mut d=r2c_item_event(doc,"response.output_text.done",p.oi,p.id);
    d.put("content_index",0);
    d.put("text",p.text);
    r2c_emit(out,d);
    d=r2c_item_event(doc,"response.content_part.done",p.oi,p.id);
    d.put("content_index",0);
    d.put_nocpy("part",r2c_out_text(doc,p.text));
    r2c_emit(out,d);
    r2c_emit_item(out,"response.output_item.done",p.oi,item);
    st->out.emplace_back(p.oi,std::move(item));
}
//思考片段逐个追加到同一个reasoning条目，正文开始时才收尾
static void r2c_emit_split(string& out,r2c_state* st,const string& thinking,const string& text){
    if(!thinking.empty())r2c_reasoning_delta(out,st,thinking);
    if(text.empty())return;
    r2c_finalize_reasoning(out,st);
    r2c_text_delta(out,st,text);
}
static void r2c_flush_think(string& out,r2c_state* st){
    string thinking,text;
    r2c_think_flush(st,thinking,text);
    r2c_emit_split(out,st,thinking,text);
}
static void r2c_thinking(string& out,r2c_state* st,const string& delta){
    r2c_reasoning_delta(out,st,delta);
    if(r2c_blank(delta))return;
    for(auto& kv:st->calls)if(!kv.second.done)kv.second.reasoning+=kv.second.reasoning.empty()?r2c_ltrim(delta):delta;
}
static void r2c_args_delta(string& out,const r2c_call& s,const string& delta){
    json_doc doc;
    json_mut d=r2c_item_event(doc,"response.function_call_arguments.delta",s.oi,s.item_id);
    d.put("delta",delta);
    r2c_emit(out,d);
}
static void r2c_add_call(string& out,r2c_state* st,r2c_call& s){
    s.added=true;
    s.oi=st->next_oi++;
    s.item_id=(r2c_is_custom(st,s.name)?"ctc_":"fc_")+s.call_id;
    r2c_emit_item(out,"response.output_item.added",s.oi,r2c_call_item(st,s.call_id,"in_progress",s.name,"",s.reasoning));
}
//按index连续放行已拿到id和name的调用，身份片段晚到也不会打乱顺序
static void r2c_flush_ready_calls(string& out,r2c_state* st){
    for(;;){
        auto it=st->calls.find(st->next_call);
        if(it==st->calls.end())break;
        r2c_call& s=it->second;
        if(!s.added&&!s.done){
            if(s.call_id.empty()||s.name.empty())break;
            r2c_add_call(out,st,s);
            if(!s.args.empty()&&!r2c_is_custom(st,s.name))r2c_args_delta(out,s,s.args);
        }
        st->next_call++;
    }
}
static void r2c_call_delta(string& out,r2c_state* st,const json_mut& tc,const string& reasoning){
    ll key;
    string id=tc["id"].valuestring();
    if(tc["index"].IsNumber())key=(ll)tc["index"].valuedouble();
    else{
        //部分中转不发index：只有带着没见过的非空id才算新调用，其余归入最后一个调用（宁可并行调用坍缩成一个，也不把续帧炸成多个条目）
        key=st->calls.empty()?0:st->calls.rbegin()->first;
        if(!id.empty()&&!st->calls.empty()){
            bool found=false;
            for(auto& kv:st->calls)if(kv.second.call_id==id){
                key=kv.first;
                found=true;
                break;
            }
            if(!found)key++;
        }
    }
    r2c_call& s=st->calls.try_emplace(key,st->saved).first->second;
    json_mut fn=tc["function"];
    string name=fn["name"].valuestring(),args=fn["arguments"].valuestring();
    if(!id.empty())s.call_id=id;
    if(!name.empty())s.name=name;
    s.args+=args;
    if(tc["extra_content"].IsObject()&&tc["extra_content"].size())s.extra=tc["extra_content"].clone(st->saved);
    if(s.reasoning.empty())s.reasoning=reasoning;
    if(!args.empty()&&s.added&&!r2c_is_custom(st,s.name))r2c_args_delta(out,s,args);
    r2c_flush_ready_calls(out,st);
}
static void r2c_finalize_calls(string& out,r2c_state* st){
    json_doc& doc=st->saved;
    for(auto& kv:st->calls){
        r2c_call& s=kv.second;
        if(s.done)continue;
        s.done=true;
        if(r2c_blank(s.name)){//没有函数名的调用对应不到任何工具，丢弃
            st->dropped++;
            continue;
        }
        if(!s.added){
            if(s.call_id.empty())s.call_id="call_"+to_string(kv.first);
            r2c_add_call(out,st,s);
        }
        string args=r2c_blank(s.args)?"{}":s.args;
        json_mut item=r2c_call_item(st,s.call_id,"completed",s.name,args,s.reasoning);
        if(s.extra)item.put("extra_content",s.extra);
        if(r2c_is_custom(st,s.name)){//custom工具的输入要等参数收全才能取出来，一次性下发
            string input=r2c_custom_input(args);
            json_mut d=r2c_item_event(doc,"response.custom_tool_call_input.delta",s.oi,s.item_id);
            d.put("delta",input);
            if(!input.empty())r2c_emit(out,d);
            d=r2c_item_event(doc,"response.custom_tool_call_input.done",s.oi,s.item_id);
            d.put("input",input);
            r2c_emit(out,d);
        }else{
            json_mut d=r2c_item_event(doc,"response.function_call_arguments.done",s.oi,s.item_id);
            d.put("arguments",args);
            r2c_emit(out,d);
        }
        r2c_emit_item(out,"response.output_item.done",s.oi,item);
        st->out.emplace_back(s.oi,std::move(item));
    }
}
//压缩回合的摘要：所有message条目的output_text
static string r2c_summary(const vector<pair<int,json_mut>>& items){
    string r;
    for(auto& i:items)if(i.second["type"]=="message")for(json_arr_iter parts_iter(i.second["content"]);parts_iter.next();){
        json_mut p=parts_iter.value();
        string t=r2c_trim(p["type"]=="output_text"?p["text"].valuestring():string());
        if(!t.empty())r+=(r.empty()?"":"\n\n")+t;
    }
    return r;
}
static json_mut r2c_compaction_item(json_doc& doc,const string& summary){
    json_mut item=doc.parse("{\"type\":\"compaction\"}");
    item.put("id","cmp_"+r2c_hex(32));
    item.put("encrypted_content",R2C_COMPACT_PREFIX+r2c_b64_encode(summary));
    return item;
}
//压缩回合非正常结束的原因，正常结束返回空串
static string r2c_compaction_incomplete(const string& finish){
    string f=r2c_lower(r2c_trim(finish));
    if(f.empty()||f=="stop"||f=="end_turn"||f=="stop_sequence")return string();
    if(f=="length"||f=="max_tokens"||f=="model_context_window_exceeded")return "max_output_tokens";
    if(f=="content_filter"||f=="sensitive"||f=="refusal")return "content_filter";
    return r2c_trim(finish);
}
static void r2c_finalize(string& out,r2c_state* st){
    json_doc& doc=st->saved;
    if(st->completed)return;
    r2c_start(out,st);
    r2c_flush_think(out,st);
    r2c_finalize_reasoning(out,st);
    r2c_finalize_text(out,st);
    r2c_finalize_calls(out,st);
    if(st->compaction){
        //在completed之前交回唯一一个compaction条目；截断或没有摘要时报可重试的错误，不能让codex装上半截或空的摘要
        string reason=r2c_compaction_incomplete(st->finish),summary=r2c_summary(st->out);
        if(!reason.empty()){
            json_mut response=r2c_response(st,"incomplete",true);
            response.put_nocpy("incomplete_details",doc.make_object());
            response["incomplete_details"].put("reason",reason);
            st->completed=true;
            return r2c_emit_response(out,st,"response.incomplete",std::move(response));
        }
        if(summary.empty())return r2c_failed_text(out,st,"Upstream returned no summary text for the compaction turn","compaction_summary_empty");
        json_mut item=r2c_compaction_item(doc,summary);
        int oi=st->next_oi++;
        r2c_emit_item(out,"response.output_item.done",oi,item);
        st->out.emplace_back(oi,std::move(item));
        st->completed=true;
        return r2c_emit_response(out,st,"response.completed",r2c_response(st,"completed",true));
    }
    bool incomplete=st->finish=="length";
    bool has_call=false;
    for(auto& i:st->out)if(i.second.has("call_id"))has_call=true;
    //丢弃过工具调用且一个都没剩下时如实报错，否则codex收到"完成但没有工具调用"的回合会静默收尾；截断(length)的回合不算
    if(!incomplete&&st->dropped&&!has_call)return r2c_failed_text(out,st,"Upstream returned "+to_string(st->dropped)+" tool call(s) without a function name, leaving no usable tool call in this turn","upstream_tool_call_dropped");
    json_mut response=r2c_response(st,incomplete?"incomplete":"completed",true);
    if(incomplete)response.put_nocpy("incomplete_details",doc.parse("{\"reason\":\"max_output_tokens\"}"));
    st->completed=true;
    r2c_emit_response(out,st,"response.completed",std::move(response));
}
//{"type":"thinking"}段的思考文本：thinking是字符串或TextChunk数组（Mistral）
static string r2c_thinking_part(const json_mut& part){
    json_mut t=part["thinking"];
    string r=t.valuestring();
    for(json_arr_iter entries(t);entries.next();)r+=entries.value()["text"].valuestring();
    return r;
}
static void r2c_chunk(string& out,r2c_state* st,const json_mut& a){
    if(*a["id"].valuestring())st->id=r2c_response_id(a["id"].valuestring());
    if(*a["model"].valuestring())st->model=a["model"].valuestring();
    if(r2c_num(a["created"]))st->created=r2c_num(a["created"]);
    r2c_start(out,st);
    if(a["usage"].IsObject())st->usage=r2c_usage(st->saved,a["usage"]);
    json_mut choice=a["choices"][(size_t)0],delta=choice["delta"];
    if(!choice)return;
    string reasoning=r2c_reasoning_field(delta);
    if(!reasoning.empty())r2c_thinking(out,st,reasoning);
    //content可能是分段数组（Mistral的thinking/text段），按顺序处理
    auto content=[&](const string& text){
        string thinking,body;
        if(!text.empty())r2c_think_push(st,text,thinking,body);
        r2c_emit_split(out,st,thinking,body);
    };
    if(delta["content"].IsString())content(delta["content"].valuestring());
    for(json_arr_iter parts_iter(delta["content"]);parts_iter.next();){
        json_mut p=parts_iter.value();
        if(p["type"]=="text"||p["type"]=="output_text")content(p["text"].valuestring());
        else if(p["type"]=="thinking"&&!r2c_thinking_part(p).empty())r2c_thinking(out,st,r2c_thinking_part(p));
    }
    if(delta["tool_calls"].IsArray()){
        r2c_flush_think(out,st);
        string for_call=r2c_trim(st->reasoning.text);
        r2c_finalize_reasoning(out,st);
        for(json_arr_iter calls_iter(delta["tool_calls"]);calls_iter.next();)r2c_call_delta(out,st,calls_iter.value(),for_call);
    }
    if(choice["finish_reason"].IsString()){
        st->finish=choice["finish_reason"].valuestring();
        st->has_finish=true;
    }
}
//一行SSE（completions格式）-> 若干个responses事件（每个事件 event行+data行+空行）
static void r2c_sse_line(string& resp,r2c_state* st){
    string line;
    line.swap(resp);
    if(line.empty()){//流结束
        if(st->completed)return;
        if(st->has_finish)return r2c_finalize(resp,st);//上游没发[DONE]
        bool substantive=!r2c_blank(st->text.text)||!r2c_blank(st->reasoning.text)||!r2c_blank(st->tbuf)||!st->out.empty()||!st->calls.empty();
        if(!substantive)return r2c_failed_text(resp,st,"Upstream Chat Completions stream ended before sending finish_reason","stream_truncated");
        st->finish="length";//有内容但没等到finish_reason：按截断收尾
        return r2c_finalize(resp,st);
    }
    while(!line.empty()&&(line.back()=='\n'||line.back()=='\r'))line.pop_back();
    if(line.empty()){//上游的事件分隔空行不透传，自己的事件自带空行
        st->event.clear();
        return;
    }
    if(st->completed)return;
    if(r2c_starts(line,"event:")){
        st->event=r2c_trim(line.substr(6));
        return;
    }
    if(!r2c_starts(line,"data:"))return;
    string data=r2c_trim(line.substr(5));
    if(data=="[DONE]")return r2c_finalize(resp,st);
    json_doc doc(data.data(),data.size());
    json_mut a=doc;
    if(!a.IsObject())return;
    if(st->event=="error"||a.has("error"))return r2c_failed(resp,st,r2c_error(a)["error"].clone());
    r2c_chunk(resp,st,a);
}
//非流式 chat.completion -> response
static void r2c_whole(string& resp,r2c_state* st){
    json_doc& doc=st->saved;
    json_mut a=doc.parse(resp);
    if(!a.IsObject())return;
    if(!a["choices"].IsArray()&&a["data"]["choices"].IsArray()){//有的中转把整个响应包在data里，顶层的非null字段优先
        json_mut inner=a["data"].clone();
        for(json_obj_iter fields(a);fields.next();){
            json_mut key=fields.key();
            if(!fields.value().IsNull()&&!(key=="data")&&!(key=="choices"))inner.put(key.valuestring(),fields.value());
        }
        a=std::move(inner);
    }
    json_mut choice=a["choices"][(size_t)0],msg=choice["message"];
    if(!msg.IsObject()||(a["error"]&&!a["error"].IsNull())){//错误体（含MiniMax的base_resp等非标形式）
        resp=r2c_error(a).stringify_string();
        return;
    }
    st->id=r2c_response_id(!*a["id"].valuestring()?"r2c":a["id"].valuestring());
    if(*a["model"].valuestring())st->model=a["model"].valuestring();
    if(r2c_num(a["created"]))st->created=r2c_num(a["created"]);
    st->usage=r2c_usage(st->saved,a["usage"]);
    st->finish=choice["finish_reason"].valuestring();
    //思考：专用字段 > 分段content里的thinking段 > 正文开头的<think>块
    string reasoning=r2c_reasoning_field(msg),text=msg["content"].valuestring(),thinking,answer;
    json_mut content=doc.make_array();
    if(r2c_split_think(text,thinking,answer)){
        text=answer;
        if(reasoning.empty())reasoning=thinking;
    }
    if(!text.empty())content.push_back_nocpy(r2c_out_text(doc,text));
    string part_thinking;
    for(json_arr_iter parts_iter(msg["content"]);parts_iter.next();){
        json_mut p=parts_iter.value();
        string t=p["type"].valuestring();
        if((t=="text"||t=="output_text")&&*p["text"].valuestring())content.push_back_nocpy(r2c_out_text(doc,p["text"].valuestring()));
        else if(t=="thinking")part_thinking+=r2c_thinking_part(p);
        else if(t=="refusal"&&*p["refusal"].valuestring()){
            json_mut b=doc.parse("{\"type\":\"refusal\"}");
            b.put("refusal",p["refusal"].valuestring());
            content.push_back_nocpy(b);
        }
    }
    if(reasoning.empty())reasoning=part_thinking;
    if(*msg["refusal"].valuestring()){
        json_mut b=doc.parse("{\"type\":\"refusal\"}");
        b.put("refusal",msg["refusal"].valuestring());
        content.push_back_nocpy(b);
    }
    if(!reasoning.empty()){
        json_mut item=doc.parse("{\"type\":\"reasoning\",\"summary\":[{\"type\":\"summary_text\"}]}");
        item.put("id",r2c_reasoning_id(st->id,0));
        item["summary"][(size_t)0].put("text",reasoning);
        st->out.emplace_back(st->next_oi++,std::move(item));
    }
    if(content.size()){
        json_mut item=doc.parse("{\"type\":\"message\",\"status\":\"completed\",\"role\":\"assistant\"}");
        item.put("id",r2c_message_id(st->id));
        item.put_nocpy("content",content);
        st->out.emplace_back(st->next_oi++,std::move(item));
    }
    int index=0,kept=0;
    auto add_call=[&](const string& id,const json_mut& fn,const json_mut& extra){
        int i=index++;
        if(r2c_blank(fn["name"].valuestring())){
            st->dropped++;
            return;
        }
        json_mut item=r2c_call_item(st,id.empty()?"call_"+to_string(i):id,"completed",fn["name"].valuestring(),r2c_args(fn["arguments"]),reasoning);
        if(extra.IsObject()&&extra.size())item.put("extra_content",extra);
        st->out.emplace_back(st->next_oi++,std::move(item));
        kept++;
    };
    for(json_arr_iter calls_iter(msg["tool_calls"]);calls_iter.next();)add_call(calls_iter.value()["id"].valuestring(),calls_iter.value()["function"],calls_iter.value()["extra_content"]);
    if(!msg["tool_calls"].IsArray()&&msg["function_call"].IsObject())add_call(msg["function_call"]["id"].valuestring(),msg["function_call"],json_mut{nullptr,&doc});//旧格式
    bool incomplete=st->finish=="length";
    if(!incomplete&&st->dropped&&!kept){//同流式：丢弃过工具调用且一个都没剩下时如实报错
        json_mut e=doc.parse("{\"error\":{\"type\":\"upstream_tool_call_dropped\",\"code\":null,\"param\":null}}");
        e["error"].put("message","Upstream returned "+to_string(st->dropped)+" tool call(s) without a function name, leaving no usable tool call in this turn");
        resp=e.stringify_string();
        return;
    }
    if(st->compaction&&!incomplete&&!r2c_summary(st->out).empty())st->out.emplace_back(st->next_oi++,r2c_compaction_item(doc,r2c_summary(st->out)));
    json_mut r=r2c_response(st,incomplete?"incomplete":"completed",true);
    if(incomplete)r.put_nocpy("incomplete_details",doc.parse("{\"reason\":\"max_output_tokens\"}"));
    resp=r.stringify_string();
}

void responses2completions_response(string& resp,void* internal,bool issse){
    r2c_state local;
    r2c_state* st=internal?(r2c_state*)internal:&local;
    bool end=resp.empty();//空串表示结束：流式输出收尾，然后释放internal
    if(!st->created)st->created=time(0);
    if(issse)r2c_sse_line(resp,st);
    else if(!end)r2c_whole(resp,st);
    if(end)delete (r2c_state*)internal;
}
