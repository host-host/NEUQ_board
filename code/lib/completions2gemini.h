#ifndef COMPLETIONS2GEMINI_H
#define COMPLETIONS2GEMINI_H
#include "cppJSON.h"
#include <string>
//用户completions格式，上游gemini原生格式（gemini侧规则参考cc-switch proxy/providers/transform_gemini.rs、gemini_schema.rs）
//请求转换：原地改写u，内部状态挂到internal；model是上游真实模型名（决定thinking参数和签名规则）
void completions2gemini_request(cppJSON& u,void*& internal,const char* model);
//响应转换：resp原地改写为completions格式；SSE时每次传入一行，流结束时传入空串（此时输出结束chunk和[DONE]）
void completions2gemini_response(std::string& resp,void* internal,bool issse);
//释放internal（调用后internal悬空，不要再使用）
void completions2gemini_clean(void* internal);
#endif
