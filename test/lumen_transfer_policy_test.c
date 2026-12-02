/* Exercise the actual pure native destination predicate, including absence. */
#include <assert.h>
#include <stddef.h>
#include <string.h>
#include "sway/tree/lumen_transfer_policy.h"
struct sway_workspace { int identity; };
int main(void) {
 struct sway_workspace a={1},b={2};
 assert(!lumen_transfer_destination_conflicts(NULL,NULL,true));
 assert(!lumen_transfer_destination_conflicts(NULL,&a,true));
 assert(!lumen_transfer_destination_conflicts(&a,NULL,true));
 assert(!lumen_transfer_destination_conflicts(&a,&b,true));
 assert(!lumen_transfer_destination_conflicts(&a,&a,false));
 assert(lumen_transfer_destination_conflicts(&a,&a,true));
 const char *raw="{\"id\":1,\"focus\":[9,8],\"nodes\":[{\"id\":10},{\"id\":11}],\"floating_nodes\":[{\"id\":9,\"rect\":{\"x\":7},\"focused\":false},{\"id\":8,\"rect\":{\"x\":3},\"focused\":true}],\"fact\":\"retained\"}";
 const char *expected="{\"id\":1,\"focus\":[9,8],\"nodes\":[{\"id\":10},{\"id\":11}],\"floating_nodes\":[{\"id\":8,\"rect\":{\"x\":3},\"focused\":true},{\"id\":9,\"rect\":{\"x\":7},\"focused\":false}],\"fact\":\"retained\"}";
 json_object *tree=json_tokener_parse(raw);assert(tree);
 assert(lumen_transfer_normalize(tree));
 assert(!strcmp(json_object_to_json_string_ext(tree,JSON_C_TO_STRING_PLAIN),expected));json_object_put(tree);
 tree=json_tokener_parse("{\"id\":1,\"pid\":19,\"rect\":{\"x\":3,\"y\":4,\"width\":0,\"height\":0},\"lumen_transfer_frame\":\"untrusted\"}");
 assert(tree && lumen_transfer_normalize(tree));json_object *frame=NULL;
 assert(json_object_object_get_ex(tree,"lumen_transfer_frame",&frame) && json_object_get_type(frame)==json_type_array && json_object_array_length(frame)==4);
 assert(json_object_get_int64(json_object_array_get_idx(frame,0))==3 && json_object_get_int64(json_object_array_get_idx(frame,2))==0);json_object_put(tree);
 tree=json_tokener_parse("{\"id\":1,\"pid\":19,\"rect\":{\"x\":3,\"y\":4,\"width\":-1,\"height\":0}}");assert(tree && !lumen_transfer_normalize(tree));json_object_put(tree);
 const char *bad[]={"{\"id\":1,\"floating_nodes\":[{}]}","{\"id\":1,\"floating_nodes\":[{\"id\":8},{\"id\":8}]}","{\"id\":1,\"nodes\":[{\"id\":8}],\"floating_nodes\":[{\"id\":8}]}","{\"id\":1,\"floating_nodes\":[{\"id\":1.0}]}","{\"id\":1,\"floating_nodes\":[{\"id\":9007199254740992}]}","{\"id\":1,\"nodes\":null}"};
 for(size_t i=0;i<sizeof(bad)/sizeof(*bad);i++){tree=json_tokener_parse(bad[i]);assert(tree);assert(!lumen_transfer_normalize(tree));json_object_put(tree);}
 tree=json_object_new_object();json_object_object_add(tree,"id",json_object_new_int(1));
 json_object *children=json_object_new_array();json_object_object_add(tree,"floating_nodes",children);
 for(unsigned i=0;i<8193;i++){json_object *child=json_object_new_object();json_object_object_add(child,"id",json_object_new_int64(i+2));json_object_array_add(children,child);}
 assert(!lumen_transfer_normalize(tree));json_object_put(tree);
 return 0;
}
