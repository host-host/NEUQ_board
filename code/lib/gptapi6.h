#ifndef GPTAPI6_H
#define GPTAPI6_H
#include"http.h"
#include"json.h"
#include<ctime>
#include<map>
#include<memory>
#include<string>
void gptapi6_init();
std::string gpt6_request_model(http_para* a,json_const request,const std::string& format);
json_mut my_format(json_doc& doc,json_mut a,const std::string& format,int k=2);
struct gpt6_req{
    json_const conf;//["provider"][provider]
    json_const message;
    http_para* a=0;//0就是没有下游
    const char *model;//请求的模型
    const char* format;
    bool send_before_first=true;
    long long fakewant=0;//匹配到的最长
    bool hasmakecache=false;
    bool isauto=false;
    int headsend=0,headsend_interval=0;//headsend：0不启用 1启用但没发头 2已发头；interval单位秒
};
struct gpt6_ret{
    gpt6_req req;
    void *internal;
    void(*change_response)(std::string& resp,void* internal,bool issse);
    json_mut append=req.conf.f->make_array();
    long long used_tokens;
    long long input,output,cache,makecache;//总输入（包含缓存读写），总输出，缓存读，缓存写
    long long makecache_1h;//makecache包含makecache_1h
    long long websearch;
    long long costcache,costmakecache,costmakecache_1h;//这才是上游真正的cache
    double upstream_cost_usd=0;
    long long start_ns,first_ns,last_ns,end_ns;
    long long upload_bytes;//实际上传的请求体大小（压缩后）
    int curlcode;
    long long httpcode;
    std::string response_id,header,body,bodydelta,info;
    int issse;//0 1no 2yes
    int stable;//0不知道 1正常 2~999用户请求有问题 >=1000上游炸了
    unsigned char finish_reason;//0无，1 stop，2 length，3 tool_calls，4 content_filter，5 other
    bool send;
    long long alive_ns;//上次keep-alive时间
    std::string ca;
};
void gpt6_flush(gpt6_ret* ans);
long long gpt6_now_ns();
gpt6_ret gpt6_work3(const gpt6_req& req);
#endif
