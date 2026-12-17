#include "lib/http.h"
#include "lib/json.h"
#include "lib/ndb2.h"
#include <curl/curl.h>
#include <algorithm>
#include <zlib.h>
#include <unistd.h>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <vector>
using namespace std;

static constexpr size_t max_body=256*1024*1024;

enum class nit_result{ok,invalid,miss,unavailable};

static bool valid_key(json_mut key){
    return key.IsString()&&yyjson_mut_get_len(key.val)==43&&
        strspn(key.valuestring(),"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_")==43;
}

struct nit_store{
    static constexpr int ttl=30*60;
    shared_mutex guard;
    ndb2 current=nullptr,previous=nullptr;
    string path,backup;
    long long started=0;
    ~nit_store(){
        ndb2_free(current);
        ndb2_free(previous);
    }
    bool init(const string& directory){
        error_code error;
        filesystem::create_directories(directory,error);
        if(error)return false;
        path=directory+"/nit_cache1.ndb2";
        backup=directory+"/nit_cache2.ndb2";
        previous=ndb2_init(backup.c_str());
        return previous&&rotate(time(nullptr));
    }
    bool rotate(long long now){
        if(current&&now-started<ttl)return true;
        if(current){
            if(rename(path.c_str(),backup.c_str()))return false;
            ndb2_free(previous);
            previous=current;
        }
        current=ndb2_init(path.c_str());
        if(!current)return false;
        auto stamp=(long long*)ndb2_got(current,"started",sizeof(long long));
        if(!stamp){
            ndb2_free(current);
            current=nullptr;
            return false;
        }
        if(!*stamp)*stamp=now;
        started=*stamp;
        return true;
    }
    nit_result put(const char* key,string_view value){
        unique_lock lock(guard);
        long long now=time(nullptr);
        if(!rotate(now))return nit_result::unavailable;
        auto entry=(long long*)ndb2_got(current,key,0);
        if(!entry)entry=(long long*)ndb2_got(current,key,sizeof(long long)+value.size());
        if(!entry)return nit_result::unavailable;
        if((size_t)ndb2_gotmaxlen(entry)!=sizeof(*entry)+value.size())return nit_result::invalid;
        if(!*entry)memcpy(entry+1,value.data(),value.size());
        else if(memcmp(entry+1,value.data(),value.size()))return nit_result::invalid;
        *entry=max(*entry,now+ttl);
        return nit_result::ok;
    }
    nit_result restore(json_mut node,size_t& remaining){
        if(!valid_key(node))return nit_result::ok;
        shared_lock lock(guard);
        long long now=time(nullptr);
        for(ndb2 db:{current,previous}){
            if(!db)continue;
            auto entry=(long long*)ndb2_got(db,node.valuestring(),0);
            if(!entry||*entry<=now)continue;
            size_t len=ndb2_gotmaxlen(entry)-sizeof(*entry);
            if(len>remaining)return nit_result::invalid;
            remaining-=len;
            auto json=yyjson_mut_rawncpy(node.f->mdoc,(const char*)(entry+1),len);
            return json_mut_replace(node.val,json)?nit_result::ok:nit_result::unavailable;
        }
        return nit_result::miss;
    }
};
static nit_store received_json;

static nit_result nit_decode(json_mut request,size_t remaining){
    json_mut mappings=request["nit_cache"];
    if(!request.IsObject()||(mappings&&!mappings.IsObject()))return nit_result::invalid;
    for(json_obj_iter items(mappings);items.next();){
        if(!valid_key(items.key()))return nit_result::invalid;
        size_t len=0;
        unique_ptr<char,decltype(&free)> data(items.value().stringify(WRITEFLAG,&len),free);
        if(!data||len>100*1024*1024)return nit_result::invalid;
        auto status=received_json.put(items.key().valuestring(),string_view(data.get(),len));
        if(status!=nit_result::ok)return status;
    }
    request.erase("nit_cache");
    for(const char* field:{"messages","input","contents"}){
        for(json_arr_iter items(request[field]);items.next();){
            auto status=received_json.restore(items.value(),remaining);
            if(status!=nit_result::ok)return status;
        }
    }
    return received_json.restore(request["tools"],remaining);
}

static bool gunzip(const char* data,size_t len,string& result){
    z_stream stream{};
    stream.next_in=(Bytef*)data;
    stream.avail_in=len;
    if(inflateInit2(&stream,MAX_WBITS+16)!=Z_OK)return false;
    int status;
    do{
        char buf[65536];
        stream.next_out=(Bytef*)buf;
        stream.avail_out=sizeof(buf);
        status=inflate(&stream,Z_NO_FLUSH);
        size_t bytes=sizeof(buf)-stream.avail_out;
        if(bytes>max_body-result.size())break;
        result.append(buf,bytes);
    }while(status==Z_OK);
    bool ok=status==Z_STREAM_END&&!stream.avail_in&&stream.total_out==result.size();
    inflateEnd(&stream);
    return ok;
}

static bool write_all(int fd,const char* ptr,size_t n){
    while(n){
        ssize_t sent=write(fd,ptr,n);
        if(sent<=0)return false;
        ptr+=sent;
        n-=sent;
    }
    return true;
}

struct relay{
    int fd;
    CURL* curl;
    unique_ptr<char,decltype(&free)>& body;
    size_t len,offset=0;
    bool sent=false,chunked=false;
    vector<string> headers{};
};

static size_t read_body(char* data,size_t size,size_t count,void* user){
    auto& upload=*(relay*)user;
    size_t bytes=min(size*count,upload.len-upload.offset);
    if(!bytes)return 0;
    memcpy(data,upload.body.get()+upload.offset,bytes);
    upload.offset+=bytes;
    if(upload.offset==upload.len)upload.body.reset();
    return bytes;
}

static size_t send_header(char* data,size_t size,size_t count,void* user){
    auto& r=*(relay*)user;
    size_t n=size*count;
    if(r.sent)return n;
    if(n!=2||memcmp(data,"\r\n",2)){
        if(n>=5&&!memcmp(data,"HTTP/",5))r.headers.clear();
        else r.headers.emplace_back(data,n);
        return n;
    }
    long status=0;
    curl_easy_getinfo(r.curl,CURLINFO_RESPONSE_CODE,&status);
    if(status<200)return n;
    vector<string> skip={"Connection:","Keep-Alive:","Proxy-Connection:","Proxy-Authenticate:","Proxy-Authorization:",
                         "TE:","Trailer:","Transfer-Encoding:","Upgrade:","Content-Length:","Content-Encoding:","X-Nit-Cache:"};
    for(string& line:r.headers){
        if(strncasecmp(line.c_str(),"Connection:",11))continue;
        char* state=nullptr;
        for(char* token=strtok_r(line.data()+11,", \t\r\n",&state);token;token=strtok_r(nullptr,", \t\r\n",&state))
            skip.emplace_back(string(token)+":");
    }
    string head="HTTP/1.1 "+to_string(status)+" \r\n";
    bool buffering=false;
    for(const string& line:r.headers){
        if(any_of(skip.begin(),skip.end(),[&](const string& key){return !strncasecmp(line.c_str(),key.c_str(),key.size());}))continue;
        if(!strncasecmp(line.c_str(),"X-Accel-Buffering:",18))buffering=true;
        head+=line;
    }
    if(!buffering)head+="X-Accel-Buffering: no\r\n";
    head+=Hclo "X-Nit-Cache: stored\r\n";
    r.chunked=status!=204&&status!=304;
    if(r.chunked)head+="Transfer-Encoding: chunked\r\n";
    head+="\r\n";
    r.sent=true;
    return write_all(r.fd,head.data(),head.size())?n:0;
}

static size_t send_body(char* data,size_t size,size_t count,void* user){
    auto& r=*(relay*)user;
    size_t bytes=size*count;
    if(!r.chunked||!bytes)return 0;
    char prefix[32];
    int len=snprintf(prefix,sizeof(prefix),"%zx\r\n",bytes);
    return write_all(r.fd,prefix,len)&&write_all(r.fd,data,bytes)&&write_all(r.fd,"\r\n",2)?bytes:0;
}

static void forward_request(http_para* a){
    string head(a->get,a->n);
    size_t end=head.find(' ',6),slash=head.find('/',6);
    if(end==string::npos||slash==6||slash>=end)return http_send(a,H400 Hjson,"{\"error\":\"invalid path\"}",0);
    string url="https://"+head.substr(6,end-6);
    string encoding;
    curl_slist* headers=curl_slist_append(nullptr,"Content-Type: application/json");
    for(size_t pos=head.find("\r\n")+2;pos<head.size()-2;){
        size_t next=head.find("\r\n",pos);
        string line=head.substr(pos,next-pos);
        pos=next+2;
        size_t colon=line.find(':');
        if(colon==string::npos)continue;
        string key=line.substr(0,colon);
        if(!strcasecmp(key.c_str(),"Content-Encoding")){
            encoding=line.substr(colon+1);
            encoding.erase(0,encoding.find_first_not_of(" \t"));
            encoding.erase(encoding.find_last_not_of(" \t")+1);
        }
        for(const char* allowed:{"Authorization","x-api-key","x-goog-api-key","anthropic-version","anthropic-beta","Accept"})
            if(!strcasecmp(key.c_str(),allowed))headers=curl_slist_append(headers,line.c_str());
    }
    unique_ptr<curl_slist,decltype(&curl_slist_free_all)> cleanup(headers,curl_slist_free_all);
    string unpacked;
    const char* data=a->get+a->n;
    size_t len=a->m;
    if(!encoding.empty()&&strcasecmp(encoding.c_str(),"identity")){
        if(strcasecmp(encoding.c_str(),"gzip")||!gunzip(data,len,unpacked))
            return http_send(a,H400 Hjson,"{\"error\":\"invalid encoding\"}",0);
        data=unpacked.data();
        len=unpacked.size();
    }
    json_doc doc(data,len);
    json_mut request=doc.clone();
    string().swap(unpacked);
    free(a->get);
    a->get=nullptr;
    switch(nit_decode(request,max_body)){
        case nit_result::invalid:return http_send(a,H400 Hjson,"{\"error\":\"invalid nit_cache request\"}",0);
        case nit_result::miss:return http_send(a,H409 Hjson "X-Nit-Cache: miss\r\n","{\"error\":\"nit_cache miss\"}",0);
        case nit_result::unavailable:return http_send(a,H503 Hjson,"{\"error\":\"cache unavailable\"}",0);
        case nit_result::ok:break;
    }
    unique_ptr<char,decltype(&free)> body(request.stringify(WRITEFLAG,&len),free);
    doc.clear();
    if(!body||len>max_body)return http_send(a,H400 Hjson,"{\"error\":\"invalid body size\"}",0);
    CURL* curl=curl_easy_init();
    if(!curl)return http_send(a,H502 Hjson,"{\"error\":\"curl init failed\"}",0);
    relay r{a->cl,curl,body,len};
    curl_easy_setopt(curl,CURLOPT_URL,url.c_str());
    curl_easy_setopt(curl,CURLOPT_PATH_AS_IS,1L);
    curl_easy_setopt(curl,CURLOPT_HTTPHEADER,headers);
    curl_easy_setopt(curl,CURLOPT_POST,1L);
    curl_easy_setopt(curl,CURLOPT_POSTFIELDSIZE_LARGE,(curl_off_t)len);
    curl_easy_setopt(curl,CURLOPT_READFUNCTION,read_body);
    curl_easy_setopt(curl,CURLOPT_READDATA,&r);
    curl_easy_setopt(curl,CURLOPT_ACCEPT_ENCODING,"gzip");
    curl_easy_setopt(curl,CURLOPT_SUPPRESS_CONNECT_HEADERS,1L);
    curl_easy_setopt(curl,CURLOPT_HEADERFUNCTION,send_header);
    curl_easy_setopt(curl,CURLOPT_HEADERDATA,&r);
    curl_easy_setopt(curl,CURLOPT_WRITEFUNCTION,send_body);
    curl_easy_setopt(curl,CURLOPT_WRITEDATA,&r);
    curl_easy_setopt(curl,CURLOPT_NOSIGNAL,1L);
    curl_easy_setopt(curl,CURLOPT_CONNECTTIMEOUT,60L);
    curl_easy_setopt(curl,CURLOPT_TIMEOUT,3600L);
    CURLcode result=curl_easy_perform(curl);
    curl_easy_cleanup(curl);
    if(!r.sent)http_send(a,H502 Hjson,"{\"error\":\"upstream unavailable\"}",0);
    else if(r.chunked&&result==CURLE_OK)write_all(a->cl,"0\r\n\r\n",5);
}

int main(int argc,char** argv){
    if(argc!=2||!*argv[1]){
        fprintf(stderr,"Usage: %s <cache directory>\n",argv[0]);
        return 1;
    }
    if(!received_json.init(argv[1])){
        fprintf(stderr,"Cannot open nit_cache in %s\n",argv[1]);
        return 1;
    }
    if(curl_global_init(CURL_GLOBAL_DEFAULT))return 1;
    http server;
    http_init(&server);
    http_add(&server,"POST /",forward_request);
    http_add(&server,"",[](http_para* a){http_send(a,H405 Htxt,"POST only",0);});
    return http_start(&server,INADDR_LOOPBACK,1003);
}
