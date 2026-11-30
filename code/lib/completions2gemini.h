#ifndef COMPLETIONS2GEMINI_H
#define COMPLETIONS2GEMINI_H
#include "cppJSON.h"
#include <string>
void completions2gemini_request(cppJSON& u,void*& internal,const char* model);
void completions2gemini_response(std::string& resp,void* internal,bool issse);//resp=="" 表结束，之后不能再调用
#endif
