#include "gptapi5.h"
#include "json.h"
#include "gptapi4.h"
#include "cppJSON.h"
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
ndb2 index_db;//sha256(response_id) -> con_id
ndb2 history_db;//user_id -> history
ndb2 provider_db;//userid_model -> preferred provider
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
    cppJSON price,cost;//卖价和成本价
};
struct pro_ret{
    vector<pro_ret1>providers;
    bool isauto,modelava;
    const char*saved;
};
static void mergeprice(cppJSON& price,const cppJSON& overrides){
    for(cppJSON i:overrides){
        string key=i.namestring();
        cppJSON current=price[key];
        if(current.IsObject()&&i.IsObject())mergeprice(current,i);
        else price.insert(key.c_str(),i);
    }
}
void initproret(pro_ret1*tmp,cppJSON a,cppJSON price){
    tmp->price=price.clone();
    if(!tmp->price.IsObject())tmp->price=cppJSON("{}");
    tmp->cost=price.clone();
    if(!tmp->cost.IsObject())tmp->cost=cppJSON("{}");
    mergeprice(tmp->price,a["price"]);
    mergeprice(tmp->cost,a["cost"]);
}
bool checkpro(pro_ret&a,user_*p,cppJSON& config,string& model,string saved){
    if(saved=="auto"){
        cppJSON jmodel=config["model"][model],aut=jmodel["auto"];
        if(!aut)return 0;
        pro_ret1 tmpre;
        initproret(&tmpre,jmodel["auto"],jmodel["price"]);
        for(cppJSON i:aut["provider"]){
            cppJSON tmp=config["provider"][i];
            if(tmp&&(p->admin||tmp["public"]==true)&&!autotest_blocked(model.c_str(),((string)i).c_str())){
                tmpre.provider=i;
                pro_ret1 tmp2;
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
    cppJSON tmp=config["provider"][saved];
    if(tmp&&(p->admin||tmp["public"]==true)){
        pro_ret1 tmp2;
        initproret(&tmp2,tmp,config["model"][model]["price"]);
        tmp2.provider=saved;
        a.providers.push_back(std::move(tmp2));
        a.isauto=0;
        return 1;
    }
    return 0;
}
pro_ret gotprovider(user_*p,cppJSON& config,string& model,const char*saved=0){
    pro_ret ans{},ans2{};
    string key=(string)p->userid+"_"+model;
    if(!saved)saved=(const char*)ndb2_got(provider_db,key.c_str(),0);
    ans.saved=saved;
    cppJSON pros=config["model"][model]["provider"];
    if(pros.has(saved)&&checkpro(ans,p,config,model,saved))return ans;
    for(cppJSON pro:pros)if(checkpro(saved?ans2:ans,p,config,model,pro)){
            ans.modelava=true;
            return ans;
        }
    return ans;
}
void gpt5_apikey(http_para* a) {
    user_* p=getuser(a->get);
    if(!p)return my_http_error(a,"Please log in first.");
    json_doc request(a->get+a->n,a->m);
    cppJSON config=cppJSON::from_file(CONFIG),providers=cppJSON::from_file(PROVIDER_CONFIG);
    if(!config)return my_http_error(a,"can not read gpt4.json.");
    if(!providers.IsObject())return my_http_error(a,"can not read gpt2.json.");
    config.insert("provider",std::move(providers));
    bool rotate=request["rotate"]==true;
    string model=request["model"].valuestring(),provider=request["provider"].valuestring();
    if(!model.empty()&&!provider.empty()) {
        pro_ret tmp{};
        if(!config["model"][model]["provider"].has(provider.c_str())||!checkpro(tmp,p,config,model,provider))return my_http_error(a,"Invalid provider.");
        string key=(string)p->userid+"_"+model;
        char* saved=(char*)ndb2_got(provider_db,key.c_str(),provider.size()+1);
        if(saved)memcpy(saved,provider.c_str(),provider.size()+1);
    }
    char apikey[31],apikey2[31];
    if(!get_apikey(p,APIKEY_NORMAL,rotate,apikey)||!get_apikey(p,APIKEY_OFFICIAL,request["rotate2"]==true,apikey2))return ERROR(H500,"Cannot get API key.");
    if(!p->token_limit&&p->admin)p->token_limit=10000000ULL;
    json_mut ans=request.make_object(),selected=request.make_object();
    ans.insert("api_key",apikey);
    ans.insert("api_key2",apikey2);
    ans.insert("token_limit",p->token_limit);
    ans.insert("token_used",p->token_used);
    ans.insert("admin",p->admin!=0);
    for(cppJSON item:config["model"]) {
        string model=item.a->string;
        pro_ret sel=gotprovider(p,config,model);
        if(sel.providers.size()>0)selected.put(model.c_str(),sel.isauto?"auto":sel.providers[0].provider.c_str());
        else if(sel.modelava&&sel.saved)selected.put(model.c_str(),(string(sel.saved)+"(已失效)").c_str());
    }
    ans.insert_nocpy("selected_provider",selected);
    http_send_json(a,Hok Hjson Hc0,ans.val);
}
static void gpt5_log(user_* p,const string& model,const string& provider,gpt6_ret&b,bool isauto,bool isswitch,reslog* rl,double cost) {
    reslog log;
    reslog* item=&log;
    memcpy(item,rl,sizeof(reslog));//rl已在gpt5_cost中清零
    memcpy(item->model,model.data(),min(model.size(),sizeof(item->model)-1));
    memcpy(item->provider,provider.data(),min(provider.size(),sizeof(item->provider)-1));
    // item->used_tokens;在gpt5_cost中填充
    // item->cachereturn;在gpt5_cost之后由缓存补偿填充
    // item->multiply;在gpt5_cost中填充
    item->time=time(0);
    item->input=b.input;
    item->output=b.output;
    item->cache=b.cache;
    item->makecache=b.makecache;
    item->websearch=b.websearch;
    item->makecache_1h=b.makecache_1h;
    item->cost=cost;
    item->start=b.start_ns;
    item->first=b.first_ns;
    item->last=b.last_ns;
    item->end=b.end_ns;
    // item->type;在gpt5_cost中填充
    item->stable=b.stable;
    // item->info;//gpt4_addlog中填充
    item->costcache=b.costcache;
    item->costmakecache=b.costmakecache;
    item->costmakecache_1h=b.costmakecache_1h;
    item->isauto=isauto;
    item->finish_reason=b.finish_reason;
    item->isswitch=isswitch;
    // item->cachereturn_refund;在gpt5_cost之后由缓存补偿填充
    // item->useage=useage;在gpt5_cost中填充
    // item->inputm,outputm,cachem,makecachem,websearchm,makecache_1hm;在gpt5_cost中填充
    gpt4_addlog(p->userid,item,b.info.c_str());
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
void maketitle(char*name,const string& b,const cppJSON& config){
    if(!name[0]){
        string model=config["model"],url=config["url"],key=config["Authorization"];
        if(model.empty()||url.empty()||key.empty())return;
        cppJSON req(R"({"model":0,"messages":[{"role":"user","content":0}]})");
        req["model"]=model;
        req["messages"][0]["content"]="将以下回复的内容取一个简短的标题：\n"+b;
        cppJSON response(curl_request(req.stringify_Unformatted(),url,key).c_str());
        string title=response["choices"][0]["message"]["content"];
        if(title.size()>4&&title.substr(0,2)=="**"&&title.substr(title.size()-2)=="**")title=title.substr(2,title.size()-4);
        if(title.size()>60)title=title.substr(0,utf8_substr(title.c_str(),56))+"...";
        if(!title.empty())strcpy(name,title.c_str());
    }
}
double gpt5_cost(gpt6_ret* usage,const cppJSON& price,reslog* rl) {//填充倍率和useage和used_tokens
    memset(rl,0,sizeof(reslog));
    rl->used_tokens=usage->used_tokens;
    double mul=price["multiply"].valuedouble();
    if(mul==0)mul=1;
    // if(price["dollar"]==true)mul*=7;
    string format=price["format"];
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
    auto f=[](gpt6_ret* usage,const cppJSON& a,double mu,reslog* rl){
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
void makelog(gpt6_ret*ans,const char* model,const char* message,const char*name,string&provider,bool isauto){
    if(!ans||!ans->format||!ans->format[0])return;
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
    log.insert("format",ans->format);
    string append_text=ans->append.stringify_Unformatted();
    json_mut append=doc.parse(append_text.c_str());
    log.insert_nocpy("append",append);
    log.insert("used_tokens",ans->used_tokens);
    log.insert("input",ans->input);
    log.insert("output",ans->output);
    log.insert("cache",ans->cache);
    log.insert("makecache",ans->makecache);
    log.insert("makecache_1h",ans->makecache_1h);
    log.insert("websearch",ans->websearch);
    log.insert("costcache",ans->costcache);
    log.insert("costmakecache",ans->costmakecache);
    log.insert("costmakecache_1h",ans->costmakecache_1h);
    log.insert("start",ans->start_ns);
    log.insert("first",ans->first_ns);
    log.insert("last",ans->last_ns);
    log.insert("end",ans->end_ns);
    log.insert("curlcode",ans->curlcode);
    log.insert("upload_bytes",ans->upload_bytes);
    log.insert("httpcode",ans->httpcode);
    log.insert("issse",ans->issse);
    log.insert("response_id",ans->response_id.c_str());
    log.insert("model",model);
    log.insert("user",name);
    log.insert("provider",provider.c_str());
    log.insert("stable",ans->stable);
    log.insert_nocpy("req",doc.parse(message));
    log.insert_nocpy("res_header",doc.make_nocpy(ans->header.data(),ans->header.size()));
    json_doc bo(ans->body.data(),ans->body.size());
    if(bo)log.insert_nocpy("res_body",(json_mut)bo);
    else{
        json_mut lines=doc.make_array();
        const string& body=ans->body;
        size_t end;
        for(size_t start=0;start<body.size();start=end+1){
            end=body.find('\n',start);
            if(end==string::npos)end=body.size();
            size_t line_len=end-start;
            const char* line=body.data()+start;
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
    // log.insert_nocpy("res_body",doc.make(ans->body.data(),ans->body.size()));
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
int gpt5_cache_want(user_* p,const char* format,const string& model,const cppJSON& req,const char* array_name,char st[44]){
    cppJSON arr=req[array_name];
    if(!arr.IsArray())return 0;
    string head=(string)p->userid+format+"\n"+model;
    for(const char* field:{"tools","system","instructions","systemInstruction"}){
        cppJSON v=req[field];
        if(v.a)head+=(string)"\n"+field+"="+my_format(v,format,0).stringify_Unformatted();
    }
    mylib_sha256(head.data(),head.size(),st);
    int want=0;
    time_t now=time(0);
    for(cppJSON msg:arr){
        string s=st+my_format(msg,format,1).stringify_Unformatted();
        mylib_sha256(s.data(),s.size(),st);
        cache_entry* e=(cache_entry*)ndb2_got(cache_db,st,0);
        if(e&&now<=e->time)want=e->cache;
    }
    return want;
}
void gpt5_coreapi(http_para*a,const char* format,const char* array_name){
    long long startns_p=gpt6_now_ns();
    if(a->m>128*1024*1024)return ERROR(H400,"请求体太长了");
    string key=gpt5_request_key(a);
    user_* p=getuser_by_apikey(key.c_str());
    if(!p)return http_send(a,H404 Hc0 Htxt,"Not Found",0);
    bool official=!memcmp(p->apikey2,key.c_str()+3,28);
    if(!official&&memcmp(p->apikey1,key.c_str()+3,28))return http_send(a,H404 Hc0 Htxt,"Not Found",0);
    cppJSON req(a->get+a->n),config=cppJSON::from_file(CONFIG),providers=cppJSON::from_file(PROVIDER_CONFIG);
    string model=gpt6_request_model(a,req,format);
    if(!config["model"].has(model))return ERROR(H400,"Model not found or provider error.");
    if(!providers.IsObject())return ERROR(H500,"can not read gpt2.json.");
    config.insert("provider",std::move(providers));
    cppJSON tmpcheck=config["model"][model]["format"];
    if(tmpcheck&&!tmpcheck.has(format)){
        string b=(string)"{\"error\":{\"message\":\"模型 "+model +" 不支持 "+format+ " 格式\"}}";
        return http_send(a,H400 Hc0 Hjson,b.c_str(),b.size());
    }
    pro_ret proret;
    bool keeptitle=req["keeptitle"]==true;
    string provider=official?config["model"][model]["of"]:req["nit_web_provider"].valuestring();
    if(!provider.empty())proret=gotprovider(p,config,model,provider.c_str());
    else proret=gotprovider(p,config,model);
    if(official&&(proret.providers.empty()||provider.empty()||provider=="auto"))return ERROR(H400,"该模型无官渠可用");
    if(proret.providers.empty())return proret.modelava?ERROR(H400,"你选择的渠道已失效，请选择其他渠道"):ERROR(H400,"Model not found.");
    if(p->token_used>=p->token_limit)return ERROR(H400,"余额不足，访问 https://www.neuqboard.cn/token 获取更多信息");
    gpt6_ret b;
    long long startns=0;
    char cachekey[44]={0};
    int want=proret.isauto?gpt5_cache_want(p,format,model,req,array_name,cachekey):0;//只有auto渠道fake缓存
    int headsend_interval=config.has("headsend_interval")?(int)config["headsend_interval"].valuedouble():30;//0表示关闭
    bool pre_issse=req["stream"]==true||strcmp(format,"gemini")==0;//gemini只接流式端点
    int headsend=proret.isauto&&pre_issse&&headsend_interval>0;//只对auto渠道的流式请求保活
    for(int k=0;k<(int)proret.providers.size();k++){
        string& provider=proret.providers[k].provider;
        bool isauto=proret.isauto,last=k+1==(int)proret.providers.size();
        b=gpt6_work3(a,a->get+a->n,model.c_str(),config["provider"][provider],format,last,want,config["model"][model]["price"].has("makecache"),isauto,headsend,headsend_interval);
        headsend=b.headsend;
        b.start_ns=startns_p;
        startns_p=b.end_ns;
        if((b.stable==0||config["file"]==true)&&!official)makelog(&b,model.c_str(),a->get+a->n,p->name,provider,isauto);//写入日志文件
        if(!b.send){
            if(!startns)startns=b.start_ns;
            if(b.end_ns-startns>(135)*1000000000ll){//2分钟后就不再重试渠道了
                b.send=1;
                gpt6_flush(&b);
            }
        }
        if(!keeptitle&&b.send){//网页端阻塞到标题创建完成
            close(a->cl);
            a->cl=0;
        }
        reslog rl;
        int tmpcache=b.cache,tmpmakecache=b.makecache,tmpmakecache_1h=b.makecache_1h;
        b.cache=b.costcache;
        b.makecache=b.costmakecache;
        b.makecache_1h=b.costmakecache_1h;
        double cost=gpt5_cost(&b,proret.providers[k].cost,&rl);//成本
        b.cache=tmpcache;
        b.makecache=tmpmakecache;
        b.makecache_1h=tmpmakecache_1h;
        double ori=gpt5_cost(&b,config["model"][model]["price"],&rl);//原价
        gpt5_cost(&b,proret.providers[k].price,&rl);//售价
        if(b.send==0)rl.useage=0;//渠道炸了，不收费
        ADD(&p->token_used,rl.useage);//加入用量
        gpt4_adduseage(p->userid,model.c_str(),strcmp(format,"image")==0?0:b.used_tokens,rl.useage);
        if(b.stable<2||b.stable>=1000)gpt4_addstable((model+"_"+provider).c_str(),b.stable==1,&b,ori,cost,rl.useage);//稳定性统计
        gpt5_log(p,model,provider,b,isauto,!b.send,&rl,cost);//写入个人日志
        // if(b.send&&b.stable==1)autotest_userok(model.c_str(),provider.c_str());//自动测试顺延
        if(b.send){
            int l=b.makecache?b.makecache+b.cache:b.input-26;
            ll t=time(0),td=model.substr(0,6)=="claude"?5*60:30*60;
            if(b.makecache_1h){
                l=b.makecache_1h+b.cache;
                td=60*60;
            }
            if(l<1024)l=0;//最低缓存长度1024
            if(l){
                cache_entry* e=(cache_entry*)ndb2_got(cache_db,cachekey,sizeof(cache_entry));
                if(e){
                    e->cache=l;
                    e->time=t+td;
                }
            }
            if(isauto)if(b.stable<2||b.stable>=1000)gpt4_addstable((model+"_auto").c_str(),b.stable==1,&b,ori,cost,rl.useage);//稳定性统计auto
            break;
        }
    }
    if(config["nohistory"]==true)return;//可以在配置文件里不让进历史记录（磁盘要满了的临时处理方法）
    if(!array_name||official)return;//image 不进历史记录功能
    cppJSON input=req[array_name].clone();
    req.clear();//内存优化
    cppJSON oldinput=my_format(input,format);
    free(a->get);
    a->get=0;//内存优化
    string().swap(b.body);
    string().swap(b.bodydelta);
    string().swap(b.ca);//内存优化
    for(auto i:b.append)input.push_back(i);
    char con_id[32]={0},newhash[44],hash[44];
    {
        string new_input=(string)"new_input_"+p->userid+my_format(input,format).stringify_Unformatted();
        mylib_sha256(new_input.c_str(),new_input.length(),newhash);
    }//内存优化
    string inp=input.stringify_Unformatted();
    for(int i=1;i<=50&&oldinput.a&&oldinput.a->child;i++){
        string s=(string)"new_input_"+p->userid+oldinput.stringify_Unformatted();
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
            if(!b.response_id.empty())insert2index_db(stringshatmp(tmp,"response_id_"+b.response_id),cont->con_id);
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
    memcpy(con->ownerid,p->userid,8);
    memcpy(con->ownername,p->name,min(strlen(p->name),sizeof(con->ownername)-1));
    con->createtime=con->updatetime=time(0);
    memcpy(con->format,format,min(strlen(format),sizeof(con->format)-1));
    memcpy(con->con_id,con_id,strlen(con_id));
    memcpy(con->hash,newhash,44);
    memcpy(con->content,inp.c_str(),inp.length()+1);
    history* h=(history*)ndb2_got(history_db,p->userid,0);
    int n=h?h->n+1:1;
    h=(history*)ndb2_got(history_db,p->userid,sizeof(history)+32*n);
    if(h){
        h->n=n;
        if(n==1)memcpy(h->user_id,p->userid,8);
        memcpy(h->con_id[n-1],con_id,32);
    }
    char tmppp[48];
    if(!b.response_id.empty())insert2index_db(stringshatmp(tmppp,"response_id_"+b.response_id),con_id);
    insert2index_db(newhash,con_id);
    if(b.used_tokens<=0||(b.append.IsArray()&&b.append.size()==0))return;
    char title[64]={0};
    maketitle(title,b.append.stringify_Unformatted(),config["title"]);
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
void gpt5_models(http_para* a) {
    string key=gpt5_request_key(a);
    user_* p=getuser_by_apikey(key.c_str());
    if(!p)return http_send(a,H404 Hc0 Htxt,"Not Found",0);
    bool official=!memcmp(p->apikey2,key.c_str()+3,28);
    if(!official&&memcmp(p->apikey1,key.c_str()+3,28))return http_send(a,H404 Hc0 Htxt,"Not Found",0);
    json_doc config_doc(CONFIG),provider_doc(PROVIDER_CONFIG);
    json_const config=config_doc,providers=provider_doc;
    if(!config)return http_send(a,H500 Hjson Hc0,"{\"error\":{\"message\":\"can not read gpt4.json.\"}}",0);
    if(!providers.IsObject())return ERROR(H500,"can not read gpt2.json.");
    json_mut data=config_doc.make_array();
    for(json_obj_iter entry(config["model"]);entry.next();) {
        json_const model=entry.value();
        bool available=false;
        string of=model["of"].valuestring();
        for(json_arr_iter provider(model["provider"]);provider.next();) {
            const char* name=provider.value().valuestring();
            json_const conf=providers[name];
            if(official&&(name!=of||of.empty()||of=="auto"||!conf.IsObject()))continue;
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
        item.insert_nocpy("owned_by","neuqboard");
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
