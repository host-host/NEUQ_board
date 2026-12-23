#ifndef JSON_H_V1
#define JSON_H_V1

#include "yyjson.h"
#include <cstdlib>
#include <string>

yyjson_mut_val *json_copy_const(yyjson_mut_doc *mdoc,const yyjson_doc *doc,const yyjson_val *src);
yyjson_mut_val *json_clone_strnocpy(yyjson_mut_doc *mdoc,const yyjson_val *src);
yyjson_mut_val *json_clone_strnocpy(yyjson_mut_doc *mdoc,const yyjson_mut_val *src);
yyjson_mut_val *json_parse_mut(yyjson_mut_doc *mdoc,const char *data,size_t len,yyjson_read_flag flag);
bool json_const_has(const yyjson_val *val,const char *key,size_t len);
bool json_mut_has(const yyjson_mut_val *val,const char *key,size_t len);
yyjson_mut_val *json_mut_replace(yyjson_mut_val *val,yyjson_mut_val *replacement);

struct json_doc;
struct json_const;
struct json_mut;
#define WRITEFLAG (YYJSON_WRITE_ALLOW_INVALID_UNICODE|YYJSON_WRITE_INF_AND_NAN_AS_NULL)
#define READFLAG (YYJSON_READ_ALLOW_INVALID_UNICODE|YYJSON_READ_ALLOW_BOM)

struct json_doc {
    yyjson_doc *doc;
    yyjson_mut_doc *mdoc;
    yyjson_inline json_doc():doc(0),mdoc(yyjson_mut_doc_new(0)){}
    yyjson_inline json_doc(const char *data,size_t len,yyjson_read_flag flag=READFLAG) {
        if(len==0&&data)len=strlen(data);
        doc=yyjson_read_opts((char *)(void *)(size_t)(const void *)data,len,flag,0,0);
        mdoc=yyjson_mut_doc_new(0);
    }
    yyjson_inline json_doc(const char *path) {
        doc=yyjson_read_file(path,READFLAG,0,0);
        mdoc=yyjson_mut_doc_new(0);
    }
    explicit json_doc(const json_mut& value);
    json_doc(const json_doc&)=delete;
    json_doc& operator=(const json_doc&)=delete;
    yyjson_inline json_const operator[](const char *key) const;
    yyjson_inline json_const operator[](const std::string& key) const;
    yyjson_inline json_const operator[](size_t id) const;
    yyjson_inline json_mut clone() const;
    yyjson_inline json_mut clone(json_doc& dst) const;
    yyjson_inline json_mut clone_strnocpy() const;
    yyjson_inline json_mut clone_strnocpy(json_doc& dst) const;
    yyjson_inline json_mut parse(const char *data,yyjson_read_flag flag=READFLAG);
    yyjson_inline json_mut parse(const std::string& data,yyjson_read_flag flag=READFLAG);
    yyjson_inline json_mut make_object();
    yyjson_inline json_mut make_array();
    yyjson_inline json_mut make_null();
    yyjson_inline json_mut make(bool value);
    yyjson_inline json_mut make(int value);
    yyjson_inline json_mut make(long long value);
    yyjson_inline json_mut make(double value);
    yyjson_inline json_mut make(const char *data);
    yyjson_inline json_mut make(const char *data,size_t len);
    yyjson_inline json_mut make(const std::string& data);
    yyjson_inline json_mut make(const json_mut& value);
    yyjson_inline json_mut make(const json_const& value);
    yyjson_inline json_mut make(const json_doc& value);
    yyjson_inline json_mut make_nocpy(bool value);
    yyjson_inline json_mut make_nocpy(int value);
    yyjson_inline json_mut make_nocpy(long long value);
    yyjson_inline json_mut make_nocpy(double value);
    yyjson_inline json_mut make_nocpy(const char *data);
    yyjson_inline json_mut make_nocpy(const char *data,size_t len);
    yyjson_inline json_mut make_nocpy(const json_mut& value);
    json_mut make_nocpy(const json_const&) =delete;
    json_mut make_nocpy(const json_doc&) =delete;
    yyjson_inline explicit operator bool() const {
        return doc!=0;
    }
    yyjson_inline bool operator!() const {
        return doc==0;
    }
    yyjson_inline char *stringify(yyjson_write_flag flag=WRITEFLAG) const {
        return yyjson_write(doc,flag,0);
    }
    yyjson_inline char *stringify_formatted(yyjson_write_flag flag=WRITEFLAG) const {
        return yyjson_write(doc,flag|YYJSON_WRITE_PRETTY,0);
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
    yyjson_inline json_const operator[](const std::string& key) const {
        return {yyjson_obj_getn(val,key.data(),key.size()),f};
    }
    yyjson_inline json_const operator[](size_t id) const {
        return json_const{yyjson_arr_get(val,id),f};
    }
    yyjson_inline json_mut clone() const;
    yyjson_inline json_mut clone(json_doc& dst) const;
    yyjson_inline json_mut clone_strnocpy() const;
    yyjson_inline json_mut clone_strnocpy(json_doc& dst) const;
    yyjson_inline bool has(const char *key) const {
        return key&&json_const_has(val,key,strlen(key));
    }
    yyjson_inline bool has(const std::string& key) const {
        return json_const_has(val,key.data(),key.size());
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
        const char *s=yyjson_get_str(val);
        return s?s:"";
    }
    yyjson_inline bool operator==(const char *value) const {
        return yyjson_equals_str(val,value);
    }
    yyjson_inline bool operator==(const std::string& value) const {
        return yyjson_equals_strn(val,value.data(),value.size());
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
    yyjson_inline char *stringify(yyjson_write_flag flag=WRITEFLAG) const {
        return yyjson_val_write(val,flag,0);
    }
    yyjson_inline char *stringify_formatted(yyjson_write_flag flag=WRITEFLAG) const {
        return yyjson_val_write(val,flag|YYJSON_WRITE_PRETTY,0);
    }
    yyjson_inline bool write_file(FILE* fp,bool formatted=false,yyjson_write_flag flag=WRITEFLAG) const {
        return yyjson_val_write_fp(fp,val,flag|(formatted?YYJSON_WRITE_PRETTY:0),0,0);
    }
};

struct json_mut {
    yyjson_mut_val *val;
    json_doc *f;//f永不为空
    yyjson_inline json_mut(yyjson_mut_val *value,json_doc *owner):val(value),f(owner){}
    yyjson_inline json_mut(json_doc& src):val(json_copy_const(src.mdoc,src.doc,yyjson_doc_get_root(src.doc))),f(&src) {}
    yyjson_inline json_mut(const json_const& src):val(json_copy_const(src.f->mdoc,src.f->doc,src.val)),f(src.f) {}
    yyjson_inline json_mut& operator=(const json_const& src) {
        f=src.f;
        val=json_copy_const(f->mdoc,f->doc,src.val);
        return *this;
    }
    yyjson_inline json_mut& operator=(json_doc& src) {
        return *this=json_const{yyjson_doc_get_root(src.doc),&src};
    }
    yyjson_inline json_mut operator[](const char *key) const {
        return json_mut{yyjson_mut_obj_get(val,key),f};
    }
    yyjson_inline json_mut operator[](const std::string& key) const {
        return {yyjson_mut_obj_getn(val,key.data(),key.size()),f};
    }
    yyjson_inline json_mut operator[](size_t id) const {
        return json_mut{yyjson_mut_arr_get(val,id),f};
    }
    template<class Key,class T>
    yyjson_inline bool insert(const Key& key,const T& src) {
        yyjson_mut_val *name=f->make(key).val;
        yyjson_mut_val *value=f->make(src).val;
        return yyjson_mut_obj_add(val,name,value);
    }
    template<class Key,class T>
    yyjson_inline bool insert_nocpy(const Key& key,const T& src) {
        yyjson_mut_val *name=f->make_nocpy(key).val;
        yyjson_mut_val *value=f->make_nocpy(src).val;
        return yyjson_mut_obj_add(val,name,value);
    }
    template<class Key,class T>
    yyjson_inline bool put(const Key& key,const T& src) {
        yyjson_mut_val *name=f->make(key).val;
        yyjson_mut_val *value=f->make(src).val;
        return value&&yyjson_mut_obj_put(val,name,value);
    }
    template<class Key,class T>
    yyjson_inline bool put_nocpy(const Key& key,const T& src) {
        yyjson_mut_val *name=f->make_nocpy(key).val;
        yyjson_mut_val *value=f->make_nocpy(src).val;
        return value&&yyjson_mut_obj_put(val,name,value);
    }
    template<class T>
    yyjson_inline bool push_back(const T& src) {
        return yyjson_mut_arr_append(val,f->make(src).val);
    }
    template<class T>
    yyjson_inline bool push_back_nocpy(const T& src) {
        yyjson_mut_val *value=f->make_nocpy(src).val;
        return yyjson_mut_arr_append(val,value);
    }
    template<class T>
    yyjson_inline bool push_front(const T& src) {
        return yyjson_mut_arr_prepend(val,f->make(src).val);
    }
    template<class T>
    yyjson_inline bool push_front_nocpy(const T& src) {
        yyjson_mut_val *value=f->make_nocpy(src).val;
        return yyjson_mut_arr_prepend(val,value);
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
        return clone(*f);
    }
    yyjson_inline json_mut clone(json_doc& dst) const {
        return dst.make(*this);
    }
    yyjson_inline json_mut clone_strnocpy() const {
        return clone_strnocpy(*f);
    }
    yyjson_inline json_mut clone_strnocpy(json_doc& dst) const {
        return {json_clone_strnocpy(dst.mdoc,val),&dst};
    }
    yyjson_inline bool has(const char *key) const {
        return key&&json_mut_has(val,key,strlen(key));
    }
    yyjson_inline bool has(const std::string& key) const {
        return json_mut_has(val,key.data(),key.size());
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
        const char *s=yyjson_mut_get_str(val);
        return s?s:"";
    }
    yyjson_inline bool operator==(const char *value) const {
        return yyjson_mut_equals_str(val,value);
    }
    yyjson_inline bool operator==(const std::string& value) const {
        return yyjson_mut_equals_strn(val,value.data(),value.size());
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
    template<class T>
    yyjson_inline json_mut replace(const T& src) {
        if(!val)return {0,f};
        return replace_nocpy(f->make(src));
    }
    template<class T>
    yyjson_inline json_mut replace_nocpy(const T& src) {
        if(!val)return {0,f};
        return {json_mut_replace(val,f->make_nocpy(src).val),f};
    }
    yyjson_inline void erase(const char *key) {
        yyjson_mut_obj_remove_key(val,key);
    }
    yyjson_inline void erase(const std::string& key) {
        yyjson_mut_obj_remove_keyn(val,key.data(),key.size());
    }
    yyjson_inline char *stringify(yyjson_write_flag flag=WRITEFLAG,size_t *len=0) const {
        return yyjson_mut_val_write(val,flag,len);
    }
    yyjson_inline char *stringify_formatted(yyjson_write_flag flag=WRITEFLAG) const {
        return yyjson_mut_val_write(val,flag|YYJSON_WRITE_PRETTY,0);
    }
    yyjson_inline std::string stringify_string(yyjson_write_flag flag=WRITEFLAG) const {
        size_t len=0;
        char *text=stringify(flag,&len);
        if(!text)return "null";
        std::string result(text,len);
        free(text);
        return result;
    }
    yyjson_inline bool write_file(FILE* fp,bool formatted=false,yyjson_write_flag flag=WRITEFLAG) const {
        return yyjson_mut_val_write_fp(fp,val,flag|(formatted?YYJSON_WRITE_PRETTY:0),0,0);
    }
};

template<class Json>
struct json_obj_iter;
template<>
struct json_obj_iter<json_mut> {
    json_doc *f;
    yyjson_mut_obj_iter iter;
    explicit json_obj_iter(const json_mut& obj):f(obj.f),iter(yyjson_mut_obj_iter_with(obj.val)){}
    yyjson_inline bool next() {
        if(yyjson_mut_obj_iter_next(&iter))return 1;
        iter.pre=0;
        return 0;
    }
    yyjson_inline size_t idx() const {
        return iter.pre?iter.idx-1:iter.idx;
    }
    yyjson_inline size_t max() const {
        return iter.max;
    }
    yyjson_inline json_mut value() const {
        return {iter.pre?iter.cur->next:0,f};
    }
    yyjson_inline json_mut key() const {
        return {iter.pre?iter.cur:0,f};
    }
    yyjson_inline json_mut erase() {
        return {yyjson_mut_obj_iter_remove(&iter),f};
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
    yyjson_mut_arr_iter iter;
    explicit json_arr_iter(const json_mut& arr):f(arr.f),iter(yyjson_mut_arr_iter_with(arr.val)){}
    yyjson_inline bool next() {
        if(yyjson_mut_arr_iter_next(&iter))return 1;
        iter.pre=0;
        return 0;
    }
    yyjson_inline size_t idx() const {
        return iter.pre?iter.idx-1:iter.idx;
    }
    yyjson_inline size_t max() const {
        return iter.max;
    }
    yyjson_inline json_mut value() const {
        return {iter.pre?iter.cur:0,f};
    }
    yyjson_inline json_mut erase() {
        return {yyjson_mut_arr_iter_remove(&iter),f};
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

yyjson_inline json_doc::json_doc(const json_mut& value):json_doc(){
    doc=yyjson_mut_val_imut_copy(value.val,0);
}
yyjson_inline json_const json_doc::operator[](const char *key) const {
    return {yyjson_obj_get(yyjson_doc_get_root(doc),key),(json_doc*)(this)};
}
yyjson_inline json_const json_doc::operator[](const std::string& key) const {
    return {yyjson_obj_getn(yyjson_doc_get_root(doc),key.data(),key.size()),(json_doc*)this};
}
yyjson_inline json_const json_doc::operator[](size_t id) const {
    return {yyjson_arr_get(yyjson_doc_get_root(doc),id),(json_doc*)(this)};
}
yyjson_inline json_mut json_doc::clone(json_doc& dst) const {
    return dst.make(*this);
}
yyjson_inline json_mut json_doc::clone() const {
    return {json_copy_const(mdoc,doc,yyjson_doc_get_root(doc)),(json_doc*)this};
}
yyjson_inline json_mut json_doc::clone_strnocpy() const {
    return clone_strnocpy(*const_cast<json_doc*>(this));
}
yyjson_inline json_mut json_doc::clone_strnocpy(json_doc& dst) const {
    return {json_clone_strnocpy(dst.mdoc,yyjson_doc_get_root(doc)),&dst};
}
yyjson_inline json_mut json_const::clone() const {
    return clone(*f);
}
yyjson_inline json_mut json_const::clone(json_doc& dst) const {
    return dst.make(*this);
}
yyjson_inline json_mut json_const::clone_strnocpy() const {
    return clone_strnocpy(*f);
}
yyjson_inline json_mut json_const::clone_strnocpy(json_doc& dst) const {
    return {json_clone_strnocpy(dst.mdoc,val),&dst};
}
yyjson_inline json_mut json_doc::parse(const char *data,yyjson_read_flag flag) {
    return {json_parse_mut(mdoc,data,data?strlen(data):0,flag),this};
}
yyjson_inline json_mut json_doc::parse(const std::string& data,yyjson_read_flag flag) {
    return {json_parse_mut(mdoc,data.data(),data.size(),flag),this};
}
yyjson_inline json_mut json_doc::make_object() {
    return {yyjson_mut_obj(mdoc),this};
}
yyjson_inline json_mut json_doc::make_array() {
    return {yyjson_mut_arr(mdoc),this};
}
yyjson_inline json_mut json_doc::make_null() {
    return {yyjson_mut_null(mdoc),this};
}
yyjson_inline json_mut json_doc::make(bool value) {
    return {yyjson_mut_bool(mdoc,value),this};
}
yyjson_inline json_mut json_doc::make(int value) {
    return {yyjson_mut_sint(mdoc,value),this};
}
yyjson_inline json_mut json_doc::make(long long value) {
    return {yyjson_mut_sint(mdoc,value),this};
}
yyjson_inline json_mut json_doc::make(double value) {
    return {yyjson_mut_real(mdoc,value),this};
}
yyjson_inline json_mut json_doc::make(const char *data) {
    return {yyjson_mut_strcpy(mdoc,data),this};
}
yyjson_inline json_mut json_doc::make(const char *data,size_t len) {
    return {yyjson_mut_strncpy(mdoc,data,len),this};
}
yyjson_inline json_mut json_doc::make(const std::string& data) {
    return make(data.data(),data.size());
}
yyjson_inline json_mut json_doc::make(const json_mut& value) {
    return {yyjson_mut_val_mut_copy(mdoc,value.val),this};
}
yyjson_inline json_mut json_doc::make(const json_const& value) {
    if(this==value.f)return json_mut(value);
    return {yyjson_val_mut_copy(mdoc,value.val),this};
}
yyjson_inline json_mut json_doc::make(const json_doc& value) {
    if(this==&value)return clone();
    return {yyjson_val_mut_copy(mdoc,yyjson_doc_get_root(value.doc)),this};
}
yyjson_inline json_mut json_doc::make_nocpy(bool value) {
    return make(value);
}
yyjson_inline json_mut json_doc::make_nocpy(int value) {
    return make(value);
}
yyjson_inline json_mut json_doc::make_nocpy(long long value) {
    return make(value);
}
yyjson_inline json_mut json_doc::make_nocpy(double value) {
    return make(value);
}
yyjson_inline json_mut json_doc::make_nocpy(const char *data) {
    return {yyjson_mut_str(mdoc,data),this};
}
yyjson_inline json_mut json_doc::make_nocpy(const char *data,size_t len) {
    return {yyjson_mut_strn(mdoc,data,len),this};
}
yyjson_inline json_mut json_doc::make_nocpy(const json_mut& value) {
    return {value.val,this};
}

#endif
