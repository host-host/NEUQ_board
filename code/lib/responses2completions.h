#ifndef RESPONSES2COMPLETIONS_H
#define RESPONSES2COMPLETIONS_H
#include "json.h"
#include <string>
void responses2completions_request(json_mut& u,void*& internal,const char* model);
void responses2completions_response(std::string& resp,void* internal,bool issse);//resp=="" 表结束，之后不能再调用
#endif
