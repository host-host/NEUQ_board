#ifndef CLAUDE2COMPLETIONS_H
#define CLAUDE2COMPLETIONS_H
#include "json.h"
#include <string>
void claude2completions_request(json_mut& request,void*& internal,const char* model=nullptr);
void claude2completions_response(std::string& resp,void* internal,bool issse);
#endif
