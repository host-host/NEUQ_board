#ifndef USER_H
#define USER_H
#include"http.h"
#include"ndb2.h"
#ifdef __cplusplus
extern "C"{
#endif

typedef struct {
	char name[24],pwd[24],cookie_rand[8];
	int admin,time;
	char email[80],phone[20];
	char gptapikey[20];//弃用
	char userid[10];
	long long token_limit,token_used;
	char apikey1[28];//弃用
	char apikey2[28];//弃用
	long long invoice_limit;//可开票金额，单位同token_limit(1e7=1元)
}user_;
typedef struct {
	char userid[8];
	char name[256];
	long long token_all,useage_all;
	long long token_today,useage_today;
	long long calls_all,calls_today;
	long long time;//最后一次更新用量时间戳
	long long limit;
}apikey_info;
extern ndb2 apikey_db;
void user_init();
user_* getuser(const char* get);
user_* getuser_by_id(const char* id);
user_* getuser_by_apikey(const char* key);
void create_apikey(user_* account,const char* name,char key[31]);
void apikey_adduseage(const char* key,long long tokens,long long useage);
void login(http_para* ssl);
void reg(http_para* ssl);
void logout(http_para *ssl);
void apiuser(http_para* ssl);
void uploads_file(http_para* ssl);
void download_file(http_para* ssl);
void change_password(http_para* ssl);

#ifdef __cplusplus
}
#endif
#endif
