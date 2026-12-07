#ifndef NEUQ_JSON_H
#define NEUQ_JSON_H

#include "yyjson.h"
#include <string>

struct json_doc;
struct json_const;
struct json_mut;

struct json_doc {
    yyjson_doc *doc;
    yyjson_mut_doc *mdoc;
    yyjson_inline json_doc():doc(0),mdoc(yyjson_mut_doc_new(0)){}
    yyjson_inline json_doc(const char *data,size_t len,yyjson_read_flag flag=0) {
        if(len==0&&data)len=strlen(data);
        doc=yyjson_read_opts((char *)(void *)(size_t)(const void *)data,len,flag,0,0);
        mdoc=yyjson_mut_doc_new(0);
    }
    yyjson_inline json_doc(const char *path) {
        doc=yyjson_read_file(path,0,0,0);
        mdoc=yyjson_mut_doc_new(0);
    }
    json_doc(const json_doc&)=delete;
    json_doc& operator=(const json_doc&)=delete;
    yyjson_inline json_mut parse(const char *data);
    yyjson_inline json_mut make_object();
    yyjson_inline json_mut make_array();
    yyjson_inline json_mut make_null();
    yyjson_inline json_mut make_str(const char *data);
    yyjson_inline json_mut make_str(const char *data,size_t len);
    yyjson_inline yyjson_mut_val* make(const char* v) {
        return yyjson_mut_strcpy(mdoc,v);
    }
    yyjson_inline yyjson_mut_val *make(double v) {
        return yyjson_mut_real(mdoc,v);
    }
    yyjson_inline yyjson_mut_val *make(int v) {
        return yyjson_mut_sint(mdoc,v);
    }
    yyjson_inline yyjson_mut_val *make(long long v) {
        return yyjson_mut_sint(mdoc,v);
    }
    yyjson_inline yyjson_mut_val *make(bool v) {
        return yyjson_mut_bool(mdoc,v);
    }
    yyjson_mut_val *make(const json_mut& v);
    yyjson_mut_val *make(const json_const& v);
    yyjson_inline explicit operator bool() const {
        return doc!=0;
    }
    yyjson_inline bool operator!() const {
        return doc==0;
    }
    yyjson_inline char *stringify() const {
        return yyjson_write(doc,0,0);
    }
    yyjson_inline char *stringify_formatted() const {
        return yyjson_write(doc,YYJSON_WRITE_PRETTY,0);
    }
    yyjson_inline void clear(){
        yyjson_mut_doc_free(mdoc);
        yyjson_doc_free(doc);
        doc=0;
        mdoc=0;
    }
    yyjson_inline ~json_doc(){
        clear();
    }
};

struct json_const {
    yyjson_val *val;
    json_doc *f;//f永不为空
    yyjson_inline json_const(yyjson_val *value,json_doc *owner):val(value),f(owner){}
    yyjson_inline json_const(json_doc& src):val(yyjson_doc_get_root(src.doc)),f(&src){}
    yyjson_inline json_const& operator=(json_doc& src) {
        val=yyjson_doc_get_root(src.doc);
        f=&src;
        return *this;
    }
    yyjson_inline json_const operator[](const char *key) const {
        return json_const{yyjson_obj_get(val,key),f};
    }
    yyjson_inline json_const operator[](size_t id) const {
        return json_const{yyjson_arr_get(val,id),f};
    }
    yyjson_inline bool has(const char *key) const {
        if(yyjson_is_obj(val))return yyjson_obj_get(val,key)!=0;
        if(!yyjson_is_arr(val))return 0;
        size_t idx,max;
        yyjson_val *item;
        yyjson_arr_foreach(val,idx,max,item)if(yyjson_equals_str(item,key))return 1;
        return 0;
    }
    yyjson_inline bool IsArray() const {
        return yyjson_is_arr(val);
    }
    yyjson_inline bool IsObject() const {
        return yyjson_is_obj(val);
    }
    yyjson_inline bool IsString() const {
        return yyjson_is_str(val);
    }
    yyjson_inline bool IsNumber() const {
        return yyjson_is_num(val);
    }
    yyjson_inline bool IsBool() const {
        return yyjson_is_bool(val);
    }
    yyjson_inline bool IsNull() const {
        return yyjson_is_null(val);
    }
    yyjson_inline int size() const {
        return (int)(yyjson_arr_size(val)+yyjson_obj_size(val));
    }
    yyjson_inline double valuedouble() const {
        return yyjson_get_num(val);
    }
    yyjson_inline long long valueint() const {
        return yyjson_is_int(val)?(long long)yyjson_get_sint(val):(long long)yyjson_get_num(val);
    }
    yyjson_inline const char * valuestring() const {
        return yyjson_get_str(val);
    }
    yyjson_inline bool operator==(const char *value) const {
        return yyjson_equals_str(val,value);
    }
    yyjson_inline bool operator==(bool value) const {
        return yyjson_get_bool(val)==value;
    }
    yyjson_inline bool operator==(const json_const& other) const {
        return val==other.val||yyjson_equals(val,other.val);
    }
    yyjson_inline explicit operator bool() const {
        return val!=0;
    }
    yyjson_inline bool operator!() const {
        return val==0;
    }
    yyjson_inline char *stringify() const {
        return yyjson_val_write(val,0,0);
    }
    yyjson_inline char *stringify_formatted() const {
        return yyjson_val_write(val,YYJSON_WRITE_PRETTY,0);
    }
    yyjson_inline bool write_file(FILE* fp,bool formatted=false) const {
        return yyjson_val_write_fp(fp,val,formatted?YYJSON_WRITE_PRETTY:0,0,0);
    }
};

struct json_mut {
    yyjson_mut_val *val;
    json_doc *f;//f永不为空
    yyjson_inline json_mut(yyjson_mut_val *value,json_doc *owner):val(value),f(owner){}
    yyjson_inline json_mut(json_doc& src):val(yyjson_val_mut_copy(src.mdoc,yyjson_doc_get_root(src.doc))),f(&src) {}
    yyjson_inline json_mut(const json_const& src):val(yyjson_val_mut_copy(src.f->mdoc,src.val)),f(src.f) {}
    yyjson_inline json_mut& operator=(const json_const& src) {
        f=src.f;
        val=yyjson_val_mut_copy(f->mdoc,src.val);
        return *this;
    }
    yyjson_inline json_mut& operator=(json_doc& src) {
        return *this=json_const{yyjson_doc_get_root(src.doc),&src};
    }
    template<class T>
    yyjson_inline json_mut& operator=(T value) {
        if(!val)return *this;
        yyjson_mut_val *copy=f->make(value);
        if(copy){
            val->tag=copy->tag;
            val->uni=copy->uni;
        }
        return *this;
    }
    yyjson_inline json_mut operator[](const char *key) const {
        return json_mut{yyjson_mut_obj_get(val,key),f};
    }
    yyjson_inline json_mut operator[](size_t id) const {
        return json_mut{yyjson_mut_arr_get(val,id),f};
    }
    template<class T>
    yyjson_inline bool insert(const char *key,const T& src) {
        yyjson_mut_val *copy=f->make(src);
        yyjson_mut_val *name=yyjson_mut_strcpy(f->mdoc,key);
        return yyjson_mut_obj_add(val,name,copy);
    }
    template<class T>
    yyjson_inline bool push_back(const T& src) {
        yyjson_mut_val *copy=f->make(src);
        return yyjson_mut_arr_append(val,copy);
    }
    template<class T>
    yyjson_inline bool push_front(const T& src) {
        yyjson_mut_val *copy=f->make(src);
        return yyjson_mut_arr_prepend(val,copy);
    }
    yyjson_inline bool insert_move_unsafe(const char *key,const json_mut& src) {
        yyjson_mut_val *name=yyjson_mut_strcpy(f->mdoc,key);
        return yyjson_mut_obj_add(val,name,src.val);
    }
    yyjson_inline bool push_back_move_unsafe(const json_mut& src) {
        return yyjson_mut_arr_append(val,src.val);
    }
    yyjson_inline json_mut pop_back() {
        return {yyjson_mut_arr_remove_last(val),f};
    }
    yyjson_inline json_mut pop_front() {
        return {yyjson_mut_arr_remove_first(val),f};
    }
    yyjson_inline json_mut erase(size_t id) {
        return {yyjson_mut_arr_remove(val,id),f};
    }
    yyjson_inline json_mut clone() const {
        return json_mut{yyjson_mut_val_mut_copy(f->mdoc,val),f};
    }
    yyjson_inline bool has(const char *key) const {
        if(yyjson_mut_is_obj(val))return yyjson_mut_obj_get(val,key)!=0;
        if(!yyjson_mut_is_arr(val))return 0;
        size_t idx,max;
        yyjson_mut_val *item;
        yyjson_mut_arr_foreach(val,idx,max,item)if(yyjson_mut_equals_str(item,key))return 1;
        return 0;
    }
    yyjson_inline bool IsArray() const {
        return yyjson_mut_is_arr(val);
    }
    yyjson_inline bool IsObject() const {
        return yyjson_mut_is_obj(val);
    }
    yyjson_inline bool IsString() const {
        return yyjson_mut_is_str(val);
    }
    yyjson_inline bool IsNumber() const {
        return yyjson_mut_is_num(val);
    }
    yyjson_inline bool IsBool() const {
        return yyjson_mut_is_bool(val);
    }
    yyjson_inline bool IsNull() const {
        return yyjson_mut_is_null(val);
    }
    yyjson_inline int size() const {
        return (int)(yyjson_mut_arr_size(val)+yyjson_mut_obj_size(val));
    }
    yyjson_inline double valuedouble() const {
        return yyjson_mut_get_num(val);
    }
    yyjson_inline long long valueint() const {
        return yyjson_mut_is_int(val)?(long long)yyjson_mut_get_sint(val):(long long)yyjson_mut_get_num(val);
    }
    yyjson_inline const char * valuestring() const {
        return yyjson_mut_get_str(val);
    }
    yyjson_inline bool operator==(const char *value) const {
        return yyjson_mut_equals_str(val,value);
    }
    yyjson_inline bool operator==(bool value) const {
        return yyjson_mut_get_bool(val)==value;
    }
    yyjson_inline bool operator==(const json_mut& other) const {
        return val==other.val||yyjson_mut_equals(val,other.val);
    }
    yyjson_inline explicit operator bool() const {
        return val!=0;
    }
    yyjson_inline bool operator!() const {
        return val==0;
    }
    yyjson_inline json_mut replace(const json_mut& src) {
        if(!val)return {0,f};
        yyjson_mut_val *copy=yyjson_mut_val_mut_copy(f->mdoc,src.val);
        if(!copy)return {0,f};
        std::swap(val->tag,copy->tag);
        std::swap(val->uni,copy->uni);
        return {copy,f};
    }
    yyjson_inline json_mut replace_move_unsafe(const json_mut& src) {
        if(!val||!src.val)return {0,f};
        std::swap(val->tag,src.val->tag);
        std::swap(val->uni,src.val->uni);
        return src;
    }
    yyjson_inline void erase(const char *key) {
        yyjson_mut_obj_remove_key(val,key);
    }
    yyjson_inline char *stringify() const {
        return yyjson_mut_val_write(val,0,0);
    }
    yyjson_inline char *stringify_formatted() const {
        return yyjson_mut_val_write(val,YYJSON_WRITE_PRETTY,0);
    }
    yyjson_inline bool write_file(FILE* fp,bool formatted=false) const {
        yyjson_write_flag flags=formatted?YYJSON_WRITE_PRETTY:0;
        yyjson_write_err error;
        return yyjson_mut_val_write_fp(fp,val,flags,0,&error)||(error.code==YYJSON_WRITE_ERROR_INVALID_STRING&&yyjson_mut_val_write_fp(fp,val,flags|YYJSON_WRITE_ALLOW_INVALID_UNICODE,0,0));
    }
};

template<class Json>
struct json_obj_iter;
template<>
struct json_obj_iter<json_mut> {
    json_doc *f;
    size_t i;
    size_t n;
    yyjson_mut_val *k;
    explicit json_obj_iter(const json_mut& a){
        f=a.f;
        i=0;
        n=yyjson_mut_obj_size(a.val);
        k=n?(yyjson_mut_val *)(a.val)->uni.ptr:0;
    }
    yyjson_inline bool next() {
        if(++i>n)return 0;
        k=k->next->next;
        return 1;
    }
    yyjson_inline size_t idx() const {
        return i-1;
    }
    yyjson_inline size_t max() const {
        return n;
    }
    yyjson_inline json_mut value() const {
        return {k->next,f};
    }
    yyjson_inline json_mut key() const {
        return {k,f};
    }
};
explicit json_obj_iter(const json_mut&) -> json_obj_iter<json_mut>;
template<>
struct json_obj_iter<json_const> {
    json_doc *f;
    size_t i;
    size_t n;
    yyjson_val *k;
    explicit json_obj_iter(const json_const& a){
        f=a.f;
        i=0;
        n=yyjson_obj_size(a.val);
        k=n?unsafe_yyjson_get_first(a.val):0;
    }
    yyjson_inline bool next() {
        if(++i>n)return 0;
        if(i>1)k=unsafe_yyjson_get_next(k+1);
        return 1;
    }
    yyjson_inline size_t idx() const {
        return i-1;
    }
    yyjson_inline size_t max() const {
        return n;
    }
    yyjson_inline json_const value() const {
        return {k+1,f};
    }
    yyjson_inline json_const key() const {
        return {k,f};
    }
};
explicit json_obj_iter(const json_const&) -> json_obj_iter<json_const>;

template<class Json>
struct json_arr_iter;
template<>
struct json_arr_iter<json_mut> {
    json_doc *f;
    size_t i;
    size_t n;
    yyjson_mut_val *v;
    explicit json_arr_iter(const json_mut& a){
        f=a.f;
        i=0;
        n=yyjson_mut_arr_size(a.val);
        v=yyjson_mut_arr_get_first(a.val);
    }
    yyjson_inline bool next() {
        if(++i>n)return 0;
        if(i>1)v=v->next;
        return 1;
    }
    yyjson_inline size_t idx() const {
        return i-1;
    }
    yyjson_inline size_t max() const {
        return n;
    }
    yyjson_inline json_mut value() const {
        return {v,f};
    }
};
explicit json_arr_iter(const json_mut&) -> json_arr_iter<json_mut>;
template<>
struct json_arr_iter<json_const> {
    json_doc *f;
    size_t i;
    size_t n;
    yyjson_val *v;
    explicit json_arr_iter(const json_const& a){
        f=a.f;
        i=0;
        n=yyjson_arr_size(a.val);
        v=yyjson_arr_get_first(a.val);
    }
    yyjson_inline bool next() {
        if(++i>n)return 0;
        if(i>1)v=unsafe_yyjson_get_next(v);
        return 1;
    }
    yyjson_inline size_t idx() const {
        return i-1;
    }
    yyjson_inline size_t max() const {
        return n;
    }
    yyjson_inline json_const value() const {
        return {v,f};
    }
};
explicit json_arr_iter(const json_const&) -> json_arr_iter<json_const>;

yyjson_inline json_mut json_doc::parse(const char *data) {
    if(!data)return json_mut{0,this};
    yyjson_doc *parsed=yyjson_read(data,strlen(data),0);
    yyjson_mut_val *root=yyjson_val_mut_copy(mdoc,yyjson_doc_get_root(parsed));
    yyjson_doc_free(parsed);
    return json_mut{root,this};
}
yyjson_inline json_mut json_doc::make_object() {
    return json_mut{yyjson_mut_obj(mdoc),this};
}
yyjson_inline json_mut json_doc::make_array() {
    return json_mut{yyjson_mut_arr(mdoc),this};
}
yyjson_inline json_mut json_doc::make_null() {
    return json_mut{yyjson_mut_null(mdoc),this};
}
yyjson_inline json_mut json_doc::make_str(const char *data) {
    return json_mut{yyjson_mut_strcpy(mdoc,data),this};
}
yyjson_inline json_mut json_doc::make_str(const char *data,size_t len) {
    return json_mut{yyjson_mut_strncpy(mdoc,data,len),this};
}
yyjson_inline yyjson_mut_val* json_doc::make(const json_mut& v) {
    return yyjson_mut_val_mut_copy(mdoc,v.val);
}
yyjson_inline yyjson_mut_val *json_doc::make(const json_const& v) {
    return yyjson_val_mut_copy(mdoc,v.val);
}

#endif
