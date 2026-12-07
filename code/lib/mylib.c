#include "mylib.h"

#include <openssl/sha.h>
#include <openssl/rand.h>
#include <string.h>
#include <unistd.h>

size_t mylib_random_string(char* out,size_t n){
    static const char chars[]="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
    unsigned char tmp[256];
    for(size_t l=0;l<n;) {
        if(RAND_bytes(tmp,sizeof(tmp))!=1)return l;
        for(size_t i=0;i<256&&l<n;i++)if(tmp[i]<248)out[l++]=chars[tmp[i]%62];
    }
    return n;
}
void mylib_sha256(const void* data,size_t n,char out[44]){
    static const char chars[]="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    unsigned char c[SHA256_DIGEST_LENGTH];
    SHA256(data,n,c);
    size_t s=0,bits=0,l=0;
    for(size_t i=0;i<SHA256_DIGEST_LENGTH;i++){
        s=s<<8|c[i];
        bits+=8;
        while(bits>=6)out[l++]=chars[s>>(bits-=6)&63];
    }
    out[l++]=chars[(s<<(6-bits))&63];
    out[l]=0;
}
void mylib_myhash(const char* s,size_t n,char* out,size_t outlen){
    static const char chars[]="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    if(outlen<=0)return;
    unsigned long long h=1469598103934665603ULL,x=0;
    for(size_t i=0;i<n;i++){
        h^=(unsigned char)s[i];
        h*=1099511628211ULL;
    }
    int bits=0;
    for(int i=0;i<outlen-1;i++){
        if(bits<6){
            x=(h+=0x9e3779b97f4a7c15ULL);
            x^=x>>30;
            x*=0xbf58476d1ce4e5b9ULL;
            x^=x>>27;
            x*=0x94d049bb133111ebULL;
            x^=x>>31;
            bits=64;
        }
        out[i]=chars[x&63];
        x>>=6;
        bits-=6;
    }
    out[outlen-1]=0;
}
size_t utf8_substr(const char *c,size_t n) {
    if(strlen(c)<=n)return strlen(c);
    while(n&&(c[n]&0xC0)==0x80)n--;
    return n;
}
