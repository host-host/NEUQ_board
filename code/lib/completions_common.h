#ifndef COMPLETIONS_COMMON_H
#define COMPLETIONS_COMMON_H
#include "json.h"
#include <algorithm>
#include <cctype>
#include <cstring>

namespace completions{
using std::string;
struct think_state{
    int tmode=0;//内联<think>拆分：0检测中 1思考中 2正文
    string tbuf;
    bool tstrip=false;
};
inline string ltrim(const string& s){
    size_t b=s.find_first_not_of(" \t\r\n\f\v");
    return b==string::npos?string():s.substr(b);
}

inline string lower(string s){
    for(char& c:s)c=tolower((unsigned char)c);
    return s;
}
inline bool starts(const string& s,const char* p){
    return s.compare(0,strlen(p),p)==0;
}

inline string detail_part(const json_mut& v){
    for(const char* k:{"text","content","summary"})if(*v[k].valuestring())return v[k].valuestring();
    string r;
    for(json_arr_iter parts_iter(v["parts"]);parts_iter.next();){
        json_mut p=parts_iter.value();
        string t=detail_part(p);
        if(!t.empty())r+=(r.empty()?"":"\n\n")+t;
    }
    return r;
}
//穷举上游/客户端可能的思考字段：reasoning_content > reasoning(字符串/对象) > reasoning_details
inline string reasoning_field(const json_mut& v){
    for(const char* k:{"reasoning_content","reasoning"})if(*v[k].valuestring())return v[k].valuestring();
    json_mut r=v["reasoning"];
    for(const char* k:{"content","text","summary"})if(*r[k].valuestring())return r[k].valuestring();
    json_mut d=v["reasoning_details"];
    if(d.IsString())return d.valuestring();
    if(d.IsObject())return detail_part(d);
    string s;
    for(json_arr_iter parts_iter(d);parts_iter.next();){
        json_mut p=parts_iter.value();
        string t=detail_part(p);
        if(!t.empty())s+=(s.empty()?"":"\n\n")+t;
    }
    return s;
}

inline bool o_series(const string& model){//o1/o3/o4-mini等
    return model.size()>1&&model[0]=='o'&&isdigit((unsigned char)model[1]);
}
//认识的、支持reasoning_effort的模型：o系列、gpt-5及以后、grok-4.5及以后、grok-build
inline bool supports_effort(const string& model){
    string m=lower(model);
    if(o_series(m))return true;
    if(starts(m,"gpt-")&&m.size()>4&&isdigit((unsigned char)m[4])&&m[4]>='5')return true;
    if(starts(m,"grok-4.")&&m.size()>7&&isdigit((unsigned char)m[7])&&atoi(m.c_str()+7)>=5)return true;
    return starts(m,"grok-build-");
}

// ----- 内联<think>拆分（MiniMax、deepseek系等把思考写在正文开头） -----
inline constexpr const char* THINK_OPEN[2]={"<think>","<thinking>"};
inline constexpr const char* THINK_CLOSE[2]={"</think>","</thinking>"};
inline constexpr const char* THINK_SEP="\r\n";//标签与内容之间的分隔符只认换行，空格可能是正文缩进
inline bool strip_open(const string& text,string& rest){
    string t=ltrim(text);
    for(const char* o:THINK_OPEN)if(starts(t,o)){
        rest=t.substr(strlen(o));
        return true;
    }
    return false;
}
inline size_t find_close(const string& text,size_t& len){//最早出现的闭合标签，容忍开闭不配对
    size_t best=string::npos;
    for(const char* c:THINK_CLOSE){
        size_t p=text.find(c);
        if(p<best){
            best=p;
            len=strlen(c);
        }
    }
    return best;
}
inline string rtrim_sep(const string& s){
    size_t e=s.find_last_not_of(THINK_SEP);
    return e==string::npos?string():s.substr(0,e+1);
}
inline string ltrim_sep(const string& s){
    size_t b=s.find_first_not_of(THINK_SEP);
    return b==string::npos?string():s.substr(b);
}
//非流式：正文开头的think块拆成(思考,正文)；开头不是think块或没闭合时返回false
inline bool split_think(const string& text,string& thinking,string& answer){
    string body;
    size_t len=0;
    if(!strip_open(text,body))return false;
    size_t p=find_close(body,len);
    if(p==string::npos)return false;
    thinking=ltrim_sep(rtrim_sep(body.substr(0,p)));
    answer=ltrim_sep(body.substr(p+len));
    return true;
}
inline void think_text(think_state* st,const string& delta,string& text){
    if(!st->tstrip){
        text+=delta;
        return;
    }
    size_t b=delta.find_first_not_of(THINK_SEP);
    if(b==string::npos)return;//整个增量都是分隔符，正文还没开始
    st->tstrip=false;
    text+=delta.substr(b);
}
//思考态推进：闭合标签完整出现就拆块转正文；否则除了可能是闭合标签前缀的短尾，思考内容全部即时下发
inline void think_drain(think_state* st,string& thinking,string& text){
    string& buf=st->tbuf;
    if(st->tstrip){
        buf.erase(0,std::min(buf.find_first_not_of(THINK_SEP),buf.size()));
        if(buf.empty())return;
        st->tstrip=false;
    }
    size_t len=0,p=find_close(buf,len);
    if(p!=string::npos){
        string b;
        b.swap(buf);
        st->tmode=2;
        st->tstrip=true;
        thinking+=rtrim_sep(b.substr(0,p));
        think_text(st,b.substr(p+len),text);
        return;
    }
    size_t partial=0;
    for(const char* c:THINK_CLOSE)for(size_t n=strlen(c)-1;n>partial;n--)if(buf.size()>=n&&buf.compare(buf.size()-n,n,c,n)==0){
        partial=n;
        break;
    }
    size_t keep=rtrim_sep(buf.substr(0,buf.size()-partial)).size();
    thinking+=buf.substr(0,keep);
    buf.erase(0,keep);
}
//喂入一个content增量，得到思考增量和正文增量
inline void think_push(think_state* st,const string& delta,string& thinking,string& text){
    if(st->tmode==2)return think_text(st,delta,text);
    st->tbuf+=delta;
    if(st->tmode==1)return think_drain(st,thinking,text);
    string t=ltrim(st->tbuf),rest;
    if(t.empty())return;
    if(strip_open(st->tbuf,rest)){
        st->tmode=1;
        st->tstrip=true;
        st->tbuf=rest;
        return think_drain(st,thinking,text);
    }
    for(const char* o:THINK_OPEN)if(t.size()<strlen(o)&&!strncmp(o,t.c_str(),t.size()))return;//可能是开标签的前缀，继续等
    st->tmode=2;
    text+=st->tbuf;
    st->tbuf.clear();
}
//边界（工具调用/结束）冲刷残留：没闭合的think块按思考下发，检测中的缓冲按正文下发
inline void think_flush(think_state* st,string& thinking,string& text){
    (st->tmode==1?thinking:text)+=st->tbuf;
    st->tbuf.clear();
    st->tmode=2;
    st->tstrip=false;
}

inline string thinking_part(const json_mut& part){
    json_mut t=part["thinking"];
    string r=t.valuestring();
    for(json_arr_iter entries(t);entries.next();)r+=entries.value()["text"].valuestring();
    return r;
}
}
#endif
