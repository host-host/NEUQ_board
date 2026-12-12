#include "admin.h"
#include "cppJSON.h"
#include "json.h"
#include "gptapi5.h"
#include "mylib.h"
#include "user.h"
#include <cctype>
#include <cmath>
#include <cstring>
#include <limits>
#include <queue>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>
using namespace std;

void admin_stable_stats(http_para* a){
    user_* p=getuser(a->get);
    if(!p)return http_send(a,H401 Hjson Hc0,"{\"error\":{\"message\":\"Please log in first.\"}}",0);
    if(!(p->admin&2))return http_send(a,H403 Hjson Hc0,"{\"error\":{\"message\":\"Permission denied.\"}}",0);
    cppJSON req(a->get+a->n),ans("{}");
    if(!req.IsArray()||req.size()>200)
        return http_send(a,H400 Hjson Hc0,"{\"error\":{\"message\":\"Bad request.\"}}",0);
    for(cppJSON key:req){
        string name=key.valuestring();
        if(!key.IsString()||name.empty()||name.size()>47||name.find('\0')!=string::npos)
            return http_send(a,H400 Hjson Hc0,"{\"error\":{\"message\":\"Invalid statistics key.\"}}",0);
    }
    for(cppJSON key:req){
        string name=key.valuestring();
        stablelog snapshot{};
        stablelog* stored=(stablelog*)ndb2_got(stable_db,name.c_str(),0);
        if(stored){
            if(ndb2_gotmaxlen(stored)<(long long)sizeof(stablelog))
                stored=(stablelog*)ndb2_got(stable_db,name.c_str(),sizeof(stablelog));
            if(!stored)return http_send(a,H500 Hjson Hc0,"{\"error\":{\"message\":\"Cannot read statistics.\"}}",0);
            LOCK(&stored->lock);
            snapshot=*stored;
            UNLOCK(stored->lock);
        }
        cppJSON stats("{}");
        stats.insert("s",(double)snapshot.s);
        stats.insert("input",(double)snapshot.input);
        stats.insert("output",(double)snapshot.output);
        stats.insert("cache",(double)snapshot.cache);
        stats.insert("makecache",(double)snapshot.makecache);
        stats.insert("tokens",(double)snapshot.tokens);
        stats.insert("allwebsearch",(double)snapshot.allwebsearch);
        stats.insert("o_cost",snapshot.o_cost);
        stats.insert("cost",snapshot.cost);
        stats.insert("sell",(double)snapshot.sell);
        ans.insert(name.c_str(),std::move(stats));
    }
    http_send(a,Hok Hjson Hc0,ans.stringify_Unformatted().c_str(),0);
}

struct admin_log_cursor{
    reslogs* logs;
    int index;
    string userid,username;
};
struct admin_log_cursor_less{
    bool operator()(const admin_log_cursor& a,const admin_log_cursor& b)const{
        const reslog& x=a.logs->a[a.index];
        const reslog& y=b.logs->a[b.index];
        if(x.time!=y.time)return x.time<y.time;
        if(x.start!=y.start)return x.start<y.start;
        if(a.userid!=b.userid)return a.userid<b.userid;
        return a.index<b.index;
    }
};
static bool admin_contains_ignore_case(string_view value,const string& query){
    if(query.empty())return true;
    if(query.size()>value.size())return false;
    for(size_t i=0;i+query.size()<=value.size();i++){
        size_t j=0;
        while(j<query.size()&&std::tolower((unsigned char)value[i+j])==std::tolower((unsigned char)query[j]))j++;
        if(j==query.size())return true;
    }
    return false;
}
static bool admin_user_matches(const string& userid,const string& username,const string& query){
    return admin_contains_ignore_case(userid,query)||admin_contains_ignore_case(username,query);
}
static cppJSON admin_log_json(const admin_log_cursor& cursor){
    const reslog& log=cursor.logs->a[cursor.index];
    cppJSON item("{}");
    item.insert("userid",cursor.userid);
    item.insert("user",cursor.username);
    item.insert("model",log.model);
    item.insert("provider",log.provider);
    item.insert("isauto",log.isauto==1);
    item.insert("type",(double)log.type);
    item.insert("used_tokens",(double)log.used_tokens);
    item.insert("input",(double)log.input);
    item.insert("output",(double)log.output);
    item.insert("cache",(double)log.cache);
    item.insert("makecache",(double)log.makecache);
    item.insert("makecache_1h",(double)log.makecache_1h);
    item.insert("cachereturn",(double)log.cachereturn);
    item.insert("costcache",(double)log.costcache);
    item.insert("costmakecache",(double)log.costmakecache);
    item.insert("costmakecache_1h",(double)log.costmakecache_1h);
    item.insert("websearch",(double)log.websearch);
    long long first=log.start>0?log.first-log.start:-1;
    if(first>=0)item.insert("first",first/1000000000.0);
    else item.insert("first",(const char*)0);
    item.insert("total",(log.end-log.start)/1000000000.0);
    item.insert("multiply",log.multiply);
    item.insert("isswitch",log.isswitch==1);
    item.insert("useage",(double)log.useage);
    item.insert("cost",log.cost);
    item.insert("time",(double)log.time);
    item.insert("time_first_ns",(double)log.start);
    item.insert("stable",(double)log.stable);
    static const char* const finish_reasons[]={nullptr,"stop","length","tool_calls","content_filter","other"};
    if(log.finish_reason&&log.finish_reason<sizeof(finish_reasons)/sizeof(*finish_reasons))item.insert("finish_reason",finish_reasons[log.finish_reason]);
    const char* info=log.info[0]?(const char*)ndb2_got(loginfo_db,log.info,0):0;
    item.insert("info",info?info:"");
    return item;
}
void admin_log_list(http_para* a){
    user_* p=getuser(a->get);
    if(!p)return http_send(a,H401 Hjson Hc0,"{\"error\":{\"message\":\"Please log in first.\"}}",0);
    if(!(p->admin&2))return http_send(a,H403 Hjson Hc0,"{\"error\":{\"message\":\"Permission denied.\"}}",0);
    cppJSON req(a->get+a->n),ans(R"({"end":{},"item":[]})");
    cppJSON start=req["start"],end=ans["end"],items=ans["item"];
    double requested_limit=req["limit"].valuedouble();
    int limit=requested_limit>=1?(requested_limit>500?500:(int)requested_limit):100;
    long long from=req["from"].valuedouble(),to=req["to"].valuedouble();
    string user_query=req["user"].valuestring();
    cppJSON model=req["model"],excluded=req["exclude_users"];
    string model_query=model.valuestring();
    if(from<0||to<0||(from&&to&&from>to)||user_query.size()>64||
       (model&&(!model.IsString()||model_query.size()>64))||(excluded&&!excluded.IsArray()))
        return http_send(a,H400 Hjson Hc0,"{\"error\":{\"message\":\"Bad request.\"}}",0);
    unordered_set<string> excluded_users;
    for(cppJSON entry:excluded){
        string name=entry.valuestring();
        if(!entry.IsString()||name.empty()||name.size()>=sizeof(user_::name))
            return http_send(a,H400 Hjson Hc0,"{\"error\":{\"message\":\"Invalid excluded username.\"}}",0);
        excluded_users.insert(std::move(name));
    }
    auto matching_index=[&](const reslogs* entries,int index){
        for(;index>=0;index--){
            const reslog& log=entries->a[index];
            if(from&&log.time<from)break;
            if(to&&log.time>to)continue;
            if(model_query.empty()||admin_contains_ignore_case(log.model,model_query))return index;
        }
        return -1;
    };
    priority_queue<admin_log_cursor,vector<admin_log_cursor>,admin_log_cursor_less> logs;
    char key[48]={0};
    for(reslogs* value=(reslogs*)ndb2_next(log_db,key);value;value=(reslogs*)ndb2_next(log_db,key)){
        if(start.IsObject()&&!start.has(key))continue;
        long long size=ndb2_gotmaxlen(value);
        if(size<(long long)sizeof(reslogs))continue;
        long long capacity=(size-sizeof(reslogs))/sizeof(reslog);
        int n=value->n;
        if(n<=0||capacity<=0)continue;
        if(n>capacity)n=capacity;
        user_* owner=getuser_by_id(key);
        string username=owner?string(owner->name,strnlen(owner->name,sizeof(owner->name))):string();
        string userid=key;
        if(excluded_users.count(username)||!admin_user_matches(userid,username,user_query))continue;
        int index=start.IsObject()?(int)start[key].valuedouble():n-1;
        if(index>=n)index=n-1;
        index=matching_index(value,index);
        if(index<0)continue;
        end.insert(key,(double)index);
        logs.push({value,index,std::move(userid),std::move(username)});
    }
    for(int count=0;count<limit&&!logs.empty();count++){
        admin_log_cursor current=logs.top();
        logs.pop();
        items.push_back(admin_log_json(current));
        current.index=matching_index(current.logs,current.index-1);
        if(current.index>=0){
            end.insert(current.userid.c_str(),(double)current.index);
            logs.push(std::move(current));
        }else end.erase(current.userid.c_str());
    }
    if(logs.empty())ans["end"]=-1.0;
    ans.insert("active",(double)a->f->active);
    http_send(a,Hok Hjson Hc0,ans.stringify_Unformatted().c_str(),0);
}
void admin_add_token(http_para* a){
    user_* admin=getuser(a->get);
    if(!admin)return http_send(a,H401 Hjson Hc0,"{\"error\":{\"message\":\"Please log in first.\"}}",0);
    if(!(admin->admin&2))return http_send(a,H403 Hjson Hc0,"{\"error\":{\"message\":\"Permission denied.\"}}",0);
    json_doc doc(a->get+a->n,a->m);
    json_const req=doc;
    string userid=req["userid"].valuestring(),mode=req["mode"].valuestring();
    double amount=req["amount"].valuedouble();
    if(userid.size()!=8)return http_send(a,H400 Hjson Hc0,"{\"error\":{\"message\":\"Invalid user ID.\"}}",0);
    if(mode!="convert"&&mode!="direct")return http_send(a,H400 Hjson Hc0,"{\"error\":{\"message\":\"Invalid adjustment mode.\"}}",0);
    long long add_value=0;
    if(mode=="convert")add_value=amount/0.3*1000000.0;
    if(mode=="direct")add_value=amount;
    user_* target=getuser_by_id(userid.c_str());
    if(!target)return http_send(a,H404 Hjson Hc0,"{\"error\":{\"message\":\"User not found.\"}}",0);
    ADD(&target->token_limit,add_value);
    json_mut ans=doc.make_object();
    ans.insert("userid",userid.c_str());
    ans.insert("user",target->name);
    ans.insert("added",add_value);
    ans.insert("token_limit",target->token_limit);
    ans.insert("token_used",target->token_used);
    http_send_json(a,Hok Hjson Hc0,ans.val);
}
