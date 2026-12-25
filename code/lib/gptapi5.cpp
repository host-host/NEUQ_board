#include "gptapi5.h"
#include "json.h"
#include "gptapi4.h"
#include "gptapi6.h"
#include "autotest.h"
#include "mylib.h"
#include "ndb2.h"
#include "user.h"
#include "http.h"
#include <sys/stat.h>
#include <unistd.h>
#include <time.h>
#include <algorithm>
#include <cerrno>
#include <cctype>
#include <climits>
#include <cstddef>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <curl/curl.h>
#include <vector>
using namespace std;
static_assert(sizeof(reslog)==376,"reslog size error");
#define CONFIG "/web/res/pri/gpt4.json"
#define PROVIDER_CONFIG "/web/res/pri/gpt2.json"
#define GPT5_TOKEN_C 1
#define ll long long
ndb2 content_db;//con_id -> content
ndb2 index_db;//sha256(response_id) -> con_id，sha256(video_userid_任务号) -> model\nprovider
ndb2 history_db;//user_id -> history
ndb2 provider_db;//sha256(apikey+model) -> preferred provider
ndb2 cache_db;//sha256(userid,format,model,tools,system,messages前缀) -> cache_entry
struct history{
    int n;
    char user_id[10];
    char con_id[][32];
};
void gptapi5_init() {
    content_db=ndb2_init("/web/res/pri/gpt5content.ndb2");
    index_db=ndb2_init("/web/res/pri/gpt5sha256.ndb2");
    history_db=ndb2_init("/web/res/pri/gpt5userhistory.ndb2");
    provider_db=ndb2_init("/web/res/pri/gpt5provider.ndb2");
    cache_db=ndb2_init("/web/res/pri/gpt5cache.ndb2");
    curl_global_init(CURL_GLOBAL_DEFAULT);
}
#define ERROR(H,message) http_send(a,H Hjson Hc0,"{\"error\":{\"message\":\"" message "\"}}",0)
struct pro_ret1{
    string provider;
    json_mut price,cost;//卖价和成本价
};
struct pro_ret{
    vector<pro_ret1>providers;
    bool isauto,modelava;
    const char*saved;
};
struct core_struct{
    http_para* a;
    const char *format,*array_name;
    user_* p;
    bool keeptitle=false;
    long long startns_p=gpt6_now_ns(),startns=0;
    json_doc req,config,providers;
    string model;
    pro_ret proret{};
    pro_ret1 provider{"",{nullptr,&config},{nullptr,&config}};
    size_t provider_index=0;
    char cachekey[44]{};
    char keytail[5]{};//apikey最后4字节+'\0'
    int want=0,headsend=0,headsend_interval=0;
    gpt6_ret b{{providers,req}};
    reslog rl{};
    double cost=0,ori=0;
    core_struct(http_para* http,const char* format,const char* array_name,user_* user):
        a(http),format(format),array_name(array_name),p(user),
        req(http->get+http->n,http->m,READFLAG|YYJSON_READ_INSITU),config(CONFIG),providers(PROVIDER_CONFIG){}
};
static void mergeprice(json_mut price,json_const overrides){
    for(json_obj_iter i(overrides);i.next();){
        const char* key=i.key().valuestring();
        json_mut current=price[key];
        if(current.IsObject()&&i.value().IsObject())mergeprice(current,i.value());
        else price.put(key,i.value());
    }
}
void initproret(pro_ret1*tmp,json_const a,json_const price){
    tmp->price=price;
    if(!tmp->price.IsObject())tmp->price=price.f->make_object();
    tmp->cost=price;
    if(!tmp->cost.IsObject())tmp->cost=price.f->make_object();
    mergeprice(tmp->price,a["price"]);
    mergeprice(tmp->cost,a["cost"]);
}
bool checkpro(pro_ret&a,user_*p,json_const config,json_const providers,string& model,string saved){
    if(saved=="auto"){
        json_const jmodel=config["model"][model],aut=jmodel["auto"];
        if(!aut)return 0;
        pro_ret1 tmpre{"",{nullptr,config.f},{nullptr,config.f}};
        initproret(&tmpre,jmodel["auto"],jmodel["price"]);
        for(json_arr_iter channel(aut["provider"]);channel.next();){
            const char* i=channel.value().valuestring();
            json_const tmp=providers[i];
            if(tmp&&(p->admin||tmp["public"]==true)&&!autotest_blocked(model.c_str(),i)){
                tmpre.provider=i;
                pro_ret1 tmp2{"",{nullptr,config.f},{nullptr,config.f}};
                initproret(&tmp2,tmp,jmodel["price"]);
                tmpre.cost=std::move(tmp2.cost);
                a.providers.push_back(tmpre);
            }
        }
        if(a.providers.size()){
            a.isauto=1;
            return 1;
        }
        return 0;
    }
    json_const tmp=providers[saved];
    if(tmp&&(p->admin||tmp["public"]==true)){
        pro_ret1 tmp2{"",{nullptr,config.f},{nullptr,config.f}};
        initproret(&tmp2,tmp,config["model"][model]["price"]);
        tmp2.provider=saved;
        a.providers.push_back(std::move(tmp2));
        a.isauto=0;
        return 1;
    }
    return 0;
}
pro_ret gotprovider(user_*p,json_const config,json_const providers,string& model,const char*saved=0){
    pro_ret ans{},ans2{};
    ans.saved=saved;
    json_const pros=config["model"][model]["provider"];
    if(pros.has(saved)&&checkpro(ans,p,config,providers,model,saved))return ans;
    for(json_arr_iter pro(pros);pro.next();)if(checkpro(saved?ans2:ans,p,config,providers,model,pro.value().valuestring())){
            ans.modelava=true;
            return ans;
        }
    return ans;
}
static string provider_pref_hash(const string& apikey,const string& model){
    char tmp[44];
    string s=apikey+model;
    mylib_sha256(s.data(),s.length(),tmp);
    return tmp;
}
void gpt5_apikey(http_para* a) {
    user_* p=getuser(a->get);
    if(!p)return my_http_error(a,"Please log in first.");
    if(!p->token_limit&&p->admin)p->token_limit=10000000ULL;
    json_doc request(a->get+a->n,a->m);
    json_doc config(CONFIG),provider_doc(PROVIDER_CONFIG);
    json_const providers=provider_doc;
    if(!config)return my_http_error(a,"can not read gpt4.json.");
    if(!providers.IsObject())return my_http_error(a,"can not read gpt2.json.");
    json_mut ans=request.make_object();
    if(request["change_provider"].IsObject()){
        json_const change=request["change_provider"];
        const char* apikey=change["apikey"].valuestring();
        string model=change["model"].valuestring();
        string provider=change["provider"].valuestring();
        apikey_info* tp=(apikey_info*)ndb2_got(apikey_db,apikey,0);
        if(!tp||ndb2_gotmaxlen(tp)<8||memcmp(tp->userid,p->userid,8))return my_http_error(a,"Invalid apikey.");
        pro_ret tmp{};
        if(provider!="ban")if(!config["model"][model]["provider"].has(provider.c_str())||!checkpro(tmp,p,config,providers,model,provider))return my_http_error(a,"Invalid provider.");
        char* saved=(char*)ndb2_got(provider_db,provider_pref_hash(apikey,model).c_str(),provider.size()+1);
        if(!saved)return my_http_error(a,"Cannot save provider.");
        memcpy(saved,provider.c_str(),provider.size()+1);
    }
    if(request["create"]==true){
        char key[31];
        const char* name=request["name"].valuestring();
        if(strlen(name)>=256)return my_http_error(a,"name too long.");
        create_apikey(p,name,key);
        ans.insert("create",key);
    }
    if(((json_const)request).has("delete_key")){
        const char* dk=request["delete_key"].valuestring();
        char* p1=(char*)ndb2_got(apikey_db,dk,0);
        if(!p1||ndb2_gotmaxlen(p1)<8||memcmp(p1,p->userid,8))return my_http_error(a,"Invalid API key.");
        ndb2_del(apikey_db,dk);
        for(json_obj_iter item(config["model"]);item.next();){
            string h=provider_pref_hash(dk,item.key().valuestring());
            ndb2_del(provider_db,h.c_str());
        }
        ans.insert("delete_key",dk);
    }
    if(((json_const)request).has("key")&&request["name"].IsString()){
        const char* rk=request["key"].valuestring();
        const char* name=request["name"].valuestring();
        if(strlen(name)>=256)return my_http_error(a,"name too long.");
        apikey_info* tp=(apikey_info*)ndb2_got(apikey_db,rk,0);
        if(!tp||ndb2_gotmaxlen(tp)<8||memcmp(tp->userid,p->userid,8))return my_http_error(a,"Invalid API key.");
        if(ndb2_gotmaxlen(tp)<(ll)sizeof(apikey_info))tp=(apikey_info*)ndb2_got(apikey_db,rk,sizeof(apikey_info));
        if(!tp)return my_http_error(a,"db error.");
        memset(tp->name,0,sizeof(tp->name));
        memcpy(tp->name,name,strlen(name));
    }
    if(((json_const)request).has("limit")){
        const char* rk=request["limit_key"].valuestring();
        long long limit=request["limit"].valueint();
        if(limit<0||limit>1000000000000000LL)return my_http_error(a,"limit error.");
        apikey_info* tp=(apikey_info*)ndb2_got(apikey_db,rk,0);
        if(!tp||ndb2_gotmaxlen(tp)<8||memcmp(tp->userid,p->userid,8))return my_http_error(a,"Invalid API key.");
        if(ndb2_gotmaxlen(tp)<(ll)sizeof(apikey_info))tp=(apikey_info*)ndb2_got(apikey_db,rk,sizeof(apikey_info));
        if(!tp)return my_http_error(a,"db error.");
        tp->limit=limit;
    }
    ans.insert("token_limit",p->token_limit);
    ans.insert("token_used",p->token_used);
    ans.insert("admin",p->admin!=0);
    ans.insert_nocpy("key",request.make_object());
    long long today=(time(0)+8*3600)/86400;
    char kb[48]={0};
    while(apikey_info* v=(apikey_info*)ndb2_next(apikey_db,kb)){
        if(memcmp(v->userid,p->userid,8))continue;
        if(ndb2_gotmaxlen(v)<(ll)sizeof(apikey_info))v=(apikey_info*)ndb2_got(apikey_db,kb,sizeof(apikey_info));
        if(!v)continue;//db error
        bool is_today=(v->time+8*3600)/86400==today;
        json_mut ua=request.make_object(),an=request.make_object();
        ua.insert("name",v->name);
        ua.insert_nocpy("token_all",v->token_all);
        ua.insert_nocpy("useage_all",v->useage_all);
        ua.insert_nocpy("limit",v->limit);
        ua.insert_nocpy("calls_all",v->calls_all);
        ua.insert_nocpy("token_today",is_today?v->token_today:0);
        ua.insert_nocpy("useage_today",is_today?v->useage_today:0);
        ua.insert_nocpy("calls_today",is_today?v->calls_today:0);
        for(json_obj_iter item(config["model"]);item.next();) {
            string model=item.key().valuestring();
            const char* saved=(const char*)ndb2_got(provider_db,provider_pref_hash(kb,model).c_str(),0);
            if(saved&&!strcmp(saved,"ban")){
                an.put(model.c_str(),"ban");
                continue;
            }
            pro_ret sel=gotprovider(p,config,providers,model,saved);
            if(sel.providers.size()>0)an.put(model.c_str(),sel.isauto?"auto":sel.providers[0].provider.c_str());
            else if(sel.modelava&&sel.saved)an.put(model.c_str(),(string(sel.saved)+"(已失效)").c_str());
        }
        ua.insert_nocpy("provider",an);
        ans["key"].insert(kb,ua);
    }
    http_send_json(a,Hok Hjson Hc0,ans.val);
}
void gpt5_log(core_struct& c) {
    memcpy(c.rl.model,c.b.req.model,min(strlen(c.b.req.model),sizeof(c.rl.model)-1));
    memcpy(c.rl.provider,c.provider.provider.data(),min(c.provider.provider.size(),sizeof(c.rl.provider)-1));
    // c.rl.used_tokens;在gpt5_cost中填充
    // c.rl.cachereturn;在gpt5_cost之后由缓存补偿填充
    // c.rl.multiply;在gpt5_cost中填充
    c.rl.time=time(0);
    c.rl.input=c.b.input;
    c.rl.output=c.b.output;
    c.rl.cache=c.b.cache;
    c.rl.makecache=c.b.makecache;
    c.rl.websearch=c.b.websearch;
    c.rl.makecache_1h=c.b.makecache_1h;
    c.rl.cost=c.cost;
    c.rl.start=c.b.start_ns;
    c.rl.first=c.b.first_ns;
    c.rl.last=c.b.last_ns;
    c.rl.end=c.b.end_ns;
    // c.rl.type;在gpt5_cost中填充
    c.rl.stable=c.b.stable;
    // c.rl.info;//gpt4_addlog中填充
    c.rl.costcache=c.b.costcache;
    c.rl.costmakecache=c.b.costmakecache;
    c.rl.costmakecache_1h=c.b.costmakecache_1h;
    memcpy(c.rl.keytail,c.keytail,5);
    c.rl.isauto=c.b.req.isauto;
    c.rl.finish_reason=c.b.finish_reason;
    c.rl.isswitch=!c.b.send;
    // c.rl.cachereturn_refund;在gpt5_cost之后由缓存补偿填充
    // c.rl.useage=useage;在gpt5_cost中填充
    // c.rl.inputm,outputm,cachem,makecachem,websearchm,makecache_1hm;在gpt5_cost中填充
    gpt4_addlog(c.p->userid,&c.rl,c.b.info.c_str());
}
void gpt5_resolve(http_para* a) {
    json_doc doc(a->get+a->n,a->m);
    json_const req=doc;
    string id=req["response_id"].valuestring();
    if(id.empty())return my_http_error(a,"response_id is required.");
    id="response_id_"+id;
    char c[48];
    mylib_sha256(id.c_str(),id.size(),c);
    char* con_id=(char*)ndb2_got(index_db,c,0);
    if(!con_id)return my_http_error(a,"Response not found.");
    json_mut response=doc.make_object();
    response.insert("con_id",con_id);
    http_send_json(a,Hok Hjson Hc0,response.val);
}
void gpt5_history_list(http_para* a) {
    user_* p=getuser(a->get);
    if(!p)return my_http_error(a,"Please log in first.");
    history*h=(history*)ndb2_got(history_db,p->userid,0);
    if(!h)return http_send(a,Hok Hjson Hc0,"[]",0);
    json_doc doc;
    json_mut ans=doc.make_array();
    for(int i=h->n>100?h->n-100:0;i<h->n;i++){
        content* con=(content*)ndb2_got(content_db,h->con_id[i],0);
        if(!con||con->deleted)continue;
        json_mut item=doc.make_object();
        item.insert("con_id",con->con_id);
        item.insert("name",con->name);
        item.insert("updatetime",con->updatetime);
        ans.push_back_nocpy(item);
    }
    http_send_json(a,Hok Hjson Hc0,ans.val);
}
void gpt5_history_get(http_para* a) {
    user_* p=getuser(a->get);
    json_doc doc(a->get+a->n,a->m);
    content* con=(content*)ndb2_got(content_db,doc["con_id"].valuestring(),0);
    if(!con)return my_http_error(a,"conversation not found.");
    if(!con->publish&&(!p||strcmp(con->ownerid,p->userid)!=0))return my_http_error(a,"Permission denied.");
    json_mut ans=doc.make_object();
    ans.insert("ownername",con->ownername);
    ans.insert("isusing",con->isusing);
    ans.insert("name",con->name);
    ans.insert("format",con->format);
    ans.insert("con_id",con->con_id);
    ans.insert_nocpy("content",doc.parse(con->content));
    http_send_json(a,Hok Hjson Hc0,ans.val);
}
void gpt5_history_rename(http_para* a) {
    user_* p=getuser(a->get);
    if(!p)return my_http_error(a,"Please log in first.");
    json_doc doc(a->get+a->n,a->m);
    json_const request=doc;
    string con_id=request["con_id"].valuestring(),title=request["title"].valuestring();
    if(con_id.empty())return my_http_error(a,"con_id is required.");
    if(title.empty())return my_http_error(a,"title is required.");
    if(title.size()>=sizeof(((content*)0)->name))return my_http_error(a,"title is too long.");
    content* con=(content*)ndb2_got(content_db,con_id.c_str(),0);
    if(!con)return my_http_error(a,"conversation not found.");
    if(strcmp(con->ownerid,p->userid)!=0)return my_http_error(a,"Permission denied.");
    memset(con->name,0,sizeof(con->name));
    memcpy(con->name,title.data(),title.size());
    http_send(a,Hok Hjson Hc0,"{\"ok\":true}",0);
}
void gpt5_history_delete(http_para* a) {
    user_* p=getuser(a->get);
    if(!p)return my_http_error(a,"Please log in first.");
    json_doc doc(a->get+a->n,a->m);
    json_const request=doc;
    string con_id=request["con_id"].valuestring();
    if(con_id.empty())return my_http_error(a,"con_id is required.");
    content* con=(content*)ndb2_got(content_db,con_id.c_str(),0);
    if(!con)return my_http_error(a,"conversation not found.");
    if(strcmp(con->ownerid,p->userid)!=0)return my_http_error(a,"Permission denied.");
    con->deleted=1;
    history* h=(history*)ndb2_got(history_db,p->userid,0);
    if(h){
        int l=0;
        for(int i=0;i<h->n;i++){
            if(strncmp(h->con_id[i],con_id.c_str(),sizeof(h->con_id[i]))==0)continue;
            if(l!=i)memcpy(h->con_id[l],h->con_id[i],sizeof(h->con_id[l]));
            l++;
        }
        h->n=l;
    }
    http_send(a,Hok Hjson Hc0,"{\"ok\":true}",0);
}
void gpt5_share(http_para* a) {
    user_* p=getuser(a->get);
    if(!p)return my_http_error(a,"Please log in first.");
    json_doc doc(a->get+a->n,a->m);
    json_const request=doc;
    string con_id=request["con_id"].valuestring();
    if(con_id.empty())return my_http_error(a,"con_id is required.");
    if(!(request["publish"]==true))return my_http_error(a,"publish must be true.");
    content* con=(content*)ndb2_got(content_db,con_id.c_str(),0);
    if(!con)return my_http_error(a,"conversation not found.");
    if(strcmp(con->ownerid,p->userid)!=0)return my_http_error(a,"Permission denied.");
    con->publish=true;
    http_send(a,Hok Hjson Hc0,"{\"ok\":true}",0);
}
void insert2index_db(const char* tmp,const string&b){
    char* p=(char*)ndb2_got(index_db,tmp,b.length()+10);
    if(p)memcpy(p,b.c_str(),b.length());
}
const char* stringshatmp(char *tmp,const string&a){
    mylib_sha256(a.c_str(),a.length(),tmp);
    return tmp;
}
size_t title_write(char* data,size_t size,size_t count,void* userdata){
    auto& response=*static_cast<string*>(userdata);
    response.append(data,size*count);
    return size*count;
}
string curl_request(const string& body,string& url,string& key){
    if(url.back()=='/')url.pop_back();
    url+="/v1/chat/completions";
    CURL* curl=curl_easy_init();
    if(!curl)return {};
    curl_slist* headers=curl_slist_append(nullptr,"Content-Type: application/json");
    string response;
    if(headers&&curl_slist_append(headers,("Authorization: Bearer "+key).c_str())){
        curl_easy_setopt(curl,CURLOPT_URL,url.c_str());
        curl_easy_setopt(curl,CURLOPT_HTTPHEADER,headers);
        curl_easy_setopt(curl,CURLOPT_POSTFIELDS,body.c_str());
        curl_easy_setopt(curl,CURLOPT_NOSIGNAL,1L);
        curl_easy_setopt(curl,CURLOPT_TIMEOUT,360L);
        curl_easy_setopt(curl,CURLOPT_WRITEFUNCTION,title_write);
        curl_easy_setopt(curl,CURLOPT_WRITEDATA,&response);
        if(curl_easy_perform(curl));
    }
    curl_easy_cleanup(curl);
    curl_slist_free_all(headers);
    return response;
}
void maketitle(char*name,const string& b,json_const config){
    if(!name[0]){
        string model=config["model"].valuestring(),url=config["url"].valuestring(),key=config["Authorization"].valuestring();
        if(model.empty()||url.empty()||key.empty())return;
        json_doc doc;
        json_mut req=doc.parse(R"({"model":0,"messages":[{"role":"user","content":0}]})");
        req["model"].replace(model);
        req["messages"][(size_t)0]["content"].replace("将以下回复的内容取一个简短的标题：\n"+b);
        string body=curl_request(req.stringify_string(),url,key);
        json_doc response(body.data(),body.size());
        string title=response["choices"][(size_t)0]["message"]["content"].valuestring();
        if(title.size()>4&&title.substr(0,2)=="**"&&title.substr(title.size()-2)=="**")title=title.substr(2,title.size()-4);
        if(title.size()>60)title=title.substr(0,utf8_substr(title.c_str(),56))+"...";
        if(!title.empty())strcpy(name,title.c_str());
    }
}
double gpt5_cost(gpt6_ret* usage,json_mut price,reslog* rl) {//填充倍率和useage和used_tokens
    memset(rl,0,sizeof(reslog));
    rl->used_tokens=usage->used_tokens;
    double mul=price["multiply"].IsNumber()?price["multiply"].valuedouble():1;
    string format=price["format"].valuestring();
    if(format=="openrouter"){
        rl->type=1;
        rl->multiply=usage->upstream_cost_usd*mul/0.3*1000000;
        rl->useage=ceil(rl->multiply);
        return usage->upstream_cost_usd*mul;
    }
    if(format=="per"){
        mul*=price["input"].valuedouble();
        rl->type=1;
        rl->multiply=mul/0.3*1000000;
        rl->useage=ceil(rl->multiply);
        if(!rl->used_tokens)rl->useage=0;
        return rl->useage*0.3/1000000;
    }
    if(format=="token"){
        mul*=price["input"].valuedouble();
        rl->type=0;
        rl->multiply=mul*10/3;
        rl->useage=ceil(rl->multiply*rl->used_tokens);
        return rl->useage*0.3/1000000;
    }
    auto f=[](gpt6_ret* usage,json_mut a,double mu,reslog* rl){
        rl->type=2;
        double input=usage->input-usage->cache-usage->makecache;
        rl->inputm=a["input"].valuedouble()*mu;
        rl->outputm=a["output"].valuedouble()*mu;
        rl->cachem=a["cache"].valuedouble()*mu;
        rl->makecachem=a["makecache"].valuedouble()*mu;
        rl->makecache_1hm=a["makecache_1h"].IsNumber()?a["makecache_1h"].valuedouble()*mu:rl->makecachem;
        rl->websearchm=a["websearch"].valuedouble()*mu;
        double ans=rl->inputm*(input>0?input:0)/1000000+
            rl->outputm*usage->output/1000000+
            rl->cachem*usage->cache/1000000+
            rl->makecachem*(usage->makecache-usage->makecache_1h)/1000000+
            rl->makecache_1hm*usage->makecache_1h/1000000+
            rl->websearchm*usage->websearch;
        rl->useage=ceil(ans/0.3*1000000);
        return ans;
    };
    if(format=="normal")return f(usage,price,mul,rl);
    if(format=="deepseek"){// 暂不处理节假日和调休。
        time_t bj=(usage->start_ns>0?usage->start_ns/1000000000LL:time(0))+8*3600;
        tm t{};
        gmtime_r(&bj,&t);
        int minutes=t.tm_hour*60+t.tm_min;
        bool d=t.tm_wday>=1&&t.tm_wday<=5&&((minutes>=9*60&&minutes<12*60)||(minutes>=14*60&&minutes<18*60));
        return f(usage,price,mul*(d?2:1),rl);
    }
    if(format=="lengthdouble")return usage->input>price["length"].valuedouble()?f(usage,price["newprice"],mul,rl):f(usage,price,mul,rl);
    return 0;
}
static void makelog(const core_struct& c){
    if(!c.b.req.format||!c.b.req.format[0])return;
    long long now_ms=gpt6_now_ns()/1000000LL;
    time_t now=now_ms/1000;
    struct tm local_time;
    if(!localtime_r(&now,&local_time))return;
    char timestamp[32];
    size_t len=strftime(timestamp,sizeof(timestamp),"%Y-%m-%d_%H-%M-%S",&local_time);
    if(!len)return;
    snprintf(timestamp+len,sizeof(timestamp)-len,".%03lld",now_ms%1000);
    string directory="/web/res/log";
    string filename=directory+"/"+timestamp;
    mkdir(directory.c_str(),0700);
    json_doc doc;
    json_mut log=doc.make_object();
    log.insert("format",c.b.req.format);
    string append_text=c.b.append.stringify_string();
    json_mut append=doc.parse(append_text.c_str());
    log.insert_nocpy("append",append);
    log.insert("used_tokens",c.b.used_tokens);
    log.insert("input",c.b.input);
    log.insert("output",c.b.output);
    log.insert("cache",c.b.cache);
    log.insert("makecache",c.b.makecache);
    log.insert("makecache_1h",c.b.makecache_1h);
    log.insert("websearch",c.b.websearch);
    log.insert("costcache",c.b.costcache);
    log.insert("costmakecache",c.b.costmakecache);
    log.insert("costmakecache_1h",c.b.costmakecache_1h);
    log.insert("start",c.b.start_ns);
    log.insert("first",c.b.first_ns);
    log.insert("last",c.b.last_ns);
    log.insert("end",c.b.end_ns);
    log.insert("curlcode",c.b.curlcode);
    log.insert("upload_bytes",c.b.upload_bytes);
    log.insert("httpcode",c.b.httpcode);
    log.insert("issse",c.b.issse);
    log.insert("response_id",c.b.response_id.c_str());
    log.insert("model",c.b.req.model);
    log.insert("user",c.p->name);
    log.insert("provider",c.provider.provider.c_str());
    log.insert("stable",c.b.stable);
    log.insert("req",c.req);
    log.insert_nocpy("res_header",doc.make_nocpy(c.b.header.data(),c.b.header.size()));
    json_doc bo(c.b.body.data(),c.b.body.size());
    if(bo)log.insert_nocpy("res_body",(json_mut)bo);
    else{
        json_mut lines=doc.make_array();
        size_t end;
        for(size_t start=0;start<c.b.body.size();start=end+1){
            end=c.b.body.find('\n',start);
            if(end==string::npos)end=c.b.body.size();
            size_t line_len=end-start;
            const char* line=c.b.body.data()+start;
            if(line_len&&line[line_len-1]=='\r')line_len--;
            if(line_len==0)continue;
            if(line_len>5&&memcmp(line,"data:",5)==0){
                json_doc parsed(line+5,line_len-5);
                if(parsed){
                    lines.push_back(parsed);
                    continue;
                }
            }
            lines.push_back_nocpy(doc.make_nocpy(line,line_len));
        }
        log.insert_nocpy("res_body",lines);
    }
    // log.insert_nocpy("res_body",doc.make(c.b.body.data(),c.b.body.size()));
    FILE* fout=fopen((filename+".json").c_str(),"wx");
    for(int index=1;!fout&&errno==EEXIST;index++)fout=fopen((filename+"_"+to_string(index)+".json").c_str(),"wx");
    if(fout){
        log.write_file(fout);
        fclose(fout);
    }
}
#define key_find(str) do{char*t=strcasestr(a->get,str);if(t&&t<a->get+a->n)tmp=t+strlen(str);}while(0)
string gpt5_request_key(http_para* a) {
    char *tmp=0;
    key_find("\nAuthorization: Bearer sk-");
    if(!tmp)key_find("\nAuthorization: sk-");
    if(!tmp)key_find("\nx-api-key: sk-");
    if(!tmp||a->get+a->n-tmp<29)return {};
    const char* end=tmp+27;
    while(*end==' '||*end=='\t')end++;
    if(*end!='\r'||end[1]!='\n')return {};
    return "sk-"+string(tmp,27);
}
struct cache_entry{
    long long time,cache;
};
static int gpt5_cache_want(core_struct& c){
    if(!c.array_name)return 0;
    json_const arr=c.req[c.array_name];
    if(!arr.IsArray())return 0;
    string head=(string)c.p->userid+c.format+"\n"+c.model;
    for(const char* field:{"tools","system","instructions","systemInstruction"}){
        json_const v=c.req[field];
        if(v){
            json_doc scratch;
            head+=(string)"\n"+field+"="+my_format(scratch,scratch.make(v),c.format,0).stringify_string();
        }
    }
    mylib_sha256(head.data(),head.size(),c.cachekey);
    int want=0;
    time_t now=time(0);
    for(json_arr_iter msg(arr);msg.next();){
        json_doc scratch;
        string s=c.cachekey+my_format(scratch,scratch.make(msg.value()),c.format,1).stringify_string();
        mylib_sha256(s.data(),s.size(),c.cachekey);
        cache_entry* e=(cache_entry*)ndb2_got(cache_db,c.cachekey,0);
        if(e&&now<=e->time)want=e->cache;
    }
    return want;
}
static void gpt5_video_work(core_struct& core,gpt6_req& request){
    if(core.b.response_id.empty()){
        if(!core.b.issse)http_send(core.a,H502 Hjson Hc0,R"({"error":{"message":"未收到有效的视频任务号，请勿重复提交"}})",0);
        return;
    }
    char hash[48];
    insert2index_db(stringshatmp(hash,(string)"video_"+core.p->userid+"_"+core.b.response_id),core.model+"\n"+core.provider.provider);
    close(core.a->cl);
    core.a->cl=0;
    string id=core.b.response_id;
    gpt6_req ask=request;
    ask.a=nullptr;
    ask.message.val=nullptr;//查询不需要请求体
    ask.model=id.c_str();
    ask.format="video_ask";
    long long first=core.b.first_ns,uploaded=core.b.upload_bytes;
    time_t until=time(0)+3600;
    for(;;){
        json_doc status(core.b.body.data(),core.b.body.size());
        bool video_pending=status["status"]=="pending"||status["status"]=="in_progress";
        if(core.b.response_id==id&&status["status"].IsString()&&!video_pending)break;
        if(time(0)>=until)break;
        sleep(5);
        core.b=gpt6_work3(ask);
    }
    core.b.req=request;//日志记录原请求的模型
    if(first)core.b.first_ns=first;
    core.b.upload_bytes=uploaded;
}
void gpt5_coreapi(http_para*a,const char* format,const char* array_name){
    if(a->m>128*1024*1024)return ERROR(H400,"请求体太长了");
    string key=gpt5_request_key(a);
    user_* user=getuser_by_apikey(key.c_str());
    if(!user)return http_send(a,H404 Hc0 Htxt,"Not Found",0);
    if(strcmp(format,"video_ask")==0){
        const char* begin=strstr(a->get,"/videos/")+8;
        string id(begin,strcspn(begin,"? "));
        char hash[48];
        const char* saved=(const char*)ndb2_got(index_db,stringshatmp(hash,(string)"video_"+user->userid+"_"+id),0);//model\nprovider
        if(!saved)return ERROR(H404,"视频任务不存在");
        json_doc providers(PROVIDER_CONFIG);
        gpt6_req request{json_const(providers)[strchr(saved,'\n')+1],{nullptr,&providers}};
        request.a=a;
        request.model=id.c_str();
        request.format="video_ask";
        gpt6_work3(request);
        return;
    }
    const apikey_info* info=(const apikey_info*)ndb2_got(apikey_db,key.c_str(),0);
    if(!info)return ERROR(H403,"Invalid API key.");
    if(ndb2_gotmaxlen(info)>=(ll)sizeof(apikey_info))
        if(info->limit>0&&info->useage_all>=info->limit)return ERROR(H403,"该 API Key 已达到累计消费限额。");
    core_struct c(a,format,array_name,user);
    if(key.size()>=4)memcpy(c.keytail,key.data()+key.size()-4,4);
    json_const providers=c.providers;
    c.model=gpt6_request_model(a,c.req,format);
    if(!c.config["model"].has(c.model))return ERROR(H400,"Model not found or provider error.");
    if(!providers.IsObject())return ERROR(H500,"can not read gpt2.json.");
    json_const tmpcheck=c.config["model"][c.model]["format"];
    if(tmpcheck&&!tmpcheck.has(format)){
        string b=(string)"{\"error\":{\"message\":\"模型 "+c.model +" 不支持 "+format+ " 格式\"}}";
        return http_send(a,H400 Hc0 Hjson,b.c_str(),b.size());
    }
    c.keeptitle=c.req["keeptitle"]==true;
    const char* saved=(const char*)ndb2_got(provider_db,provider_pref_hash(key,c.model).c_str(),0);
    const char* requested_provider=c.req["nit_web_provider"].valuestring();
    if(saved&&!strcmp(saved,"ban"))if(!*requested_provider||getuser(string(a->get,a->n).c_str())!=user)
        return ERROR(H403,"该 API Key 已禁止调用此模型。");//给前端开特例
    if(!*requested_provider)requested_provider=saved;
    c.proret=gotprovider(c.p,c.config,providers,c.model,requested_provider);
    if(c.proret.providers.empty())return c.proret.modelava?ERROR(H400,"你选择的渠道已失效，请选择其他渠道"):ERROR(H400,"Model not found.");
    if(c.p->token_used>=c.p->token_limit)return ERROR(H400,"余额不足，访问 https://www.neuqboard.cn/token 获取更多信息");
    c.want=c.proret.isauto?gpt5_cache_want(c):0;//只有auto渠道fake缓存
    c.headsend_interval=json_const(c.config).has("headsend_interval")?(int)c.config["headsend_interval"].valuedouble():30;//0表示关闭
    bool pre_issse=c.req["stream"]==true||strcmp(format,"gemini")==0;//gemini只接流式端点
    c.headsend=c.proret.isauto&&pre_issse&&c.headsend_interval>0;//只对auto渠道的流式请求保活
    for(;c.provider_index<c.proret.providers.size();c.provider_index++){
        c.provider=std::move(c.proret.providers[c.provider_index]);
        gpt6_req request{providers[c.provider.provider],c.req};
        request.a=a;
        request.model=c.model.c_str();
        request.format=format;
        request.send_before_first=c.provider_index+1==c.proret.providers.size()||strcmp(format,"video")==0;
        request.fakewant=c.want;
        request.hasmakecache=c.config["model"][c.model]["price"].has("makecache");
        request.isauto=c.proret.isauto;
        request.headsend=c.headsend;
        request.headsend_interval=c.headsend_interval;
        c.b=gpt6_work3(request);
        if(strcmp(format,"video")==0)gpt5_video_work(c,request);
        c.headsend=c.b.req.headsend;
        c.b.start_ns=c.startns_p;
        c.startns_p=c.b.end_ns;
        if(c.b.stable==0||c.config["file"]==true)makelog(c);//写入日志文件
        if(!c.b.send){
            if(!c.startns)c.startns=c.b.start_ns;
            if(c.b.end_ns-c.startns>(135)*1000000000ll){//2分钟后就不再重试渠道了
                c.b.send=1;
                gpt6_flush(&c.b);
            }
        }
        if(!c.keeptitle&&c.b.send&&a->cl){//网页端阻塞到标题创建完成
            close(a->cl);
            a->cl=0;
        }
        int tmpcache=c.b.cache,tmpmakecache=c.b.makecache,tmpmakecache_1h=c.b.makecache_1h;
        c.b.cache=c.b.costcache;
        c.b.makecache=c.b.costmakecache;
        c.b.makecache_1h=c.b.costmakecache_1h;
        c.cost=gpt5_cost(&c.b,c.provider.cost,&c.rl);//成本
        c.b.cache=tmpcache;
        c.b.makecache=tmpmakecache;
        c.b.makecache_1h=tmpmakecache_1h;
        c.ori=gpt5_cost(&c.b,c.config["model"][c.model]["price"],&c.rl);//原价
        gpt5_cost(&c.b,c.provider.price,&c.rl);//售价
        if(c.b.send==0)c.rl.useage=0;//渠道炸了，不收费
        ADD(&c.p->token_used,c.rl.useage);//加入用量
        gpt4_adduseage(c.p->userid,c.model.c_str(),array_name?c.b.used_tokens:0,c.rl.useage);
        if(c.b.send)apikey_adduseage(key.c_str(),array_name?c.b.used_tokens:0,c.rl.useage);
        if(c.b.stable<2||c.b.stable>=1000)gpt4_addstable((c.model+"_"+c.provider.provider).c_str(),c.b.stable==1,&c.b,c.ori,c.cost,c.rl.useage);//稳定性统计
        gpt5_log(c);//写入个人日志
        // if(c.b.send&&c.b.stable==1)autotest_userok(c.model.c_str(),c.provider.provider.c_str());//自动测试顺延
        if(c.b.send){
            int l=c.b.makecache?c.b.makecache+c.b.cache:c.b.input-26;
            ll t=time(0),td=c.model.substr(0,6)=="claude"?5*60:30*60;
            if(c.b.makecache_1h){
                l=c.b.makecache_1h+c.b.cache;
                td=60*60;
            }
            if(l<1024)l=0;//最低缓存长度1024
            if(l){
                cache_entry* e=(cache_entry*)ndb2_got(cache_db,c.cachekey,sizeof(cache_entry));
                if(e){
                    e->cache=l;
                    e->time=t+td;
                }
            }
            if(c.proret.isauto)if(c.b.stable<2||c.b.stable>=1000)gpt4_addstable((c.model+"_auto").c_str(),c.b.stable==1,&c.b,c.ori,c.cost,c.rl.useage);//稳定性统计auto
            break;
        }
    }
    if(c.config["nohistory"]==true)return;//可以在配置文件里不让进历史记录（磁盘要满了的临时处理方法）
    if(!array_name)return;//image 不进历史记录功能
    json_doc history_doc,old_doc;
    json_mut input=history_doc.make(c.req[array_name]);
    c.b.req.message.val=nullptr;
    c.req.clear();//内存优化
    json_mut oldinput=my_format(old_doc,input,format);
    free(a->get);
    a->get=0;//内存优化
    string().swap(c.b.body);
    string().swap(c.b.bodydelta);
    string().swap(c.b.ca);//内存优化
    for(json_arr_iter i(c.b.append);i.next();)input.push_back(i.value());
    char con_id[32]={0},newhash[44],hash[44];
    {
        json_doc scratch;
        string new_input=(string)"new_input_"+c.p->userid+my_format(scratch,input,format).stringify_string();
        mylib_sha256(new_input.c_str(),new_input.length(),newhash);
    }//内存优化
    string inp=input.stringify_string();
    for(int i=1;i<=50&&oldinput.size();i++){
        string s=(string)"new_input_"+c.p->userid+oldinput.stringify_string();
        mylib_sha256(s.c_str(),s.length(),hash);
        content* cont=(content*)ndb2_got(content_db,(char*)ndb2_got(index_db,hash,0),0);
        if(cont&&!strcmp(cont->format,format)&&!strcmp(cont->hash,hash)){
            if(TRY(&cont->isusing))continue;
            if(strcmp(cont->hash,hash)){
                cont->isusing=0;
                continue;
            }
            cont=(content*)ndb2_got(content_db,cont->con_id,sizeof(content)+10+inp.length());
            if(!cont)exit(282);//DB error!
            memcpy(cont->hash,newhash,44);
            cont->updatetime=time(0);
            memcpy(cont->content,inp.c_str(),inp.length()+1);
            char tmp[48];
            if(!c.b.response_id.empty())insert2index_db(stringshatmp(tmp,"response_id_"+c.b.response_id),cont->con_id);
            insert2index_db(newhash,cont->con_id);
            UNLOCK(cont->isusing);
            return;
        }
        oldinput.pop_back();
    }
    mylib_random_string(con_id,20);
    content*con=(content*)ndb2_got(content_db,con_id,sizeof(content)+inp.length()+10);
    if(!con)exit(283);//DB error!
    memset(con,0,sizeof(content));
    memcpy(con->ownerid,c.p->userid,8);
    memcpy(con->ownername,c.p->name,min(strlen(c.p->name),sizeof(con->ownername)-1));
    con->createtime=con->updatetime=time(0);
    memcpy(con->format,format,min(strlen(format),sizeof(con->format)-1));
    memcpy(con->con_id,con_id,strlen(con_id));
    memcpy(con->hash,newhash,44);
    memcpy(con->content,inp.c_str(),inp.length()+1);
    history* h=(history*)ndb2_got(history_db,c.p->userid,0);
    int n=h?h->n+1:1;
    h=(history*)ndb2_got(history_db,c.p->userid,sizeof(history)+32*n);
    if(h){
        h->n=n;
        if(n==1)memcpy(h->user_id,c.p->userid,8);
        memcpy(h->con_id[n-1],con_id,32);
    }
    char tmppp[48];
    if(!c.b.response_id.empty())insert2index_db(stringshatmp(tmppp,"response_id_"+c.b.response_id),con_id);
    insert2index_db(newhash,con_id);
    if(c.b.used_tokens<=0||(c.b.append.IsArray()&&c.b.append.size()==0))return;
    char title[64]={0};
    maketitle(title,c.b.append.stringify_string(),c.config["title"]);
    con=(content*)ndb2_got(content_db,con_id,0);
    if(con&&!con->name[0]&&title[0])memcpy(con->name,title,strlen(title)+1);
}
void gpt5_responses(http_para* a) {
    // LOG("%.*s\n",a->n,a->get);
    gpt5_coreapi(a,"responses","input");
}
void gpt5_chat_completions(http_para* a) {
    gpt5_coreapi(a,"completions","messages");
}
void gpt5_claude_messages(http_para* a) {
    gpt5_coreapi(a,"claude","messages");
}
void gpt5_gemini_generate_content(http_para* a) {
    gpt5_coreapi(a,"gemini","contents");
}
void gpt5_image_generations(http_para* a) {
    gpt5_coreapi(a,"image",nullptr);
}
void gpt5_videos(http_para* a){
    gpt5_coreapi(a,"video",nullptr);
}
void gpt5_video_query(http_para* a){
    gpt5_coreapi(a,"video_ask",nullptr);
}
void gpt5_models(http_para* a) {
    string key=gpt5_request_key(a);
    user_* p=getuser_by_apikey(key.c_str());
    if(!p)return http_send(a,H404 Hc0 Htxt,"Not Found",0);
    json_doc config_doc(CONFIG),provider_doc(PROVIDER_CONFIG);
    json_const config=config_doc,providers=provider_doc;
    if(!config)return http_send(a,H500 Hjson Hc0,"{\"error\":{\"message\":\"can not read gpt4.json.\"}}",0);
    if(!providers.IsObject())return ERROR(H500,"can not read gpt2.json.");
    json_mut data=config_doc.make_array();
    for(json_obj_iter entry(config["model"]);entry.next();) {
        const char* saved=(const char*)ndb2_got(provider_db,provider_pref_hash(key,entry.key().valuestring()).c_str(),0);
        if(saved&&!strcmp(saved,"ban"))continue;
        json_const model=entry.value();
        bool available=false;
        for(json_arr_iter provider(model["provider"]);provider.next();) {
            const char* name=provider.value().valuestring();
            json_const conf=providers[name];
            if(conf&&(p->admin||conf["public"]==true)) {
                available=true;
                break;
            }
        }
        if(!available)continue;
        json_mut item=config_doc.make_object();
        item.insert_nocpy("id",entry.key().valuestring());
        item.insert_nocpy("object","model");
        item.insert_nocpy("created",0);
        item.insert("owned_by",model["owner"].valuestring());
        data.push_back_nocpy(item);
    }
    json_mut response=config_doc.make_object();
    response.insert_nocpy("object","list");
    response.insert_nocpy("data",data);
    http_send_json(a,Hok Hjson Hc0,response.val);
}
void gpt5_model_list(http_para* a) {
    user_* p=getuser(a->get);
    int bj=p&&(p->admin&2);
    json_doc conf_d(CONFIG),providers(PROVIDER_CONFIG);
    json_mut conf=conf_d;
    if(!conf_d)return ERROR(H500,"can not read gpt4.json.");
    if(!providers)return ERROR(H500,"can not read gpt2.json.");
    conf.erase("provider");
    conf.insert_nocpy("provider",providers.clone(conf_d));
    if(!bj){
        conf.erase("title");
        for (json_obj_iter entry(conf["provider"]); entry.next(); ){
            json_mut provider=entry.value();
            json_mut item=conf_d.make_object();
            item.insert("public",provider["public"]);
            item.insert("price",provider["price"]);
            provider.replace_nocpy(item);
        }
    }
    char *ans=conf.stringify();
    http_send(a,Hok Hjson Hc0,ans?ans:R"({"error":{"message":"gpt4.json error"}})",0);
    free(ans);
}
bool local_request(http_para* a){
    char c=a->get[a->n];
    a->get[a->n]=0;
    bool bj=!strcasestr(a->get,"\r\nX-Forwarded-For:")&&!strcasestr(a->get,"\r\nX-Real-IP:");
    a->get[a->n]=c;
    return bj;
}
struct history_entry{
    char con_id[32];
    content* con;
    long long updatetime;
};
static bool arcc(ndb2 db3,content* p){
    int len=strlen(p->content);
    content* p2=(content*)ndb2_got(db3,p->con_id,sizeof(content)+len+1);
    if(!p2){
        ndb2_free(db3);
        return 1;
    }
    memcpy(p2,p,sizeof(content)+len+1);
    return 0;
}
void gpt5_dbclean4(http_para* a){
    if(!local_request(a))return http_send(a,Hok Hc0 Htxt,"Error: Permission Denied.",0);
    int maxx=0;
    sscanf(a->get+a->n,"%d",&maxx);
    if(maxx<100||maxx>10000)return http_send(a,Hok Hc0 Htxt,"Error: maxx",0);
    ndb2 db3=ndb2_init("/web/res/pri/gpt5content3.ndb2");
    if(!db3)return http_send(a,Hok Hc0 Htxt,"Error: db open",0);
    char key[48]={0};
    int cons=0,cona=0;
    http_send(a,0,Hok Hc0 Htxt "\r\n\r\nstart\n",0);
    std::set<string>se;
    for(history* h=(history*)ndb2_next(history_db,key); h; h=(history*)ndb2_next(history_db,key)) {
        int n=h->n;
        cons+=n;
        std::vector<history_entry>he(n);
        for(int i=0;i<n;i++){
            memcpy(he[i].con_id,h->con_id[i],sizeof(he[i].con_id));
            content* p=(content*)ndb2_got(content_db,h->con_id[i],0);
            he[i].con=p;
            he[i].updatetime=p?p->updatetime:0;
        }
        for(int i=0;i<n;i++)if(!he[i].con)swap(he[i--],he[--n]);
        std::sort(he.begin(),he.begin()+n,[](const history_entry& a,const history_entry& b){
            return a.updatetime<b.updatetime;
        });
        int s=max(0,n-maxx);
        for(int i=0;i<s;i++){
            if(arcc(db3,he[i].con))return http_send(a,0,"Error: db",0);
            ndb2_del(content_db,he[i].con_id);
        }
        for(int i=0;s+i<n;i++){
            memcpy(h->con_id[i],he[s+i].con_id,sizeof(h->con_id[i]));
            se.insert(h->con_id[i]);
        }
        h->n=n-s;
        cona+=n-s;
        char c[48];
        sprintf(c,"H %d %d\n",cons,cona);
        http_send(a,0,c,0);
    }
    http_send(a,0,"ok 1\n",0);
    memset(key,0,sizeof(key));
    while(content *p=(content*)ndb2_next(content_db,key))if(!se.count(key)){
            if(arcc(db3,p))return http_send(a,0,"Error: db",0);
            ndb2_del(content_db,key);
        }
    ndb2_free(db3);
    http_send(a,0,"ok 2\n",0);
}
