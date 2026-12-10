#ifndef USER_H
#define USER_H
#include"http.h"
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
	char apikey1[28];
	char apikey2[28];
}user_;
typedef enum {APIKEY_NORMAL,APIKEY_OFFICIAL} apikey_type;
void user_init();
user_* getuser(const char* get);
user_* getuser_by_id(const char* id);
user_* getuser_by_apikey(const char* key);
int get_apikey(user_* account,apikey_type type,int rotate,char key[31]);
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
