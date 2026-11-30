#ifndef RESPONSES2COMPLETIONS_H
#define RESPONSES2COMPLETIONS_H
#include "cppJSON.h"
#include <string>
//用户responses格式，上游completions格式（映射规则参考cc-switch proxy/providers/transform_codex_chat.rs、streaming_codex_chat.rs）
//请求转换：原地改写u，内部状态挂到internal（工具名还原、流式响应转换需要）；model是上游真实模型名（决定max_tokens字段名、reasoning_effort等）
void responses2completions_request(cppJSON& u,void*& internal,const char* model);
//响应转换：resp原地改写为responses格式；SSE时每次传入一行（一行可能变成多个事件），流结束时传入空串（此时补发结束事件）
void responses2completions_response(std::string& resp,void* internal,bool issse);
//释放internal（调用后internal悬空，不要再使用）
void responses2completions_clean(void* internal);
#endif
