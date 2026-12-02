#ifndef LUMEN_TRANSFER_POLICY_H
#define LUMEN_TRANSFER_POLICY_H
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <json.h>
struct sway_workspace;
static inline bool lumen_transfer_destination_conflicts(const struct sway_workspace *destination,
 const struct sway_workspace *current,bool restricted) {
 return destination && current==destination && restricted;
}
struct lumen_transfer_ids {uint64_t values[8192];size_t length;};
static inline int lumen_transfer_compare_ids(const void *a,const void *b) {
 uint64_t x=*(const uint64_t *)a,y=*(const uint64_t *)b;return (x>y)-(x<y);
}
static inline int lumen_transfer_compare_nodes(const void *a,const void *b) {
 json_object *x=*(json_object *const *)a,*y=*(json_object *const *)b,*xi=NULL,*yi=NULL;
 json_object_object_get_ex(x,"id",&xi);json_object_object_get_ex(y,"id",&yi);
 uint64_t xv=(uint64_t)json_object_get_int64(xi),yv=(uint64_t)json_object_get_int64(yi);return (xv>yv)-(xv<yv);
}
static inline bool lumen_transfer_normalize_node(json_object *node,unsigned depth,struct lumen_transfer_ids *ids) {
 json_object *identity=NULL;
 if(depth>64 || ids->length>=8192 || !node || json_object_get_type(node)!=json_type_object ||
    !json_object_object_get_ex(node,"id",&identity) || !identity || json_object_get_type(identity)!=json_type_int ||
    json_object_get_int64(identity)<=0 || (uint64_t)json_object_get_int64(identity)>UINT64_C(9007199254740991))return false;
 ids->values[ids->length++]=(uint64_t)json_object_get_int64(identity);
 json_object_object_del(node,"lumen_transfer_frame");
 json_object *pid=NULL;
 if(json_object_object_get_ex(node,"pid",&pid) && pid && json_object_get_type(pid)==json_type_int && json_object_get_int64(pid)>0){
  json_object *rect=NULL;const char *names[]={"x","y","width","height"};
  if(!json_object_object_get_ex(node,"rect",&rect) || !rect || json_object_get_type(rect)!=json_type_object)return false;
  json_object *frame=json_object_new_array();if(!frame)return false;
  for(unsigned i=0;i<4;i++){
   json_object *value=NULL;
   if(!json_object_object_get_ex(rect,names[i],&value) || !value || json_object_get_type(value)!=json_type_int ||
      json_object_get_int64(value)<INT32_MIN || json_object_get_int64(value)>INT32_MAX || (i>=2 && json_object_get_int64(value)<0)){json_object_put(frame);return false;}
   json_object_array_add(frame,json_object_new_int64(json_object_get_int64(value)));
  }
  json_object_object_add(node,"lumen_transfer_frame",frame);
 }
 const char *keys[]={"nodes","floating_nodes"};
 for(unsigned k=0;k<2;k++){
  json_object *children=NULL;if(!json_object_object_get_ex(node,keys[k],&children))continue;
  if(!children || json_object_get_type(children)!=json_type_array || json_object_array_length(children)>8192)return false;
  for(size_t i=0;i<json_object_array_length(children);i++)if(!lumen_transfer_normalize_node(json_object_array_get_idx(children,i),depth+1,ids))return false;
  if(k==1)json_object_array_sort(children,lumen_transfer_compare_nodes);
 }
 return true;
}
/* Own IPC JSON only: never reorder the compositor's native container lists. */
static inline bool lumen_transfer_normalize(json_object *tree) {
 struct lumen_transfer_ids *ids=calloc(1,sizeof(*ids));if(!ids)return false;
 bool valid=lumen_transfer_normalize_node(tree,0,ids);
 if(valid){qsort(ids->values,ids->length,sizeof(uint64_t),lumen_transfer_compare_ids);for(size_t i=1;i<ids->length;i++)if(ids->values[i-1]==ids->values[i])valid=false;}
 free(ids);return valid;
}
#endif
