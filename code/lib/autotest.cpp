#include "autotest.h"
#include "cppJSON.h"
#include "json.h"
#include "gptapi6.h"
#include "mylib.h"
#include "ndb2.h"
#include "user.h"
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <string>
using namespace std;
#define CONFIG "/web/res/pri/gpt4.json"
#define QUESTION "/web/res/pri/gpt5.json"
#define LOGDIR "/web/res/autotest"
#define DENY(H,message) http_send(a,H Hjson Hc0,"{\"error\":{\"message\":\"" message "\"}}",0)
struct autotest_item{
    double vtime;//测试间隔（小时），0不测
    long long last;//question非空：上次测试时间；question为空：该渠道上次用户请求成功时间
    int blocked;//仅question为空时使用：auto不再走该渠道
};
static ndb2 autotest_db;//sha256(model\nprovider\nquestion) -> autotest_item
static autotest_item* got(const string& model,const string& provider,const string& question,bool create){
    string s=model+"\n"+provider+"\n"+question;
    char key[48]={0};
    mylib_sha256(s.data(),s.size(),key);
    return (autotest_item*)ndb2_got(autotest_db,key,create?sizeof(autotest_item):0);
}
bool autotest_blocked(const char* model,const char* provider){
    autotest_item* p=got(model,provider,"",0);
    return p&&p->blocked;
}
void autotest_userok(const char* model,const char* provider){
    autotest_item* p=got(model,provider,"",1);
    if(p)p->last=time(0);
}
static string dayfile(time_t t){
    struct tm lt;
    char day[32]={0};
    localtime_r(&t,&lt);
    strftime(day,sizeof(day),"/%Y-%m-%d.jsonl",&lt);
    return (string)LOGDIR+day;
}
static void test(const string& model,const string& provider,const char* name,json_const question,const cppJSON& conf){
    json_doc doc;
    json_mut req=doc.make(question["question"]),rec=doc.make_object();
    req.put_nocpy("model",model.c_str());
    const char* format=question["format"].valuestring();
    if(!*format)format="completions";
    long long start=gpt6_now_ns();
    char* message=req.stringify();
    if(!message)return;
    gpt6_req request{};
    request.message=message;
    request.model=model.c_str();
    request.conf=conf;
    request.format=format;
    gpt6_ret result=gpt6_work3(request);
    free(message);
    result.req.message=request.message=nullptr;
    rec.insert_nocpy("time",(long long)time(0));
    rec.insert_nocpy("model",model.c_str());
    rec.insert_nocpy("provider",provider.c_str());
    rec.insert_nocpy("name",name);
    rec.insert_nocpy("question",req);
    string append=result.append.stringify_Unformatted();
    rec.insert_nocpy("append",doc.parse(append.c_str()));
    if(question["ans"].IsString()){
        const char* expected=question["ans"].valuestring();
        rec.insert_nocpy("ans",expected);
        rec.insert_nocpy("match",append.find(expected)!=string::npos);
    }
    rec.insert_nocpy("stable",result.stable);
    rec.insert_nocpy("httpcode",(long long)result.httpcode);
    rec.insert_nocpy("info",result.info.c_str());
    rec.insert_nocpy("output",result.output);
    if(result.first_ns)rec.insert_nocpy("first",(result.first_ns-start)/1000000000.0);
    rec.insert_nocpy("total",(result.end_ns-start)/1000000000.0);
    mkdir(LOGDIR,0700);
    FILE* f=fopen(dayfile(time(0)).c_str(),"a");
    if(f){
        rec.write_file(f,false,WRITEFLAG|YYJSON_WRITE_NEWLINE_AT_END);
        fclose(f);
    }
}
static void* loop(void*){
    for(;;sleep(30)){
        json_doc config(CONFIG),question_doc(QUESTION);
        json_const qs=question_doc;
        cppJSON providers=cppJSON::from_file("/web/res/pri/gpt2.json");
        if(!config||!qs||!providers.IsObject())continue;
        for(json_obj_iter entry(config["model"]);entry.next();){
            if(!entry.value()["auto"])continue;
            string model=entry.key().valuestring();
            for(json_arr_iter channel(entry.value()["all"]);channel.next();){
                string provider=channel.value().valuestring();
                cppJSON conf=providers[provider];
                if(!conf)continue;
                for(json_obj_iter question(qs);question.next();){
                    const char* name=question.key().valuestring();
                    autotest_item* it=got(model,provider,name,0),*ch=got(model,provider,"",0);
                    if(!it||!(it->vtime>0))continue;
                    long long v=it->vtime*3600,next=max(it->last,ch?ch->last:0)+v;//用户请求成功会顺延，但不超过2*vtime
                    if(time(0)<min(next,it->last+2*v))continue;
                    test(model,provider,name,question.value(),conf);
                    it->last=time(0);
                }
            }
        }
    }
    return 0;
}
void autotest_init(){
    autotest_db=ndb2_init("/web/res/pri/gpt5autotest.ndb2");
    pthread_t id;
    if(!pthread_create(&id,0,loop,0))pthread_detach(id);
    else exit(-98);
}
void autotest_get(http_para* a){//{"model":""} -> {"question":[],"state":{provider:{"blocked":bool,"vtime":{question:小时}}},"record":[]}
    user_* p=getuser(a->get);
    if(!p)return DENY(H401,"Please log in first.");
    if(!(p->admin&2))return DENY(H403,"Permission denied.");
    json_doc doc(a->get+a->n,a->m),config_doc(CONFIG),question_doc(QUESTION);
    json_const req=doc,config=config_doc,qs=question_doc;
    json_mut ans=doc.make_object(),names=doc.make_array(),state=doc.make_object(),record=doc.make_array();
    string model=req["model"].valuestring();
    for(json_obj_iter question(qs);question.next();)names.push_back_nocpy(question.key().valuestring());
    for(json_arr_iter entry(config["model"][model.c_str()]["all"]);entry.next();){
        const char* provider=entry.value().valuestring();
        json_mut status=doc.make_object(),vt=doc.make_object();
        status.insert_nocpy("blocked",autotest_blocked(model.c_str(),provider));
        for(json_obj_iter question(qs);question.next();){
            const char* name=question.key().valuestring();
            autotest_item* it=got(model,provider,name,0);
            vt.put_nocpy(name,it?it->vtime:0.0);
        }
        status.insert_nocpy("vtime",vt);
        state.put_nocpy(provider,status);
    }
    time_t now=time(0);
    for(int d=3;d>=0;d--){//最近3天
        ifstream fin(dayfile(now-d*86400));
        for(string line;getline(fin,line);){
            json_doc line_doc(line.data(),line.size());
            json_const rec=line_doc;
            if(rec["model"]==model.c_str()&&rec["time"].valuedouble()>=now-72*3600)record.push_back(rec);
        }
    }
    ans.insert_nocpy("question",names);
    ans.insert_nocpy("state",state);
    ans.insert_nocpy("record",record);
    http_send_json(a,Hok Hjson Hc0,ans.val);
}
void autotest_set(http_para* a){//{"model":"","provider":"","blocked":bool,"vtime":{question:小时}}，blocked和vtime均可省略
    user_* p=getuser(a->get);
    if(!p)return DENY(H401,"Please log in first.");
    if(!(p->admin&2))return DENY(H403,"Permission denied.");
    json_doc doc(a->get+a->n,a->m);
    json_const req=doc;
    string model=req["model"].valuestring(),provider=req["provider"].valuestring();
    if(model.empty()||provider.empty())return DENY(H400,"Bad request.");
    if(req["blocked"].IsBool()){
        autotest_item* ch=got(model,provider,"",1);
        if(ch)ch->blocked=req["blocked"]==true;
    }
    for(json_obj_iter entry(req["vtime"]);entry.next();){
        json_const value=entry.value();
        if(!value.IsNumber()||!(value.valuedouble()>=0))continue;
        autotest_item* it=got(model,provider,entry.key().valuestring(),1);
        if(it)it->vtime=value.valuedouble();
    }
    http_send(a,Hok Hjson Hc0,"{\"ok\":true}",0);
}
