#ifndef COMPLETIONS2RESPONSES_H
#define COMPLETIONS2RESPONSES_H
#include "cppJSON.h"
#include <string>
//用户completions格式，上游responses格式（responses侧规则参考cc-switch proxy/providers/transform_responses.rs、streaming_responses.rs）
//请求转换：原地改写u，内部状态挂到internal（流式响应转换需要）；model是上游真实模型名（决定是否要推理摘要）
void completions2responses_request(cppJSON& u,void*& internal,const char* model);
//响应转换：resp原地改写为completions格式；SSE时每次传入一行（一行可能变成多个chunk）
void completions2responses_response(std::string& resp,void* internal,bool issse);
//释放internal（调用后internal悬空，不要再使用）
void completions2responses_clean(void* internal);
#endif
