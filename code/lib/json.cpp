#include "json.h"

yyjson_mut_val *json_copy_const(yyjson_mut_doc *mdoc,const yyjson_doc *doc,const yyjson_val *src){
    if(!doc||!doc->str_pool)return yyjson_val_mut_copy(mdoc,src);
    return json_clone_strnocpy(mdoc,src);
}

yyjson_mut_val *json_clone_strnocpy(yyjson_mut_doc *mdoc,const yyjson_val *src){
    if(!mdoc||!src)return 0;
    const yyjson_val *end=unsafe_yyjson_get_next(src);
    yyjson_mut_val *root=unsafe_yyjson_mut_val(mdoc,end-src);
    if(!root)return 0;
    root->next=0;
    for(const yyjson_val *node=src;node<end;node++){
        yyjson_mut_val *copy=root+(node-src);
        copy->tag=node->tag;
        copy->uni=node->uni;
        if(!unsafe_yyjson_is_ctn(node))continue;
        copy->uni.ptr=0;
        const yyjson_val *child=node+1;
        for(size_t left=unsafe_yyjson_get_len(node);left;--left){
            yyjson_mut_val *entry=root+(child-src);
            copy->uni.ptr=entry;
            if(unsafe_yyjson_is_obj(node)){
                entry->next=entry+1;
                entry++;
                child++;
            }
            child=unsafe_yyjson_get_next(child);
            entry->next=left==1?copy+1:root+(child-src);
        }
    }
    return root;
}

yyjson_mut_val *json_clone_strnocpy(yyjson_mut_doc *mdoc,const yyjson_mut_val *src){
    if(!mdoc||!src)return 0;
    yyjson_mut_val *copy=unsafe_yyjson_mut_val(mdoc,1);
    if(!copy)return 0;
    copy->tag=src->tag;
    copy->next=0;
    if(!unsafe_yyjson_is_ctn(src)){
        copy->uni=src->uni;
        return copy;
    }
    copy->uni.ptr=0;
    if(!unsafe_yyjson_get_len(src))return copy;
    const auto *start=static_cast<const yyjson_mut_val*>(src->uni.ptr);
    yyjson_mut_val *head=json_clone_strnocpy(mdoc,start);
    if(!head)return 0;
    copy->uni.ptr=head;
    yyjson_mut_val *tail=head;
    for(const auto *node=start->next;node!=start;node=node->next){
        tail->next=json_clone_strnocpy(mdoc,node);
        if(!tail->next)return 0;
        tail=tail->next;
    }
    tail->next=head;
    return copy;
}

yyjson_mut_val *json_parse_mut(yyjson_mut_doc *mdoc,const char *data,size_t len,yyjson_read_flag flag){
    if(!data)return 0;
    yyjson_doc *parsed=yyjson_read(data,len,flag);
    yyjson_mut_val *root=yyjson_val_mut_copy(mdoc,yyjson_doc_get_root(parsed));
    yyjson_doc_free(parsed);
    return root;
}

bool json_const_has(const yyjson_val *val,const char *key,size_t len){
    if(yyjson_is_obj(val))return yyjson_obj_getn(val,key,len)!=0;
    if(!yyjson_is_arr(val))return 0;
    size_t idx,max;
    yyjson_val *item;
    yyjson_arr_foreach(val,idx,max,item)if(yyjson_equals_strn(item,key,len))return 1;
    return 0;
}

bool json_mut_has(const yyjson_mut_val *val,const char *key,size_t len){
    if(yyjson_mut_is_obj(val))return yyjson_mut_obj_getn(val,key,len)!=0;
    if(!yyjson_mut_is_arr(val))return 0;
    size_t idx,max;
    yyjson_mut_val *item;
    yyjson_mut_arr_foreach(val,idx,max,item)if(yyjson_mut_equals_strn(item,key,len))return 1;
    return 0;
}

yyjson_mut_val *json_mut_replace(yyjson_mut_val *val,yyjson_mut_val *replacement){
    if(!val||!replacement||replacement==val)return 0;
    uint64_t tag=val->tag;
    yyjson_val_uni uni=val->uni;
    val->tag=replacement->tag;
    val->uni=replacement->uni;
    replacement->tag=tag;
    replacement->uni=uni;
    return replacement;
}
