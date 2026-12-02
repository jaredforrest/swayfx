/* Captured transfer preflight and dispatch share one compositor callback. */
#include <inttypes.h>
#include <json.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wlr/types/wlr_ext_foreign_toplevel_list_v1.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/types/wlr_xdg_dialog_v1.h>
#include "sway/commands.h"
#include "sway/config.h"
#include "sway/server.h"
#include "sway/ipc-json.h"
#include "sway/desktop/transaction.h"
#include "sway/input/input-manager.h"
#include "sway/input/seat.h"
#include "sway/tree/root.h"
#include "sway/tree/container.h"
#include "sway/tree/view.h"
#include "sway/tree/workspace.h"
#include "sway/output.h"
#include "sway/tree/arrange.h"
#include "sway/tree/lumen_transfer_policy.h"
#include "sway/tree/lumen_groups.h"
#if WLR_HAS_XWAYLAND
#include <wlr/xwayland.h>
#endif
#define WIRE_LIMIT 2048U
#define ID_LIMIT UINT64_C(9007199254740991)
extern bool lumen_guard_topology_digest(json_object *tree,unsigned char digest[32]);
extern void lumen_space_transfer_move(struct sway_container *con,struct sway_workspace *target);
static bool transfer_digest(json_object *tree,unsigned char digest[32]) {
 unsigned char bounded[32];
 return lumen_guard_topology_digest(tree,bounded) && lumen_transfer_normalize(tree) && lumen_guard_topology_digest(tree,digest);
}
bool lumen_space_transfer_wire_ready(void) {
 static bool verified;
 if (verified) return true;
 if(!lumen_focus_guard_wire_ready())return false;
 json_object *tree=json_tokener_parse("{\"id\":1,\"type\":\"root\",\"nodes\":[{\"id\":4,\"type\":\"workspace\",\"focus\":[9,8],\"nodes\":[{\"id\":10},{\"id\":11}],\"floating_nodes\":[{\"id\":9,\"focused\":false},{\"id\":8,\"focused\":true}]}]}");
 if(!tree)return false;
 unsigned char digest[32];bool ready=transfer_digest(tree,digest);json_object_put(tree);
 char hex[65];if(ready){for(unsigned i=0;i<32;i++)snprintf(hex+i*2,3,"%02x",digest[i]);}
 if(!ready || strcmp(hex,"861cab3b9443f4463db768e0e01dbe76425534531e1910500191634187f80850"))return false;
 tree=json_tokener_parse("{\"id\":1,\"type\":\"con\",\"pid\":19,\"rect\":{\"x\":3,\"y\":4,\"width\":0,\"height\":0},\"lumen_transfer_frame\":\"untrusted\"}");
 if(!tree)return false;
 ready=transfer_digest(tree,digest);json_object_put(tree);
 if(ready){for(unsigned i=0;i<32;i++)snprintf(hex+i*2,3,"%02x",digest[i]);}
 return verified = ready && !strcmp(hex,"d827ac360164dfb9c15fb63c81809e6448f38e7428b2d120f33e622667f25e1e");
}
struct input {const unsigned char *next,*end;bool failed;};
static const unsigned char *take(struct input *r,size_t length){
 if(r->failed || length>(size_t)(r->end-r->next)){r->failed=true;return NULL;}
 const unsigned char *value=r->next;r->next+=length;return value;
}
static uint64_t number(struct input *r,unsigned length){
 const unsigned char *bytes=take(r,length);uint64_t value=0;
 if(bytes){for(unsigned i=0;i<length;i++)value=(value<<8)|bytes[i];}
 return value;
}
static bool valid_text(const unsigned char *bytes,size_t length){
 if(!bytes || !length)return false;
 for(size_t i=0;i<length;){
  uint32_t c=bytes[i++],minimum=0;unsigned trailing=0;
  if(c<32 || c==127)return false;
  if(c<128)continue;
  if((c&0xe0)==0xc0){c&=0x1f;trailing=1;minimum=0x80;}
  else if((c&0xf0)==0xe0){c&=0x0f;trailing=2;minimum=0x800;}
  else if((c&0xf8)==0xf0){c&=0x07;trailing=3;minimum=0x10000;}
  else return false;
  if(trailing>length-i)return false;
  while(trailing--){unsigned char next=bytes[i++];if((next&0xc0)!=0x80)return false;c=(c<<6)|(next&0x3f);}
  if(c<minimum || c>0x10ffff || (c>=0xd800 && c<=0xdfff) || (c>=0x80 && c<=0x9f))return false;
 }return true;
}
static bool con_id(struct sway_container *con,void *id){return con->node.id==*(uint64_t *)id;}
static bool output_id(struct sway_output *output,void *id){return output->node.id==*(uint64_t *)id;}
static json_object *field(json_object *object,const char *name){json_object *value=NULL;json_object_object_get_ex(object,name,&value);return value;}
static bool managed_role(struct sway_view *view){
 if(!view)return false;
 if(view->type==SWAY_VIEW_XDG_SHELL)return view->wlr_xdg_toplevel!=NULL;
#if WLR_HAS_XWAYLAND
 if(view->type==SWAY_VIEW_XWAYLAND)return view->wlr_xwayland_surface && !view->wlr_xwayland_surface->override_redirect;
#endif
 return false;
}
static struct sway_view *protocol_parent(struct sway_view *view){
 if(view->type==SWAY_VIEW_XDG_SHELL){struct wlr_xdg_toplevel *top=view->wlr_xdg_toplevel;return top && top->parent?view_from_wlr_xdg_surface(top->parent->base):NULL;}
#if WLR_HAS_XWAYLAND
 if(view->type==SWAY_VIEW_XWAYLAND){struct wlr_xwayland_surface *surface=view->wlr_xwayland_surface;return surface && surface->parent?view_from_wlr_xwayland_surface(surface->parent):NULL;}
#endif
 return NULL;
}
struct family {struct sway_container *members[16];double x[16],y[16];unsigned depth[16],count;bool invalid;};
static bool family_eligible(struct sway_container *con,struct sway_container *source){
 if(!con || con->node.destroying || !con->view || !con->view->surface || !managed_role(con->view) ||
    con->view->pid<2 || con->view->pid>INT32_MAX || !con->view->ext_foreign_toplevel ||
    !con->view->ext_foreign_toplevel->identifier || !*con->view->ext_foreign_toplevel->identifier ||
    (con!=source && !container_is_floating(con)) || con->pending.workspace!=source->pending.workspace ||
    !lumen_groups_visible(con) || con->lumen_pair || con->lumen_pair_restore || con->lumen_pair_dialog_owner || con->lumen_filled ||
    con->lumen_minimized || con->lumen_app_hidden || con->lumen_hidden || con->lumen_desktop_hidden ||
    container_is_fullscreen_or_child(con) || container_is_sticky_or_child(con) ||
    con->pending.width<=0 || con->pending.height<=0)return false;
 struct sway_view *parent=NULL;int modal=-1;
 return lumen_view_relationship(con->view,&parent,&modal) && modal!=1;
}
static void collect_family(struct sway_container *other,void *data){
 struct family *family=data;if(family->invalid || other->node.destroying || !managed_role(other->view))return;
 for(unsigned i=0;i<family->count;i++)if(family->members[i]==other)return;
 struct sway_view *parent=protocol_parent(other->view);
 for(unsigned i=0;i<family->count;i++)if(parent==family->members[i]->view){
  if(family->count>=16 || family->depth[i]>=15 || !family_eligible(family->members[0],family->members[0]) || !family_eligible(other,family->members[0])){family->invalid=true;return;}
  unsigned slot=family->count++;family->members[slot]=other;family->depth[slot]=family->depth[i]+1;return;
 }
}
static bool projection_retained(struct sway_container *con){
 json_object *observed=ipc_json_describe_node(&con->node),*projection=field(observed,"lumen_all_desktops");
 json_object *enabled=field(projection,"enabled"),*version=field(projection,"version");
 bool clear=!projection || (json_object_get_type(projection)==json_type_object && version && json_object_get_type(version)==json_type_int && json_object_get_int64(version)==1 && enabled && json_object_get_type(enabled)==json_type_boolean && !json_object_get_boolean(enabled));
 json_object_put(observed);return !clear;
}
struct boundaries {struct sway_container *source;struct sway_workspace *destination;bool invalid;};
static void boundary(struct sway_container *other,void *data){
 struct boundaries *b=data;
 if(!other->view || other->node.destroying)return;
 if(lumen_transfer_destination_conflicts(b->destination,other->pending.workspace,other->pending.fullscreen_mode!=FULLSCREEN_NONE || other->lumen_pair || other->lumen_pair_restore))b->invalid=true;
}
static struct cmd_results *reject(void){return cmd_results_new(CMD_FAILURE,"LST_REJECTED: captured transfer changed before mutation");}
static struct cmd_results *changed(const char *part){return cmd_results_new(CMD_FAILURE,"LST_REJECTED: captured %s changed before mutation",part);}
struct cmd_results *cmd_lumen_space_transfer(int argc,char **argv){
 if(argc!=1 || !lumen_space_transfer_wire_ready() || server.session_lock.lock || root->fullscreen_global || !node_next_id() || node_next_id()>ID_LIMIT)return reject();
 size_t encoded=strlen(argv[0]);if(!encoded || encoded>WIRE_LIMIT*2 || encoded%2)return reject();
 unsigned char raw[WIRE_LIMIT];
 for(size_t i=0;i<encoded;i++){
  unsigned char c=(unsigned char)argv[0][i];unsigned value;
  if(c>='0' && c<='9')value=c-'0';else if(c>='a' && c<='f')value=c-'a'+10;else return reject();
  if(i%2)raw[i/2]|=value;else raw[i/2]=(unsigned char)(value<<4);
 }
 struct input r={.next=raw,.end=raw+encoded/2};
 const unsigned char *magic=take(&r,4),*digest=take(&r,32),*session=take(&r,16);
 uint64_t generation=number(&r,8),source_id=number(&r,8),pid=number(&r,4),foreign_length=number(&r,4);
 if(!magic || memcmp(magic,"LST3",4) || !source_id || source_id>ID_LIMIT || pid<2 || pid>INT32_MAX || !foreign_length || foreign_length>256)return reject();
 const unsigned char *foreign=take(&r,(size_t)foreign_length);
 uint64_t source_workspace=number(&r,8),source_output=number(&r,8);
 int32_t rectangle[4];for(unsigned i=0;i<4;i++)rectangle[i]=(int32_t)(uint32_t)number(&r,4);
 uint64_t target_id=number(&r,8),target_output=number(&r,8),name_length=number(&r,4);
 if(!source_workspace || source_workspace>ID_LIMIT || !source_output || source_output>ID_LIMIT || target_id>ID_LIMIT || !target_output || target_output>ID_LIMIT || !name_length || name_length>512 || rectangle[2]<=0 || rectangle[3]<=0)return reject();
 const unsigned char *name=take(&r,(size_t)name_length);
 if(r.failed || r.next!=r.end || !valid_text(name,(size_t)name_length) || !valid_text(foreign,(size_t)foreign_length))return reject();
 char target_name[513];memcpy(target_name,name,name_length);target_name[name_length]=0;
 struct sway_container *source=root_find_container(con_id,&source_id);
 if(!source || source->node.destroying || !source->view || !source->view->surface || !managed_role(source->view) ||
    (uint64_t)source->view->pid!=pid || !source->view->ext_foreign_toplevel || !source->pending.workspace ||
    source->pending.workspace->node.id!=source_workspace || !source->pending.workspace->output || source->pending.workspace->output->node.id!=source_output ||
    protocol_parent(source->view) || !lumen_groups_visible(source) || source->lumen_pair || source->lumen_pair_restore || source->lumen_pair_dialog_owner || source->lumen_filled ||
    source->lumen_minimized || source->lumen_app_hidden || source->lumen_hidden || source->lumen_desktop_hidden ||
    container_is_fullscreen_or_child(source) || container_is_sticky_or_child(source))return changed("source identity or placement");
 const char *identifier=source->view->ext_foreign_toplevel->identifier;
 struct sway_view *parent=NULL;int modal=-1;
 if(!lumen_view_relationship(source->view,&parent,&modal) || parent || modal==1)return reject();
 if(!identifier || strlen(identifier)!=foreign_length || memcmp(identifier,foreign,foreign_length))return reject();
 struct sway_output *output=root_find_output(output_id,&target_output);
 if(!output || output->node.destroying || !output->enabled)return reject();
 struct sway_workspace *target=workspace_by_name(target_name);
 if(target_id ? (!target || target->node.id!=target_id || target->node.destroying || target->output!=output) : target!=NULL)return reject();
 if(target==source->pending.workspace)return reject();
 if(target && target->fullscreen)return changed("full-screen destination");
 struct family family={.members={source},.count=1};
 for(unsigned pass=0;pass<16;pass++){unsigned count=family.count;root_for_each_container(collect_family,&family);if(family.invalid)return changed("unsupported or excessive window family");if(count==family.count)break;}
 for(unsigned i=0;i<family.count;i++){family.x[i]=family.members[i]->pending.x;family.y[i]=family.members[i]->pending.y;}
 for(unsigned i=0;i<family.count;i++)if(projection_retained(family.members[i]))return changed("retained all-desktop presentation");
 struct boundaries bounds={.source=source,.destination=target};root_for_each_container(boundary,&bounds);if(bounds.invalid)return changed("source or destination family");
 json_object *tree=ipc_json_describe_node_recursive(&root->node);unsigned char actual[32];
 bool accepted=transfer_digest(tree,actual) && digest && !memcmp(actual,digest,32);
 if(!accepted){json_object_put(tree);return changed("native topology");}
 json_object *display=field(tree,"display_spaces"),*native_session=field(display,"session"),*native_generation=field(display,"generation");
 char expected_session[33],expected_generation[32];for(unsigned i=0;i<16;i++)snprintf(expected_session+i*2,3,"%02x",session[i]);
 snprintf(expected_generation,sizeof(expected_generation),"%" PRIu64,generation);
 accepted=accepted && native_session && native_generation && !strcmp(json_object_get_string(native_session),expected_session) && !strcmp(json_object_get_string(native_generation),expected_generation);
 json_object_put(tree);
 json_object *observed=ipc_json_describe_node(&source->node),*rect=field(observed,"rect");const char *keys[]={"x","y","width","height"};
 for(unsigned i=0;i<4;i++)if(!field(rect,keys[i]) || json_object_get_int64(field(rect,keys[i]))!=rectangle[i])accepted=false;
 json_object_put(observed);if(!accepted)return reject();
 /* All refusal paths end above. A missing captured slot is allocated once;
  * the native move primitive has no recoverable failure after allocation. */
 if(!target){target=workspace_create(output,target_name);if(!target)return cmd_results_new(CMD_FAILURE,"LST_REJECTED: destination allocation failed before move");}
 struct sway_workspace *origin=source->pending.workspace;
 struct sway_container *origin_parent=source->pending.parent;
 lumen_space_transfer_move(source,target);
 double dx=source->pending.x-family.x[0],dy=source->pending.y-family.y[0];
 for(unsigned i=1;i<family.count;i++){
  struct sway_container *child=family.members[i];lumen_space_transfer_move(child,target);
  container_floating_translate(child,family.x[i]+dx-child->pending.x,family.y[i]+dy-child->pending.y);
 }
 /* Repair only this family's active or layer-return focus after every member
  * has left. Raw history updates preserve the layer's actual keyboard input. */
 struct sway_seat *seat;
 wl_list_for_each(seat,&server.input->seats,link){
  struct sway_node *focus=seat_get_focus(seat);
  bool layer_return=!focus && seat->focused_layer;
  if(layer_return)focus=seat_get_focus_inactive(seat,&root->node);
  for(unsigned i=0;focus && i<family.count;i++){
   if(focus==&family.members[i]->node){
    struct sway_node *next=seat_get_focus_inactive(seat,&origin->node);
    if(layer_return){
     if(next && next->type==N_CONTAINER){
      struct sway_container *parent=next->sway_container->pending.parent;
      while(parent){seat_set_raw_focus(seat,&parent->node);parent=parent->pending.parent;}
     }
     seat_set_raw_focus(seat,&origin->node);
     if(next && next->type==N_CONTAINER)seat_set_raw_focus(seat,next);
    }else seat_set_focus(seat,next);
    break;
   }
  }
 }
 if(origin_parent)container_reap_empty(origin_parent);
 else workspace_consider_destroy(origin);
 arrange_workspace(target);transaction_commit_dirty();
 return cmd_results_new(CMD_SUCCESS,NULL);
}
