#include "pay.h"
#include "json.h"
#include "gptapi5.h"
#include "mylib.h"
#include "ndb2.h"
#include "user.h"
#include <algorithm>
#include <cerrno>
#include <cctype>
#include <cstdio>
#include <climits>
#include <cstring>
#include <fcntl.h>
#include <mutex>
#include <string>
#include <sys/sendfile.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
using namespace std;
struct card_{
    int state;//0空节点 1可兑换 2已兑换
    long long value;
    long long createtime,usetime;
    char userid[10];
    int no_invoice;//0可开票 1不可开票，老数据缺少该字段按0处理
};
ndb2 card_db;//卡密(40B字符串) -> card_
void card_init(){
    card_db=ndb2_init("/web/res/pri/card.ndb2");
}
void admin_card_create(http_para* a){
    user_* p=getuser(a->get);
    if(!p||!(p->admin&2))return http_send(a,H403 Hjson Hc0,"{\"error\":{\"message\":\"Permission denied.\"}}",0);
    json_doc doc(a->get+a->n,a->m);
    json_const req=doc;
    int amount=req["amount"].valuedouble();
    long long value=req["value"].valuedouble();
    int no_invoice=req.has("no_invoice")&&req["no_invoice"].valueint()==1;
    if(amount>1000||value<0)return http_send(a,H403 Hjson Hc0,"{\"error\":{\"message\":\"amount or value error.\"}}",0);
    json_mut ans=doc.make_array();
    for(int i=1;i<=amount;i++){
        char key[41]={0};
        card_* c;
        mylib_random_string(key,40);
        if(!(c=(card_*)ndb2_got(card_db,key,sizeof(card_))))return http_send(a,H500 Hjson Hc0,"{\"error\":{\"message\":\"db error.\"}}",0);
        c->value=value;
        c->createtime=time(0);
        c->no_invoice=no_invoice;
        asm volatile("":::"memory");
        c->state=1;
        ans.push_back(key);
    }
    http_send_json(a,Hok Hjson Hc0,ans.val);
}
void card_redeem(http_para* a){
    user_* p=getuser(a->get);
    if(!p)return http_send(a,H401 Hjson Hc0,"{\"error\":{\"message\":\"Please log in first.\"}}",0);
    json_doc doc(a->get+a->n,a->m);
    json_const req=doc;
    string key=req["card"].valuestring();
    card_* c=(card_*)ndb2_got(card_db,key.c_str(),0);
    if(!c||c->state==0)return http_send(a,H404 Hjson Hc0,"{\"error\":{\"message\":\"卡密不存在\"}}",0);
    if(!__sync_bool_compare_and_swap(&c->state,1,2))return http_send(a,H409 Hjson Hc0,"{\"error\":{\"message\":\"卡密已被使用\"}}",0);
    c->usetime=time(0);
    memcpy(c->userid,p->userid,8);
    bool no_invoice=ndb2_gotmaxlen(c)>=(long long)sizeof(card_)&&c->no_invoice!=0;//老卡密无该字段，视为可开票
    ADD(&p->token_limit,c->value);
    if(!no_invoice)ADD(&p->invoice_limit,c->value);
    reslog rl;
    memset(&rl,0,sizeof(rl));
    memcpy(rl.model,"card_redeem",11);
    rl.time=c->usetime;
    rl.type=3;
    rl.stable=1;
    rl.useage=c->value;
    string masked=key.substr(0,4)+"****"+key.substr(36);
    gpt4_addlog(p->userid,&rl,masked.c_str());
    http_send(a,Hok Hjson Hc0,"ok",0);
}

#ifndef INVOICE_FILE
#define INVOICE_FILE "/web/res/pri/gpt6.json"
#endif

namespace {
const char private_headers[]="Cache-Control: private, no-store\r\nX-Content-Type-Options: nosniff\r\n";

void invoice_error(http_para* request,int status,const char* message){
    json_doc doc;
    auto error=doc.make_object();
    error.insert("error",message);
    http_send_json(request,(string(httpcode(status))+Hjson+private_headers).c_str(),error.val);
}

bool valid_text(json_const field,size_t limit){
    size_t length=yyjson_get_len(field.val);
    if(!field.IsString()||!length||length>limit)return false;
    const char* text=field.valuestring();
    if(text[0]==' '||text[length-1]==' ')return false;
    for(size_t pos=0;pos<length;pos++)if((unsigned char)text[pos]<32||text[pos]==127)return false;
    return true;
}

bool valid_details(json_const data){
    if(!valid_text(data["title"],300)||!valid_text(data["email"],254))return false;
    string email=data["email"].valuestring();
    size_t at=email.find('@');
    if(!at||at==string::npos||at+1==email.size()||email.find('@',at+1)!=string::npos||email.find(' ')!=string::npos)return false;
    if(data["type"]=="个人")return data["tax_id"]=="";
    if(!(data["type"]=="企业 / 单位")||!valid_text(data["tax_id"],32))return false;
    string tax=data["tax_id"].valuestring();
    return tax.size()>=8&&tax.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ")==string::npos;
}

long long amount_cents(json_const amount){
    if(!valid_text(amount,17))return -1;
    string value=amount.valuestring();
    if(value.size()<4||value[value.size()-3]!='.')return -1;
    value.erase(value.size()-3,1);
    if(value.find_first_not_of("0123456789")!=string::npos)return -1;
    return stoll(value);
}

bool read_invoices(json_doc& ledger){
    FILE* file=fopen(INVOICE_FILE,"rb");
    if(!file){
        if(errno!=ENOENT)return false;
        ledger.doc=yyjson_read("[]",2,0);
    }else{
        ledger.doc=yyjson_read_fp(file,YYJSON_READ_ALLOW_BOM,nullptr,nullptr);
        fclose(file);
    }
    json_const records=ledger;
    if(!records.IsArray())return false;
    for(json_arr_iter iter(records);iter.next();){
        auto row=iter.value();
        if(!valid_text(row["id"],24)||!valid_text(row["userid"],8)||yyjson_get_len(row["userid"].val)!=8
           ||!valid_text(row["created_at"],32)||!valid_details(row)||amount_cents(row["amount_yuan"])<=0
           ||!row["path"].IsString()||strlen(row["path"].valuestring())!=yyjson_get_len(row["path"].val))return false;
    }
    return true;
}

bool save_invoices(json_mut records){
    char temporary[]=INVOICE_FILE ".XXXXXX";
    int fd=mkstemp(temporary);
    if(fd<0)return false;
    FILE* file=fdopen(fd,"wb");
    bool written=file&&records.write_file(file,true,0)&&fputc('\n',file)!=EOF&&fflush(file)==0&&fsync(fd)==0;
    if(file){ if(fclose(file))written=false; }
    else close(fd);
    if(written&&rename(temporary,INVOICE_FILE)==0)return true;
    unlink(temporary);
    return false;
}

long long available_cents(const user_* user){
    __int128 credits=max(0LL,__atomic_load_n(&user->invoice_limit,__ATOMIC_RELAXED));
    __int128 cents=credits/100000;//1e7额度=1元=100分
    return cents>(__int128)LLONG_MAX?LLONG_MAX:(long long)cents;
}

int submit_invoice(user_* user,json_const data){
    static mutex submission_mutex;
    lock_guard<mutex> guard(submission_mutex);
    json_doc ledger;
    if(!read_invoices(ledger))return 500;
    long long available=available_cents(user);
    long long cents=data["amount_cents"].valueint();
    if(cents>available||data["available_cents"].valueint()!=available)return 409;
    long long credits=cents*100000;
    long long expected=__atomic_load_n(&user->invoice_limit,__ATOMIC_RELAXED);
    while(expected>=credits){
        long long prev=__sync_val_compare_and_swap(&user->invoice_limit,expected,expected-credits);
        if(prev==expected)break;
        expected=prev;
    }
    if(expected<credits)return 409;

    char id[25]={},timestamp[32],amount[32];
    mylib_random_string(id,24);
    time_t now=time(nullptr);
    tm local{};
    localtime_r(&now,&local);
    strftime(timestamp,sizeof(timestamp),"%Y-%m-%d %H:%M:%S",&local);
    snprintf(amount,sizeof(amount),"%lld.%02lld",cents/100,cents%100);
    auto row=ledger.make_object();
    row.insert("id",id);
    row.insert("created_at",timestamp);
    row.insert("userid",user->userid);
    row.insert("username",user->name);
    row.insert("amount_yuan",amount);
    for(auto key:{"type","title","tax_id","email","refund_confirmed"})row.insert(key,data[key]);
    row.insert("path","");
    auto records=ledger.clone();
    if(!records.push_front_nocpy(row)||!save_invoices(records)){
        ADD(&user->invoice_limit,credits);
        return 500;
    }
    return 200;
}
}

void invoice_list(http_para* request){
    auto user=getuser(request->get);
    if(!user)return invoice_error(request,401,"请先登录。");
    json_doc ledger;
    if(!read_invoices(ledger))return invoice_error(request,500,"开票记录读取失败，请联系管理员。");
    auto result=ledger.make_object(),rows=ledger.make_array();
    for(json_arr_iter iter{json_const(ledger)};iter.next();){
        auto record=iter.value();
        if(!(record["userid"]==user->userid))continue;
        auto row=ledger.make_object();
        for(auto key:{"id","created_at","amount_yuan","type","title","tax_id","email"})row.insert(key,record[key]);
        row.insert("issued",!(record["path"]==""));
        rows.push_back_nocpy(row);
    }
    result.insert("available_cents",available_cents(user));
    result.insert_nocpy("records",rows);
    http_send_json(request,(string(Hok Hjson)+private_headers).c_str(),result.val);
}

void invoice_apply(http_para* request){
    auto user=getuser(request->get);
    if(!user)return invoice_error(request,401,"请先登录。");
    const char* content_type=strcasestr(request->get,"\r\nContent-Type: application/json");
    if(!content_type||content_type>=request->get+request->n||request->m<=0||request->m>4096)
        return invoice_error(request,400,"申请格式不正确。");
    json_doc doc(request->get+request->n,request->m,0);
    json_const data=doc;
    if(!yyjson_is_int(data["amount_cents"].val)||data["amount_cents"].valueint()<=0||!yyjson_is_int(data["available_cents"].val))
        return invoice_error(request,400,"开票金额至少为 0.01 元。");
    if(!(data["refund_confirmed"]==true))return invoice_error(request,400,"请先确认开票后不予退款。");
    if(!valid_details(data))return invoice_error(request,400,"请检查发票抬头、纳税人识别号及接收邮箱。");
    int status=submit_invoice(user,data);
    if(status==409)return invoice_error(request,409,"可开票金额不足或已变更，请刷新核对开票记录。");
    if(status!=200)return invoice_error(request,500,"开票申请保存失败，请联系管理员。");
    http_send(request,Hok Hjson Hc0,"{\"ok\":true}",0);
}

void invoice_download(http_para* request){
    auto user=getuser(request->get);
    if(!user)return invoice_error(request,401,"请先登录。");
    const char* start=request->get+strlen("GET /api/invoice_download/");
    string id(start,strcspn(start," \r\n"));
    if(id.size()!=24||id.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ")!=string::npos)
        return invoice_error(request,404,"发票不存在。");
    json_doc ledger;
    if(!read_invoices(ledger))return invoice_error(request,500,"开票记录读取失败。");
    string path;
    for(json_arr_iter iter{json_const(ledger)};iter.next();){
        auto row=iter.value();
        if(row["userid"]==user->userid&&row["id"]==id){path=row["path"].valuestring();break;}
    }
    if(path.empty()||path.front()!='/')return invoice_error(request,404,"发票暂不可下载。");
    int fd=open(path.c_str(),O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK);
    struct stat info{};
    if(fd<0||fstat(fd,&info)||!S_ISREG(info.st_mode)||info.st_size<=0){
        if(fd>=0)close(fd);
        return invoice_error(request,404,"发票文件暂不可用，请联系管理员。");
    }
    size_t dot=path.rfind('.');
    string extension=dot==string::npos?"":path.substr(dot);
    if(extension.size()>10||extension.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ",1)!=string::npos)extension.clear();
    string header=string(Hok)+private_headers+"Content-Type: application/octet-stream\r\nContent-Disposition: attachment; filename=\"invoice-"+id+extension+"\"\r\nContent-Length: "+to_string(info.st_size)+"\r\n\r\n";
    http_send(request,nullptr,header.c_str(),header.size());
    off_t offset=0;
    while(offset<info.st_size){
        ssize_t sent=sendfile(request->cl,fd,&offset,info.st_size-offset);
        if(sent<=0&&!(sent<0&&errno==EINTR))break;
    }
    close(fd);
}
