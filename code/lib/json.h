#ifndef NEUQ_JSON_H
#define NEUQ_JSON_H

#include "yyjson.h"
#include <cmath>
#include <string>

struct json_doc;
struct json_const;
struct json_mut;

struct json_doc {
    yyjson_doc *doc;
    yyjson_mut_doc *mdoc;
    json_doc(const char *data,size_t len,yyjson_read_flag flag=0) {
        if(len==0&&data)len=strlen(data);
        doc=data?yyjson_read_opts((char *)(void *)(size_t)(const void *)data,len,flag,0,0):0;
        mdoc=0;
    }
    json_doc(const char *path) {
        doc=path?yyjson_read_file(path,0,0,0):0;
        mdoc=0;
    }
    json_doc(const json_doc&)=delete;
    json_doc& operator=(const json_doc&)=delete;
    json_mut parse(const char *data);
    json_mut make_object();
    char *stringify() const {
        return yyjson_write(doc,0,0);
    }
    char *stringify_formatted() const {
        return yyjson_write(doc,YYJSON_WRITE_PRETTY,0);
    }
    void clear(){
        yyjson_mut_doc_free(mdoc);
        yyjson_doc_free(doc);
        doc=0;
        mdoc=0;
    }
    ~json_doc(){
        clear();
    }
};

struct json_const {
    yyjson_val *val;
    json_doc *f;
    json_const(yyjson_val *value,json_doc *owner):val(value),f(owner){}
    json_const(json_doc& src):json_const(yyjson_doc_get_root(src.doc),&src){}
    json_const& operator=(json_doc& src) {
        val=yyjson_doc_get_root(src.doc);
        f=&src;
        return *this;
    }
    json_const operator[](const char *key) const {
        return json_const{yyjson_obj_get(val,key),f};
    }
    char *stringify() const {
        return yyjson_val_write(val,0,0);
    }
    char *stringify_formatted() const {
        return yyjson_val_write(val,YYJSON_WRITE_PRETTY,0);
    }
};

struct json_mut {
    yyjson_mut_val *val;
    json_doc *f;
    json_mut(yyjson_mut_val *value,json_doc *owner):val(value),f(owner){}
    json_mut(json_doc& src):f(&src) {
        if(!src.mdoc)src.mdoc=yyjson_mut_doc_new(0);
        val=yyjson_val_mut_copy(src.mdoc,yyjson_doc_get_root(src.doc));
    }
    json_mut& operator=(const json_const& src) {
        f=src.f;
        if(!f->mdoc)f->mdoc=yyjson_mut_doc_new(0);
        val=yyjson_val_mut_copy(f->mdoc,src.val);
        return *this;
    }
    json_mut& operator=(json_doc& src) {
        return *this=json_const{yyjson_doc_get_root(src.doc),&src};
    }
    json_mut& operator=(const char *value) {
        if(!val)return *this;
        yyjson_mut_val *copy=value?yyjson_mut_strcpy(f->mdoc,value):0;
        if(copy){
            val->tag=copy->tag;
            val->uni=copy->uni;
        }else yyjson_mut_set_null(val);
        return *this;
    }
    json_mut& operator=(double value) {
        yyjson_mut_set_double(val,value);
        return *this;
    }
    json_mut& operator=(bool value) {
        yyjson_mut_set_bool(val,value);
        return *this;
    }
    json_mut operator[](const char *key) const {
        return json_mut{yyjson_mut_obj_get(val,key),f};
    }
    void insert(const char *key,const json_mut& src) {
        if(!yyjson_mut_is_obj(val)||!key||!src.val)return;
        yyjson_mut_val *copy=yyjson_mut_val_mut_copy(f->mdoc,src.val);
        yyjson_mut_val *name=yyjson_mut_strcpy(f->mdoc,key);
        if(!copy||!name)return;
        erase(key);
        yyjson_mut_obj_add(val,name,copy);
    }
    void replace(const json_mut& src) {
        if(!val)return;
        yyjson_mut_val *copy=yyjson_mut_val_mut_copy(f->mdoc,src.val);
        if(!copy)return;
        val->tag=copy->tag;
        val->uni=copy->uni;
    }
    void erase(const char *key) {
        yyjson_mut_obj_remove_key(val,key);
    }
    char *stringify() const {
        return yyjson_mut_val_write(val,0,0);
    }
    char *stringify_formatted() const {
        return yyjson_mut_val_write(val,YYJSON_WRITE_PRETTY,0);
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
    bool next() {
        if(++i>n)return 0;
        k=k->next->next;
        return 1;
    }
    size_t idx() const {
        return i-1;
    }
    size_t max() const {
        return n;
    }
    json_mut value() const {
        return {k->next,f};
    }
    json_mut key() const {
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
    bool next() {
        if(++i>n)return 0;
        if(i>1)k=unsafe_yyjson_get_next(k+1);
        return 1;
    }
    size_t idx() const {
        return i-1;
    }
    size_t max() const {
        return n;
    }
    json_const value() const {
        return {k+1,f};
    }
    json_const key() const {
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
    bool next() {
        if(++i>n)return 0;
        if(i>1)v=v->next;
        return 1;
    }
    size_t idx() const {
        return i-1;
    }
    size_t max() const {
        return n;
    }
    json_mut value() const {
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
    bool next() {
        if(++i>n)return 0;
        if(i>1)v=unsafe_yyjson_get_next(v);
        return 1;
    }
    size_t idx() const {
        return i-1;
    }
    size_t max() const {
        return n;
    }
    json_const value() const {
        return {v,f};
    }
};
explicit json_arr_iter(const json_const&) -> json_arr_iter<json_const>;

inline json_mut json_doc::make_object() {
    if(!mdoc)mdoc=yyjson_mut_doc_new(0);
    yyjson_mut_val *object=yyjson_mut_obj(mdoc);
    if(object)object->uni.ptr=nullptr;
    return json_mut{object,this};
}
inline json_mut json_doc::parse(const char *data) {
    yyjson_doc *parsed=yyjson_read(data,strlen(data),0);
    if(!parsed)return json_mut{0,this};
    if(!mdoc)mdoc=yyjson_mut_doc_new(0);
    yyjson_mut_val *root=yyjson_val_mut_copy(mdoc,yyjson_doc_get_root(parsed));
    yyjson_doc_free(parsed);
    return json_mut{root,this};
}

#endif
