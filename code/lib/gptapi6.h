#ifndef GPTAPI6_H
#define GPTAPI6_H
#include"http.h"
#include"cppJSON.h"
#include<ctime>
#include<map>
#include<memory>
#include<string>
std::string gpt6_request_model(http_para* a,const cppJSON& request,const std::string& format);
cppJSON my_format(const cppJSON& a,const std::string& format,int k=2);
struct gpt6_ret{
    http_para*a;
    void *internal;
    void(*change_response)(std::string& resp,void* internal,bool issse);
    const char* format;
    cppJSON append;
    long long used_tokens;
    long long input,output,cache,makecache;//总输入（包含缓存读写），总输出，缓存读，缓存写
    long long makecache_1h;//makecache包含makecache_1h
    long long websearch;
    long long fakewant,costcache,costmakecache,costmakecache_1h;//这才是上游真正的cache
    long long start_ns,first_ns,last_ns,end_ns;
    long long upload_bytes;//实际上传的请求体大小（压缩后）
    int curlcode;
    long long httpcode;
    std::string response_id,header,body,bodydelta,info;
    int issse;//0 1no 2yes
    int stable;//0不知道 1正常 2~999用户请求有问题 >=1000上游炸了
    unsigned char finish_reason;//0无，1 stop，2 length，3 tool_calls，4 content_filter，5 other
    bool send,hasmakecache,isauto;
    int headsend,headsend_interval;//headsend：0不启用 1启用但没发头 2已发头；interval单位秒
    long long alive_ns;//上次keep-alive时间
    std::string ca;
};
void gpt6_flush(gpt6_ret* ans);
long long gpt6_now_ns();
gpt6_ret gpt6_work3(http_para* a,const char*message,const char*model,cppJSON conf,const char*format,bool send_before_first=true,long long fakewant=0,bool hasmakecache=0,bool isauto=false,int headsend=0,int headsend_interval=0);
#endif
