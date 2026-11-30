#ifndef COMPLETIONS2RESPONSES_H
#define COMPLETIONS2RESPONSES_H
#include "cppJSON.h"
#include <string>
void completions2responses_request(cppJSON& u,void*& internal,const char* model);
void completions2responses_response(std::string& resp,void* internal,bool issse);//resp=="" 表结束，之后不能再调用
#endif
