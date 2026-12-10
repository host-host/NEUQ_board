/*
cd /web/NEUQ_board
g++ -O2 -Wall -Wextra code/unused/dbclean.cpp build/ndb2.o build/mylib.o -o build/dbclean -lssl -lcrypto -lcurl -lz
curl http://127.0.0.1:1001/api/stop
sleep 3
ps aux | grep 1001


./build/dbclean
sudo nohup ./build/1001 &
*/
#include "../lib/ndb2.h"
#include "../lib/mylib.h"
#include "../lib/cppJSON.h"
#include "../lib/gptapi5.h"
#include "../lib/gptapi6.h"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <string>
#include <unistd.h>
#include <vector>
#include<map>
#include<iostream>
using namespace std;
#define ll long long
int main(){
    ndb2 content_db=ndb2_init_freespace("/web/res/pri/gpt5content.ndb2");//
    // ndb2 content_db2=ndb2_init("/web/res/pri/gpt5content2.ndb2");
    // char key[48]={0};
    // content *p;
    // long long ns=0;
    // map<string,long long>mp;
    // while((p=(content*)ndb2_next(content_db,key))){
    //     long long n=ndb2_gotmaxlen(p);
    //     n=strlen(p->content)+1+sizeof(content);
    //     ns+=n;
    //     // mp[(string)((((content*)p)->ownername))]+=n;
    //     void*q=ndb2_got(content_db2,key,n);
    //     if(!q){
    //         printf("!!!\n");
    //         return 0;
    //     }
    //     memcpy(q,p,n);
    // }
    // for(auto i:mp)printf("%s %lf\n",i.first.c_str(),(double)i.second/1e9);
    // printf("ok %lld\n",ns);
    return 0;
}