#include "claude2completions.h"
#include "completions_common.h"
#include <map>
using namespace std;

namespace {
struct ToolCall{
    string id,name,args;
    int block=-1;
};
struct State{
    string id="msg_chat",model,finish,block_type;
    bool started=false,done=false,error_event=false;
    int next_block=0,current=-1;
    long long last_call=0;
    long long input=0,output=0,cached=0,created=0,reasoning=0;
    completions::think_state thinking;
    map<long long,ToolCall> calls;
};

void add_system(string& system,string text){
    if(completions::starts(text,"x-anthropic-billing-header:")){
        size_t pos=text.find_first_of("\r\n");
        if(pos==string::npos)return;
        for(int lines=0;lines<2&&pos<text.size();lines++){
            if(text[pos]=='\r')pos++;
            if(pos<text.size()&&text[pos]=='\n')pos++;
        }
        text.erase(0,pos);
    }
    if(text.empty())return;
    if(!system.empty())system+='\n';
    system+=text;
}

bool add_image(json_mut parts,json_mut source){
    string url=source["url"].valuestring();
    if(source["type"]=="base64"&&*source["data"].valuestring()){
        string mime=source["media_type"].valuestring();
        url="data:"+(mime.empty()?"image/png":mime)+";base64,"+source["data"].valuestring();
    }
    if(url.empty())return false;
    json_mut image=parts.f->parse(R"({"type":"image_url","image_url":{}})");
    image["image_url"].put("url",url);
    return parts.push_back_nocpy(image);
}

void add_text(json_mut parts,const string& text){
    json_mut part=parts.f->parse(R"({"type":"text"})");
    part.put("text",text);
    parts.push_back_nocpy(part);
}

void tool_result(json_mut messages,json_mut media,json_mut block){
    json_doc& doc=*messages.f;
    json_mut result=doc.parse(R"({"role":"tool"})"),content=block["content"];
    string id=block["tool_use_id"].valuestring();
    result.put("tool_call_id",id);
    string text;
    if(content.IsArray()){
        json_mut images=doc.make_array();
        for(json_arr_iter parts(content);parts.next();){
            json_mut part=parts.value();
            if(part["type"]=="image"&&add_image(images,part["source"]))continue;
            if(!text.empty())text+='\n';
            text+=part["text"].IsString()?part["text"].valuestring():part.stringify_string();
        }
        if(images.size()){
            add_text(media,"[tool result media: "+id+"]");
            while(images.size())media.push_back_nocpy(images.pop_front());
            if(!text.empty())text+='\n';
            text+="[tool result media moved to the following user message]";
        }
    }else if(content.IsString())text=content.valuestring();
    else if(content&&!content.IsNull())text=content.stringify_string();
    result.put("content",text);
    messages.push_back_nocpy(result);
}

void add_message(json_mut messages,json_mut source,bool replay){
    json_doc& doc=*messages.f;
    json_mut content=source["content"],message=doc.make_object();
    bool assistant=source["role"]=="assistant";
    message.put("role",assistant?"assistant":"user");
    if(content.IsString()){
        message.put("content",content);
        messages.push_back_nocpy(message);
        return;
    }
    json_mut parts=doc.make_array(),calls=doc.make_array(),media=doc.make_array();
    string reasoning;
    for(json_arr_iter blocks(content);blocks.next();){
        json_mut block=blocks.value(),type=block["type"];
        if(type=="text"&&block["text"].IsString())add_text(parts,block["text"].valuestring());
        else if(type=="image")add_image(parts,block["source"]);
        else if(type=="tool_result")tool_result(messages,media,block);
        else if(type=="tool_use"&&*block["name"].valuestring()){
            json_mut call=doc.parse(R"({"type":"function","function":{}})");
            call.put("id",block["id"].valuestring());
            call["function"].put("name",block["name"]);
            call["function"].put("arguments",block["input"].IsObject()?block["input"].stringify_string():"{}");
            calls.push_back_nocpy(call);
        }else if(replay&&type=="thinking"&&*block["thinking"].valuestring()){
            if(!reasoning.empty())reasoning+='\n';
            reasoning+=block["thinking"].valuestring();
        }
    }
    if(media.size()){
        json_mut user=doc.parse(R"({"role":"user"})");
        user.put_nocpy("content",media);
        messages.push_back_nocpy(user);
    }
    if(!parts.size()&&!calls.size())return;
    if(!parts.size())message.put_nocpy("content",doc.make_null());
    else if(parts.size()==1&&parts[(size_t)0]["text"].IsString())message.put("content",parts[(size_t)0]["text"]);
    else message.put_nocpy("content",parts);
    if(calls.size()){
        message.put_nocpy("tool_calls",calls);
        if(assistant&&replay)message.put("reasoning_content",reasoning.empty()?"tool call":reasoning);
    }
    messages.push_back_nocpy(message);
}

void clean_schema(json_mut schema){
    if(schema["format"]=="uri")schema.erase("format");
    for(json_obj_iter properties(schema["properties"]);properties.next();)clean_schema(properties.value());
    if(schema["items"].IsObject())clean_schema(schema["items"]);
}

void add_tools(json_mut result,json_mut request){
    json_doc& doc=*request.f;
    json_mut tools=doc.make_array();
    for(json_arr_iter entries(request["tools"]);entries.next();){
        json_mut tool=entries.value();
        if(tool["type"]=="BatchTool"||!*tool["name"].valuestring())continue;
        json_mut spec=doc.parse(R"({"type":"function","function":{}})"),fn=spec["function"];
        fn.put("name",tool["name"]);
        if(tool["description"].IsString())fn.put("description",tool["description"]);
        if(tool["strict"].IsBool())fn.put("strict",tool["strict"]);
        json_mut schema=tool["input_schema"].IsObject()?tool["input_schema"].clone():doc.make_object();
        if(!schema.has("type"))schema.put("type","object");
        if(!schema.has("properties"))schema.put_nocpy("properties",doc.make_object());
        clean_schema(schema);
        fn.put_nocpy("parameters",schema);
        tools.push_back_nocpy(spec);
    }
    if(!tools.size())return;
    result.put_nocpy("tools",tools);
    json_mut choice=request["tool_choice"],type=choice.IsString()?choice:choice["type"];
    if(type=="any"||type=="required")result.put("tool_choice","required");
    else if(type=="auto"||type=="none")result.put("tool_choice",type);
    else if(type=="tool"&&*choice["name"].valuestring()){
        json_mut selected=doc.parse(R"({"type":"function","function":{}})");
        selected["function"].put("name",choice["name"]);
        result.put_nocpy("tool_choice",selected);
    }
    if(choice["disable_parallel_tool_use"].IsBool())result.put("parallel_tool_calls",choice["disable_parallel_tool_use"]==false);
}

string reasoning_effort(json_mut request,const string& model){
    if(!completions::supports_effort(model))return {};
    json_mut thinking=request["thinking"],budget=thinking["budget_tokens"];
    string mode=thinking["type"].valuestring(),effort=request["output_config"]["effort"].valuestring();
    if(!effort.empty()){
        if(effort!="low"&&effort!="medium"&&effort!="high"&&effort!="xhigh"&&effort!="max")return {};
        if(mode=="disabled"||mode.empty())effort="low";
        if(effort=="max"){
            size_t suffix=model.find('-',4);
            string variant=suffix==string::npos?"":model.substr(suffix+1);
            bool recent=completions::starts(model,"gpt-")&&(model[4]>'5'||(completions::starts(model,"gpt-5.")&&atoi(model.c_str()+6)>=6));
            if(!recent||(!variant.empty()&&variant!="sol"&&variant!="terra"&&variant!="luna"&&variant!="astra"))effort="xhigh";
        }
    }else if(mode=="adaptive")effort="xhigh";
    else if(mode=="enabled")effort=!budget.IsNumber()||budget.valueint()>=16000?"high":budget.valueint()>=4000?"medium":"low";
    else return {};
    if(model=="gpt-5-pro"||completions::starts(model,"gpt-5-pro-"))return "high";
    if(completions::starts(model,"gpt-")&&model.find("-pro")!=string::npos&&effort=="low")return "medium";
    return effort;
}
}

void claude2completions_request(json_mut& request,void*& internal,const char* model){
    State* state=new State();
    internal=state;
    state->model=model&&*model?model:request["model"].valuestring();
    string target=completions::lower(state->model);
    bool replay=target.find("deepseek")!=string::npos||target.find("mimo")!=string::npos||target.find("kimi")!=string::npos;
    json_doc& doc=*request.f;
    json_mut result=doc.make_object(),messages=doc.make_array();
    result.put("model",state->model);
    string system;
    add_system(system,request["system"].valuestring());
    for(json_arr_iter parts(request["system"]);parts.next();)add_system(system,parts.value()["text"].valuestring());
    if(!system.empty()){
        json_mut message=doc.parse(R"({"role":"system"})");
        message.put("content",system);
        messages.push_back_nocpy(message);
    }
    for(json_arr_iter entries(request["messages"]);entries.next();)add_message(messages,entries.value(),replay);
    result.put_nocpy("messages",messages);
    for(const char* key:{"temperature","top_p","stream"})if(request[key]&&!request[key].IsNull())result.put(key,request[key]);
    if(request["max_tokens"].IsNumber())result.put(completions::o_series(target)?"max_completion_tokens":"max_tokens",request["max_tokens"]);
    if(request["stop_sequences"].size())result.put("stop",request["stop_sequences"]);
    string effort=reasoning_effort(request,target);
    if(!effort.empty())result.put("reasoning_effort",effort);
    add_tools(result,request);
    request.replace_nocpy(result);
}

namespace {
void read_usage(State& state,json_mut usage){
    if(!usage.IsObject())return;
    auto count=[](initializer_list<json_mut> fields){
        for(json_mut field:fields)if(field.IsNumber()&&field.valueint()>0)return field.valueint();
        return 0LL;
    };
    json_mut prompt=usage["prompt_tokens_details"],input=usage["input_tokens_details"];
    state.input=max(state.input,count({usage["prompt_tokens"],usage["input_tokens"]}));
    state.output=max(state.output,count({usage["completion_tokens"],usage["output_tokens"]}));
    state.cached=max(state.cached,count({usage["cache_read_input_tokens"],prompt["cached_tokens"],input["cached_tokens"],usage["prompt_cache_hit_tokens"]}));
    state.created=max(state.created,count({usage["cache_creation_input_tokens"],prompt["cache_write_tokens"],input["cache_write_tokens"]}));
    state.reasoning=max(state.reasoning,count({usage["completion_tokens_details"]["reasoning_tokens"]}));
}

json_mut make_usage(json_doc& doc,const State& state){
    json_mut usage=doc.make_object();
    usage.put("input_tokens",max(0LL,state.input-state.cached-state.created));
    usage.put("output_tokens",state.output);
    if(state.cached)usage.put("cache_read_input_tokens",state.cached);
    if(state.created)usage.put("cache_creation_input_tokens",state.created);
    if(state.reasoning){
        json_mut details=doc.make_object();
        details.put("thinking_tokens",state.reasoning);
        usage.put_nocpy("output_tokens_details",details);
    }
    return usage;
}

const char* stop_reason(const State& state){
    if(state.finish=="length")return "max_tokens";
    if(state.finish=="content_filter")return "refusal";
    if(state.finish=="tool_calls"||state.finish=="function_call"||!state.calls.empty())return "tool_use";
    return "end_turn";
}

json_mut make_message(json_doc& doc,const State& state){
    json_mut message=doc.parse(R"({"type":"message","role":"assistant","content":[],"stop_reason":null,"stop_sequence":null})");
    message.put("id",state.id);
    message.put("model",state.model);
    message.put_nocpy("usage",make_usage(doc,state));
    return message;
}

struct Response{
    State& state;
    string& out;
    bool stream;
    json_doc doc;
    json_mut message{nullptr,&doc};

    void emit(json_mut event){
        out+="event: ";
        out+=event["type"].valuestring();
        out+="\ndata: "+event.stringify_string()+"\n\n";
    }
    void fail(const string& text,const string& type="api_error"){
        json_mut event=doc.parse(R"({"type":"error","error":{}})");
        event["error"].put("type",type);
        event["error"].put("message",text);
        if(stream)emit(event);
        else out=event.stringify_string();
        state.done=true;
    }
    void upstream_error(json_mut body){
        json_mut error=body["error"]&&!body["error"].IsNull()?body["error"]:body;
        string type=error["type"].valuestring();
        if(type.empty()||type=="error")type="api_error";
        for(json_mut field:{error["message"],error["detail"],error["base_resp"]["status_msg"],error}){
            if(*field.valuestring())return fail(field.valuestring(),type);
        }
        fail(error.stringify_string(),type);
    }
    void start(json_mut body){
        if(state.started)return;
        if(*body["id"].valuestring())state.id=body["id"].valuestring();
        if(*body["model"].valuestring())state.model=body["model"].valuestring();
        message=make_message(doc,state);
        if(stream){
            json_mut event=doc.parse(R"({"type":"message_start"})");
            event.put_nocpy("message",message);
            emit(event);
        }
        state.started=true;
    }
    int begin_block(json_mut block){
        int index=state.next_block++;
        if(!stream)message["content"].push_back_nocpy(block);
        else{
            json_mut event=doc.parse(R"({"type":"content_block_start"})");
            event.put("index",index);
            event.put_nocpy("content_block",block);
            emit(event);
        }
        return index;
    }
    void delta(int index,const char* type,const char* field,const string& value){
        json_mut event=doc.parse(R"({"type":"content_block_delta","delta":{}})");
        event.put("index",index);
        event["delta"].put("type",type);
        event["delta"].put(field,value);
        emit(event);
    }
    void stop_block(int index){
        json_mut event=doc.parse(R"({"type":"content_block_stop"})");
        event.put("index",index);
        emit(event);
    }
    void close_text(){
        if(state.current<0)return;
        stop_block(state.current);
        state.current=-1;
    }
    void text(const string& value,bool thinking=false){
        if(value.empty())return;
        const char* field=thinking?"thinking":"text";
        if(!stream||state.current<0||state.block_type!=field){
            close_text();
            json_mut block=doc.make_object();
            block.put("type",field);
            block.put(field,stream?"":value);
            int index=begin_block(block);
            if(!stream)return;
            state.current=index;
            state.block_type=field;
        }
        delta(state.current,thinking?"thinking_delta":"text_delta",field,value);
    }
    void flush_text(){
        string thinking,answer;
        completions::think_flush(&state.thinking,thinking,answer);
        text(thinking,true);
        text(answer);
        close_text();
    }
    void content(json_mut source){
        string reasoning=completions::reasoning_field(source);
        text(reasoning,true);
        bool leading=true;
        auto part_text=[&](const string& value){
            if(value.empty())return;
            string thinking,answer;
            if(stream)completions::think_push(&state.thinking,value,thinking,answer);
            else if(!leading||!completions::split_think(value,thinking,answer))answer=value;
            leading=false;
            if(reasoning.empty())text(thinking,true);
            text(answer);
        };
        part_text(source["content"].valuestring());
        for(json_arr_iter parts(source["content"]);parts.next();){
            json_mut part=parts.value();
            if(part["type"]=="text"||part["type"]=="output_text")part_text(part["text"].valuestring());
            else if(part["type"]=="thinking")text(completions::thinking_part(part),true);
            else if(part["type"]=="refusal")part_text(part["refusal"].valuestring());
        }
        part_text(source["refusal"].valuestring());
    }
    void write_call(ToolCall& call){
        if(call.block<0){
            json_mut block=doc.parse(R"({"type":"tool_use","input":{}})");
            block.put("id",call.id);
            block.put("name",call.name);
            if(!stream){
                json_mut input=doc.parse(call.args);
                if(input.IsObject())block.put_nocpy("input",input);
            }
            call.block=begin_block(block);
        }
        if(stream&&!call.args.empty())delta(call.block,"input_json_delta","partial_json",call.args);
        call.args.clear();
    }
    void tool(json_mut entry,json_mut fn){
        string id=entry["id"].valuestring();
        long long key=state.last_call;
        if(!stream)key=state.calls.size();
        else if(entry["index"].IsNumber())key=entry["index"].valueint();
        else if(!id.empty()&&!state.calls.empty()){
            if(!state.calls.at(key).id.empty()){
                key=state.calls.size();
                while(state.calls.count(key))key++;
            }
            for(auto& item:state.calls)if(item.second.id==id){key=item.first;break;}
        }
        state.last_call=key;
        ToolCall& call=state.calls[key];
        if(!id.empty())call.id=id;
        if(*fn["name"].valuestring())call.name=fn["name"].valuestring();
        json_mut args=fn["arguments"];
        if(args.IsString())call.args+=args.valuestring();
        else if(args.IsObject())call.args+=args.stringify_string();
        if(!stream&&call.id.empty())call.id="call_"+to_string(key);
        if(!call.id.empty()&&!call.name.empty())write_call(call);
    }
    void finish(){
        if(!state.started)return fail("Empty Chat Completions response");
        flush_text();
        for(auto& item:state.calls){
            ToolCall& call=item.second;
            if(call.name.empty())return fail("Upstream tool call is missing a function name");
            if(call.block<0){
                if(call.id.empty())call.id="call_"+to_string(item.first);
                write_call(call);
            }
            if(stream)stop_block(call.block);
        }
        if(stream){
            json_mut event=doc.parse(R"({"type":"message_delta","delta":{"stop_sequence":null}})");
            event["delta"].put("stop_reason",stop_reason(state));
            event.put_nocpy("usage",make_usage(doc,state));
            emit(event);
            emit(doc.parse(R"({"type":"message_stop"})"));
        }else{
            message.put("stop_reason",stop_reason(state));
            out=message.stringify_string();
        }
        state.done=true;
    }
    void convert(json_mut body){
        if(state.error_event||body["type"]=="error"||(body["error"]&&!body["error"].IsNull()))return upstream_error(body);
        if(!body["choices"].IsArray()&&body["data"]["choices"].IsArray()){
            json_mut inner=body["data"];
            for(const char* key:{"usage","id","model"})if(body[key]&&!body[key].IsNull())inner.put(key,body[key]);
            body=inner;
        }
        read_usage(state,body["usage"]);
        json_mut choice=body["choices"][(size_t)0];
        if(stream&&!choice)return;
        json_mut source=stream&&choice["delta"].IsObject()?choice["delta"]:choice["message"];
        if(!stream&&!source.IsObject())return upstream_error(body);
        start(body);
        content(source);
        if(source["tool_calls"].size()){
            flush_text();
            for(json_arr_iter entries(source["tool_calls"]);entries.next();)tool(entries.value(),entries.value()["function"]);
        }else if(source["function_call"].IsObject()){
            flush_text();
            tool(source["function_call"],source["function_call"]);
        }
        if(*choice["finish_reason"].valuestring())state.finish=choice["finish_reason"].valuestring();
        if(!stream)finish();
    }
    void line(const string& input){
        if(input.empty()){
            if(!state.finish.empty())return finish();
            flush_text();
            return fail("Chat Completions stream ended before finish_reason or [DONE]");
        }
        if(input=="\n"||input=="\r\n")state.error_event=false;
        if(completions::starts(input,"event:"))state.error_event=completions::ltrim(input.substr(6)).compare(0,5,"error")==0;
        if(!completions::starts(input,"data:"))return;
        string data=completions::ltrim(input.substr(5));
        data.erase(data.find_last_not_of(" \t\r\n")+1);
        if(data=="[DONE]")return finish();
        json_mut body=doc.parse(data);
        if(body.IsObject())convert(body);
        else if(state.error_event)fail(data);
    }
};
}

void claude2completions_response(string& resp,void* internal,bool issse){
    State local;
    State* state=internal?static_cast<State*>(internal):&local;
    string input;
    input.swap(resp);
    if(!state->done){
        Response response{*state,resp,issse};
        if(issse)response.line(input);
        else if(!input.empty()){
            json_mut body=response.doc.parse(input);
            if(body.IsObject())response.convert(body);
            else response.fail(input);
        }
    }
    if(input.empty())delete static_cast<State*>(internal);
}
