#ifndef COMPLETIONS2CLAUDE_H
#define COMPLETIONS2CLAUDE_H
#include "cppJSON.h"
#include <string>
void completions2claude_request(cppJSON& u,void*& internal);
void completions2claude_response(std::string& resp,void* internal,bool issse);//resp=="" 表结束，之后不能再调用
#endif
