//g++ -O2 -Wall -Wextra code/unused/dbclean2.cpp build/ndb2.o build/mylib.o -o build/dbclean2 -lssl -lcrypto -lcurl -lz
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
    ndb2 log_db=ndb2_init_readonly("/web/res/pri/gpt5log.ndb2");//userid -> reslogs
    char key[48]={0};
    reslogs*p;
    int s=0;
    long long ps=0;
    while((p=(reslogs*)ndb2_next(log_db,key))){
        printf("%s %d\n",key,p->n);
        s+=p->n;
        ps+=sizeof(reslogs)+sizeof(reslog)*p->n;
    }
    printf("%d %lld\n",s,ps);
    return 0;
}