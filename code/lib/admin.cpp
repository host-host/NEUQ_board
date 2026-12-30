#include "admin.h"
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
    json_doc doc(a->get+a->n,a->m);
    json_const req=doc;
    if(!req.IsArray()||req.size()>200)
        return http_send(a,H400 Hjson Hc0,"{\"error\":{\"message\":\"Bad request.\"}}",0);
    for(json_arr_iter entry(req);entry.next();){
        json_const key=entry.value();
        size_t len=yyjson_get_len(key.val);
        if(!key.IsString()||!len||len>47||strlen(key.valuestring())!=len)
            return http_send(a,H400 Hjson Hc0,"{\"error\":{\"message\":\"Invalid statistics key.\"}}",0);
    }
    json_mut ans=doc.make_object();
    for(json_arr_iter entry(req);entry.next();){
        const char* name=entry.value().valuestring();
        stablelog snapshot{};
        stablelog* stored=(stablelog*)ndb2_got(stable_db,name,0);
        if(stored){
            if(ndb2_gotmaxlen(stored)<(long long)sizeof(stablelog))
                stored=(stablelog*)ndb2_got(stable_db,name,sizeof(stablelog));
            if(!stored)return http_send(a,H500 Hjson Hc0,"{\"error\":{\"message\":\"Cannot read statistics.\"}}",0);
            LOCK(&stored->lock);
            snapshot=*stored;
            UNLOCK(stored->lock);
        }
        json_mut stats=doc.make_object();
        stats.insert_nocpy("s",snapshot.s);
        stats.insert_nocpy("input",snapshot.input);
        stats.insert_nocpy("output",snapshot.output);
        stats.insert_nocpy("cache",snapshot.cache);
        stats.insert_nocpy("makecache",snapshot.makecache);
        stats.insert_nocpy("tokens",snapshot.tokens);
        stats.insert_nocpy("allwebsearch",snapshot.allwebsearch);
        stats.insert_nocpy("o_cost",snapshot.o_cost);
        stats.insert_nocpy("cost",snapshot.cost);
        stats.insert_nocpy("sell",snapshot.sell);
        ans.put_nocpy(name,stats);
    }
    http_send_json(a,Hok Hjson Hc0,ans.val);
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
static json_mut admin_log_json(json_doc& doc,const admin_log_cursor& cursor){
    const reslog& log=cursor.logs->a[cursor.index];
    json_mut item=doc.make_object();
    item.insert("userid",cursor.userid.c_str());
    item.insert("user",cursor.username.c_str());
    item.insert("model",log.model);
    item.insert("provider",log.provider);
    item.insert_nocpy("isauto",log.isauto==1);
    item.insert_nocpy("type",log.type);
    item.insert_nocpy("used_tokens",log.used_tokens);
    item.insert_nocpy("input",log.input);
    item.insert_nocpy("output",log.output);
    item.insert_nocpy("cache",log.cache);
    item.insert_nocpy("makecache",log.makecache);
    item.insert_nocpy("makecache_1h",log.makecache_1h);
    item.insert_nocpy("cachereturn",log.cachereturn);
    item.insert_nocpy("costcache",log.costcache);
    item.insert_nocpy("costmakecache",log.costmakecache);
    item.insert_nocpy("costmakecache_1h",log.costmakecache_1h);
    item.insert_nocpy("websearch",log.websearch);
    long long first=log.start>0?log.first-log.start:-1;
    if(first>=0)item.insert_nocpy("first",first/1000000000.0);
    item.insert_nocpy("total",(log.end-log.start)/1000000000.0);
    item.insert_nocpy("isswitch",log.isswitch==1);
    item.insert_nocpy("useage",log.useage);
    if(log.keytail[0])item.insert("apikey",log.keytail);
    item.insert_nocpy("cost",log.cost);
    item.insert_nocpy("time",log.time);
    item.insert_nocpy("time_first_ns",log.start);
    item.insert_nocpy("stable",log.stable);
    static const char* const finish_reasons[]={nullptr,"stop","length","tool_calls","content_filter","other"};
    if(log.finish_reason&&log.finish_reason<sizeof(finish_reasons)/sizeof(*finish_reasons))item.insert("finish_reason",finish_reasons[log.finish_reason]);
    const char* info=log.info[0]?(const char*)ndb2_got(loginfo_db,log.info,0):0;
    if(info&&*info)item.insert("info",info);
    return item;
}
void admin_log_list(http_para* a){
    user_* p=getuser(a->get);
    if(!p)return http_send(a,H401 Hjson Hc0,"{\"error\":{\"message\":\"Please log in first.\"}}",0);
    if(!(p->admin&(2|4)))return http_send(a,H403 Hjson Hc0,"{\"error\":{\"message\":\"Permission denied.\"}}",0);
    json_doc doc(a->get+a->n,a->m);
    json_const req=doc,start=req["start"];
    json_mut end=doc.make_object(),items=doc.make_array();
    double requested_limit=req["limit"].valuedouble();
    int limit=requested_limit>=1?(requested_limit>500?500:(int)requested_limit):100;
    long long from=req["from"].valuedouble(),to=req["to"].valuedouble();
    string user_query=req["user"].valuestring();
    json_const model=req["model"],excluded=req["exclude_users"];
    string model_query=model.valuestring();
    if(from<0||to<0||(from&&to&&from>to)||user_query.size()>64||
       (model&&(!model.IsString()||model_query.size()>64))||(excluded&&!excluded.IsArray()))
        return http_send(a,H400 Hjson Hc0,"{\"error\":{\"message\":\"Bad request.\"}}",0);
    unordered_set<string> excluded_users;
    for(json_arr_iter iter(excluded);iter.next();){
        json_const entry=iter.value();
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
        end.insert(key,index);
        logs.push({value,index,std::move(userid),std::move(username)});
    }
    for(int count=0;count<limit&&!logs.empty();count++){
        admin_log_cursor current=logs.top();
        logs.pop();
        items.push_back_nocpy(admin_log_json(doc,current));
        current.index=matching_index(current.logs,current.index-1);
        if(current.index>=0){
            end.put(current.userid.c_str(),current.index);
            logs.push(std::move(current));
        }else end.erase(current.userid.c_str());
    }
    json_mut ans=doc.make_object();
    ans.insert_nocpy("end",logs.empty()?doc.make(-1):end);
    ans.insert_nocpy("item",items);
    ans.insert_nocpy("active",a->f->active);
    http_send_json(a,Hok Hjson Hc0,ans.val);
}
void admin_add_token(http_para* a){
    user_* admin=getuser(a->get);
    if(!admin)return http_send(a,H401 Hjson Hc0,"{\"error\":{\"message\":\"Please log in first.\"}}",0);
    if(!(admin->admin&2))return http_send(a,H403 Hjson Hc0,"{\"error\":{\"message\":\"Permission denied.\"}}",0);
    json_doc doc(a->get+a->n,a->m);
    json_const req=doc;
    string userid=req["userid"].valuestring(),mode=req["mode"].valuestring();
    if(userid.size()!=8)return http_send(a,H400 Hjson Hc0,"{\"error\":{\"message\":\"Invalid user ID.\"}}",0);
    if(mode!="convert"&&mode!="direct")return http_send(a,H400 Hjson Hc0,"{\"error\":{\"message\":\"Invalid adjustment mode.\"}}",0);
    long long add_value=0;
    if(mode=="convert")add_value=req["amount"].valuedouble()*1e7;
    if(mode=="direct")add_value=req["amount"].valueint();
    double invoice_amount=req.has("invoice_amount")&&req["invoice_amount"].IsNumber()?req["invoice_amount"].valuedouble():0;
    if(!isfinite(invoice_amount)||invoice_amount < -1e9||invoice_amount>1e9)return http_send(a,H400 Hjson Hc0,"{\"error\":{\"message\":\"Invalid invoice amount.\"}}",0);
    long long add_invoice=llround(invoice_amount*1e7);
    user_* target=getuser_by_id(userid.c_str());
    if(!target)return http_send(a,H404 Hjson Hc0,"{\"error\":{\"message\":\"User not found.\"}}",0);
    ADD(&target->token_limit,add_value);
    if(add_invoice)ADD(&target->invoice_limit,add_invoice);
    json_mut ans=doc.make_object();
    ans.insert("userid",userid.c_str());
    ans.insert("user",target->name);
    ans.insert("added",add_value);
    ans.insert("invoice_added",add_invoice);
    ans.insert("token_limit",target->token_limit);
    ans.insert("token_used",target->token_used);
    ans.insert("invoice_limit",target->invoice_limit);
    http_send_json(a,Hok Hjson Hc0,ans.val);
}
