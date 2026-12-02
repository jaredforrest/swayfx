#include "sway/tree/lumen_display_spaces.h"
/* Paired full-output placement. Client identity and restore state stay native. */
#include <errno.h>
#include <float.h>
#include <linux/input-event-codes.h>
#include <math.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/types/wlr_xdg_dialog_v1.h>
#include <wlr/config.h>
#if WLR_HAS_XWAYLAND
#include <wlr/xwayland.h>
#endif
#include "sway/commands.h"
#include "sway/config.h"
#include "sway/criteria.h"
#include "sway/desktop/transaction.h"
#include "sway/input/cursor.h"
#include "sway/input/seat.h"
#include "sway/input/input-manager.h"
#include "sway/output.h"
#include "sway/server.h"
#include "sway/tree/arrange.h"
#include "sway/tree/container.h"
#include "sway/tree/lumen_pair.h"
#include "sway/tree/root.h"
#include "sway/tree/view.h"
#include "sway/tree/workspace.h"

struct lumen_pair_member {
 struct sway_container *con;
 struct sway_lumen_placement *restore;
};
struct sway_lumen_pair {
 struct wl_list link;
 struct sway_container *parent;
 struct lumen_pair_member members[2];
 double ratio;
 uint32_t last_click;
 double last_click_x,last_click_y;
};
static struct wl_list pairs = {&pairs,&pairs};
static int changing;
static bool matches(struct sway_container *con, void *data) {return con->node.id==*(uint64_t*)data;}
static struct sway_container *find(uint64_t id) {return root_find_container(matches,&id);}
static bool identity(const char *text,uint64_t *id) {
 if (!text || !*text || *text=='-' || *text=='+') return false;
 char *end;errno=0;unsigned long long value=strtoull(text,&end,10);
 if (errno || *end || !value) return false;
 *id=value;return true;
}
struct dialog_search { struct sway_container *owner; list_t *dialogs; bool any; };
static void collect_dialogs(struct sway_container *con,void *data) {
 struct dialog_search *search=data;
 if(con==search->owner || !con->view || con->node.destroying)return;
 if(con->lumen_pair_dialog_owner==search->owner->node.id){
  if(search->dialogs)list_add(search->dialogs,con);
 } else if(search->owner->view && lumen_view_transient_for(con->view,search->owner->view))search->any=true;
}
static bool owns_untagged_dialog(struct sway_container *con) {
 struct dialog_search search={.owner=con};root_for_each_container(collect_dialogs,&search);return search.any;
}
static int moving_dialogs;
static void follow_dialogs(struct sway_container *owner,struct sway_workspace *target,bool orphan) {
 if(moving_dialogs || !target || !owner->view)return;
 struct dialog_search search={.owner=owner,.dialogs=create_list()};
 root_for_each_container(collect_dialogs,&search);moving_dialogs++;changing++;
 for(int i=0;i<search.dialogs->length;i++){
  struct sway_container *dialog=search.dialogs->items[i];struct sway_workspace *old=dialog->pending.workspace;
  if(orphan)dialog->lumen_pair_dialog_owner=0;
  if(old==target)continue;
  workspace_add_floating(target,dialog);container_floating_move_to_center(dialog);
  if(old && !old->node.destroying)arrange_workspace(old);
 }
 changing--;moving_dialogs--;list_free(search.dialogs);
}
void lumen_pair_follow_dialogs(struct sway_container *con) {follow_dialogs(con,con->pending.workspace,false);}
static bool primary_candidate(struct sway_container *con) {
 if(con->lumen_pair_dialog_owner)return false;
#if WLR_HAS_XWAYLAND
 if(con->view->type==SWAY_VIEW_XWAYLAND){
  struct wlr_xwayland_surface *surface=con->view->wlr_xwayland_surface;
  return surface && !surface->override_redirect && !surface->parent && !surface->modal;
 }
#endif
 if(con->view->type!=SWAY_VIEW_XDG_SHELL)return false;
 struct wlr_xdg_toplevel *top=con->view->wlr_xdg_toplevel;
 if(!top)return false;
 struct wlr_xdg_dialog_v1 *dialog=wlr_xdg_dialog_v1_try_from_wlr_xdg_toplevel(top);
 return !top->parent && !(dialog && dialog->modal);
}
static bool eligible(struct sway_container *con) {
 return con && lumen_display_spaces_pair_allowed(con) && con->view && primary_candidate(con) && !con->node.destroying && con->pending.workspace &&
  !con->scratchpad && !con->lumen_app_hidden && !con->lumen_minimized &&
  !con->lumen_desktop_hidden && !owns_untagged_dialog(con) && container_lumen_action_enabled(con,2);
}
/* Native configure geometry includes decoration. Reserve it for client limits. */
static void limits(struct sway_container *con,double *minimum,double *maximum,
 double *minheight,double *maxheight) {
 view_get_constraints(con->view,minimum,maximum,minheight,maxheight);
 double border=con->pending.border==B_NORMAL ? config->font_height+config->titlebar_v_padding*2 : 0;
 *minimum+=4;*maximum+=4;*minheight+=border+2;*maxheight+=border+2;
}
static bool ratio_range(struct sway_container *left,struct sway_container *right,
 double width,double height,double *low,double *high) {
 if (!eligible(left) || !eligible(right) || left==right || width<=0 || height<=0) return false;
 double amin,amax,ahmin,ahmax,bmin,bmax,bhmin,bhmax;
 limits(left,&amin,&amax,&ahmin,&ahmax);limits(right,&bmin,&bmax,&bhmin,&bhmax);
 if (height<ahmin || height>ahmax || height<bhmin || height>bhmax) return false;
 *low=fmax(amin/width,1-bmax/width);*high=fmin(amax/width,1-bmin/width);
 return *low<=*high && *low>0 && *high<1;
}
static bool pair_ratio(struct sway_lumen_pair *pair,double ratio) {
 double low,high;struct sway_container *parent=pair->parent;
 if (!ratio_range(pair->members[0].con,pair->members[1].con,parent->pending.width,
   parent->pending.height,&low,&high)) return false;
 pair->ratio=fmax(low,fmin(high,ratio));
 pair->members[0].con->width_fraction=pair->ratio;
 pair->members[1].con->width_fraction=1-pair->ratio;
 return true;
}
static void finish_parent(struct sway_lumen_pair *pair) {
 struct sway_container *parent=pair->parent;
 container_end_mouse_operation(parent);
 parent->lumen_pair=NULL;wl_list_remove(&pair->link);free(pair);
 if (!parent->node.destroying) container_reap_empty(parent);
}
static void restore_member(struct lumen_pair_member *member,bool focus) {
 struct sway_container *con=member->con;
 con->lumen_pair=NULL;
 if (!con->node.destroying) container_lumen_restore_snapshot(con,member->restore,focus);
 container_lumen_placement_free(member->restore);member->restore=NULL;
}
static void exit_all(struct sway_lumen_pair *pair) {
 changing++;
 container_fullscreen_disable(pair->parent);
 restore_member(&pair->members[1],false);restore_member(&pair->members[0],true);
 finish_parent(pair);changing--;
}
static void leave(struct sway_container *con,bool restore) {
 struct sway_lumen_pair *pair=con->lumen_pair;
 if (!pair || pair->parent==con) return;
 int index=pair->members[1].con==con;
 struct lumen_pair_member exiting=pair->members[index],survivor=pair->members[1-index];
 struct sway_workspace *space=pair->parent->pending.workspace;
 changing++;
 container_fullscreen_disable(pair->parent);
 con->lumen_pair=NULL;survivor.con->lumen_pair=NULL;
 container_detach(con);container_detach(survivor.con);
 workspace_add_tiling(space,survivor.con);
 survivor.con->lumen_pair_restore=survivor.restore;
 container_set_fullscreen(survivor.con,FULLSCREEN_WORKSPACE);
 if (restore && !con->node.destroying) container_lumen_restore_snapshot(con,exiting.restore,true);
 if(con->node.destroying){
  struct sway_workspace *target=workspace_by_name(exiting.restore->workspace);
  if(!target)target=workspace_create(space->output,exiting.restore->workspace);
  follow_dialogs(con,target,true);
 }
 container_lumen_placement_free(exiting.restore);
 finish_parent(pair);arrange_workspace(space);changing--;
}
void lumen_pair_detach(struct sway_container *con) {
 if (changing || con->lumen_desktop_hidden) return;
 if(con->lumen_pair && lumen_pair_revealed(con))container_lumen_show_desktop(0);
 if (con->lumen_pair && con->lumen_pair->parent!=con) leave(con,false);
 else if (con->lumen_pair && con->node.destroying) exit_all(con->lumen_pair);
 else if (con->lumen_pair_restore && con->pending.workspace) {
  if(con->node.destroying){
   struct sway_workspace *target=workspace_by_name(con->lumen_pair_restore->workspace);
   if(!target)target=workspace_create(con->pending.workspace->output,con->lumen_pair_restore->workspace);
   follow_dialogs(con,target,true);
  }
  container_lumen_placement_free(con->lumen_pair_restore);con->lumen_pair_restore=NULL;
 }
}
bool lumen_pair_revealed(struct sway_container *con) {
 for(struct sway_container *parent=con;parent;parent=parent->pending.parent)if(parent->lumen_desktop_hidden)return true;
 return false;
}
void lumen_pair_prepare_action(struct sway_container *con) {
 if(changing || !con || (!con->lumen_pair && !con->lumen_pair_restore))return;
 if(lumen_pair_revealed(con))container_lumen_show_desktop(0);
 if(con->lumen_pair && con->lumen_pair->parent!=con)leave(con,true);
 else if(con->lumen_pair_restore)lumen_pair_fullscreen(con,FULLSCREEN_NONE);
}
void lumen_pair_restore_revealed(struct sway_container *con,struct sway_lumen_placement *saved) {
 changing++;container_lumen_restore_snapshot(con,saved,false);changing--;
 if(con->pending.workspace)arrange_workspace(con->pending.workspace);
}
void lumen_pair_destroy(struct sway_container *con) {
 if (con->lumen_pair_restore) container_lumen_placement_free(con->lumen_pair_restore);
 con->lumen_pair_restore=NULL;
}
bool lumen_pair_fullscreen(struct sway_container *con,int mode) {
 if (changing || con->lumen_desktop_hidden) return false;
 if (con->lumen_pair) {
  if (con->lumen_pair->parent==con) {if (mode==FULLSCREEN_NONE) exit_all(con->lumen_pair);else return false;}
  else leave(con,true);
  return true;
 }
 if (con->lumen_pair_restore && mode==FULLSCREEN_NONE) {
  struct sway_lumen_placement *restore=con->lumen_pair_restore;con->lumen_pair_restore=NULL;
  changing++;container_fullscreen_disable(con);container_lumen_restore_snapshot(con,restore,true);
  container_lumen_placement_free(restore);changing--;return true;
 }
 return false;
}
/* Relationship hints may change after map. Never retain stale dialog ownership. */
static void refresh_dialog_owner(struct sway_container *con) {
 if(!con->lumen_pair_dialog_owner || !con->view || moving_dialogs)return;
 struct sway_container *old=find(con->lumen_pair_dialog_owner);
 if(!old || !old->view){con->lumen_pair_dialog_owner=0;return;}
 if(old->node.destroying || lumen_view_transient_for(con->view,old->view))return;
 struct sway_container *owner=NULL;
 struct sway_view *parent_view=NULL;int modal=-1;
 if(lumen_view_relationship(con->view,&parent_view,&modal) && parent_view)owner=parent_view->container;
 struct sway_workspace *target=owner?owner->pending.workspace:old->pending.workspace;
 struct sway_lumen_placement *saved=old->lumen_pair_restore;
 if(old->lumen_pair && old->lumen_pair->parent!=old){
  int index=old->lumen_pair->members[1].con==old;saved=old->lumen_pair->members[index].restore;
 }
 if(!owner && saved && target){
  struct sway_workspace *ordinary=workspace_by_name(saved->workspace);
  if(!ordinary)ordinary=workspace_create(target->output,saved->workspace);
  target=ordinary;
 }
 con->lumen_pair_dialog_owner=owner?owner->node.id:0;
 if(target && target!=con->pending.workspace){
  struct sway_workspace *source=con->pending.workspace;changing++;moving_dialogs++;
  workspace_add_floating(target,con);container_floating_move_to_center(con);
  if(source && !source->node.destroying)arrange_workspace(source);
  arrange_workspace(target);moving_dialogs--;changing--;
 }
}
static void collect_tracked_dialogs(struct sway_container *con,void *data) {
 if(con->lumen_pair_dialog_owner && !con->node.destroying)list_add(data,con);
}
void lumen_pair_arrange(struct sway_container *con) {
 if(!changing){
  refresh_dialog_owner(con);
  /* Fullscreen arrangement normally skips the workspace floating list. */
  if(con->lumen_pair || con->lumen_pair_restore){
   list_t *dialogs=create_list();root_for_each_container(collect_tracked_dialogs,dialogs);
   for(int i=0;i<dialogs->length;i++)refresh_dialog_owner(dialogs->items[i]);
   list_free(dialogs);
  }
 }
 if (changing || con->lumen_desktop_hidden || !con->lumen_pair || con->lumen_pair->parent!=con) return;
 struct sway_lumen_pair *pair=con->lumen_pair;
 if(con->pending.children->length!=2 || con->pending.children->items[0]!=pair->members[0].con ||
    con->pending.children->items[1]!=pair->members[1].con || !pair_ratio(pair,pair->ratio)) exit_all(pair);
}
bool lumen_pair_transient(struct sway_view *view,struct sway_container *parent) {
 if(view && parent && parent->lumen_pair_restore && parent->view)return lumen_view_transient_for(view,parent->view);
 struct sway_lumen_pair *pair=parent?parent->lumen_pair:NULL;
 if(!view || !pair || pair->parent!=parent)return false;
 return lumen_view_transient_for(view,pair->members[0].con->view) || lumen_view_transient_for(view,pair->members[1].con->view);
}
struct sway_workspace *lumen_pair_map_workspace(struct sway_view *view,struct sway_workspace *space) {
 if(!space || !space->fullscreen)return space;
 struct sway_container *fullscreen=space->fullscreen;
 struct sway_lumen_pair *pair=fullscreen->lumen_pair;
 struct sway_lumen_placement *restore=pair?pair->members[0].restore:fullscreen->lumen_pair_restore;
 if(!restore)return space;
 if(config->popup_during_fullscreen==POPUP_SMART && lumen_pair_transient(view,fullscreen)){
  struct sway_container *owner=fullscreen;
  if(pair)owner=lumen_view_transient_for(view,pair->members[0].con->view)?pair->members[0].con:pair->members[1].con;
  view->container->lumen_pair_dialog_owner=owner->node.id;
  return space;
 }
 const char *name=restore->workspace;
 struct sway_workspace *target=workspace_by_name(name);
 if(target && target->fullscreen && target->fullscreen->lumen_pair)target=NULL;
 if(!target){
  char *fallback=workspace_by_name(name)?workspace_next_name(space->output->wlr_output->name):NULL;
  target=workspace_create(space->output,fallback?fallback:name);free(fallback);
 }
 if(!target)return space;
 list_t *no_focus=criteria_for_view(view,CT_NO_FOCUS);bool activate=no_focus->length==0;list_free(no_focus);
 if(activate && output_get_active_workspace(space->output)==space)workspace_switch(target);
 return target;
}
static bool create(struct sway_container *left,struct sway_container *right) {
 if (!eligible(left)||!eligible(right)||left->lumen_pair||right->lumen_pair||left->lumen_pair_restore||right->lumen_pair_restore) return false;
 struct sway_workspace *original=left->pending.workspace,*right_space=right->pending.workspace;struct sway_output *output=original->output;
 double low,high;if(!output || !ratio_range(left,right,output->width,output->height,&low,&high))return false;
 struct sway_lumen_pair *pair=calloc(1,sizeof(*pair));if(!pair)return false;
 pair->members[0]=(struct lumen_pair_member){left,container_lumen_snapshot(left)};
 pair->members[1]=(struct lumen_pair_member){right,container_lumen_snapshot(right)};
 if(!pair->members[0].restore||!pair->members[1].restore){container_lumen_placement_free(pair->members[0].restore);container_lumen_placement_free(pair->members[1].restore);free(pair);return false;}
 pair->members[0].restore->fullscreen=FULLSCREEN_NONE;pair->members[1].restore->fullscreen=FULLSCREEN_NONE;
 struct sway_container *parent=container_create(NULL);
 if(!parent){container_lumen_placement_free(pair->members[0].restore);container_lumen_placement_free(pair->members[1].restore);free(pair);return false;}
 char name[96];size_t suffix=0;
 do {snprintf(name,sizeof(name),"paired-%llu-%zu",(unsigned long long)parent->node.id,suffix++);} while(workspace_by_name(name));
 struct sway_workspace *space=workspace_create(output,name);
 if(!space){container_begin_destroy(parent);container_lumen_placement_free(pair->members[0].restore);container_lumen_placement_free(pair->members[1].restore);free(pair);return false;}
 changing++;
 if(left->pending.fullscreen_mode!=FULLSCREEN_NONE)container_fullscreen_disable(left);
 if(right->pending.fullscreen_mode!=FULLSCREEN_NONE)container_fullscreen_disable(right);
 container_detach(left);container_detach(right);
 parent->pending.layout=L_HORIZ;workspace_add_tiling(space,parent);
 container_add_child(parent,left);container_add_child(parent,right);
 parent->pending.width=output->width;parent->pending.height=output->height;
 pair->parent=parent;parent->lumen_pair=pair;left->lumen_pair=pair;right->lumen_pair=pair;
 pair_ratio(pair,.5);wl_list_insert(&pairs,&pair->link);
 container_set_fullscreen(parent,FULLSCREEN_WORKSPACE);workspace_switch(space);
 seat_set_focus(input_manager_current_seat(),&left->node);
 if(!original->node.destroying)arrange_workspace(original);
 if(right_space!=original && !right_space->node.destroying)arrange_workspace(right_space);
 arrange_workspace(space);changing--;return true;
}
static bool replace(struct sway_container *kept,struct sway_container *replacement) {
 struct sway_lumen_pair *pair=kept?kept->lumen_pair:NULL;
 if (!pair || pair->parent==kept || !eligible(replacement) || replacement->lumen_pair || replacement->lumen_pair_restore) return false;
 if(lumen_pair_revealed(kept))container_lumen_show_desktop(0);
 int index=pair->members[0].con==kept ? 1 : 0;
 double low,high;
 struct sway_container *left=index==0?replacement:kept,*right=index==1?replacement:kept;
 if(!ratio_range(left,right,pair->parent->pending.width,pair->parent->pending.height,&low,&high))return false;
 struct sway_lumen_placement *saved=container_lumen_snapshot(replacement);if(!saved)return false;
 saved->fullscreen=FULLSCREEN_NONE;
 struct lumen_pair_member old=pair->members[index];
 struct sway_workspace *replacement_space=replacement->pending.workspace;
 changing++;if(replacement->pending.fullscreen_mode!=FULLSCREEN_NONE)container_fullscreen_disable(replacement);container_detach(replacement);
 restore_member(&old,false);
 pair->members[index]=(struct lumen_pair_member){replacement,saved};replacement->lumen_pair=pair;
 container_insert_child(pair->parent,replacement,index);pair_ratio(pair,pair->ratio);
 seat_set_focus(input_manager_current_seat(),&kept->node);
 if(!replacement_space->node.destroying)arrange_workspace(replacement_space);
 arrange_workspace(pair->parent->pending.workspace);changing--;return true;
}
json_object *lumen_pair_json(struct sway_container *con) {
 json_object *state=json_object_new_object();
 struct sway_lumen_placement *restore=con->lumen_pair_restore;
 if(con->lumen_pair && con->lumen_pair->parent!=con) {
  int index=con->lumen_pair->members[1].con==con;
  restore=con->lumen_pair->members[index].restore;
 }
 json_object_object_add(state,"restore_workspace",restore?json_object_new_string(restore->workspace):NULL);
 json_object_object_add(state,"version",json_object_new_int(1));
 json_object_object_add(state,"eligible",json_object_new_boolean(eligible(con)));
 json_object_object_add(state,"survivor",json_object_new_boolean(con->lumen_pair_restore!=NULL));
 struct sway_lumen_pair *pair=con->lumen_pair;
 if(pair && pair->parent!=con){int index=pair->members[1].con==con;
  json_object_object_add(state,"id",json_object_new_int64(pair->parent->node.id));
  json_object_object_add(state,"partner",json_object_new_int64(pair->members[1-index].con->node.id));
  json_object_object_add(state,"side",json_object_new_string(index?"right":"left"));
  json_object_object_add(state,"ratio",json_object_new_double(pair->ratio));
 }
 return state;
}
struct resize_operation {struct sway_lumen_pair *pair;double original,start_x,start_y;};
static const struct sway_seatop_impl resize_impl;
static void resize_motion(struct sway_seat *seat,uint32_t time) {
 (void)time;struct resize_operation *op=seat->seatop_data;struct sway_container *parent=op->pair->parent;
 if(fabs(seat->cursor->cursor->x-op->start_x)>4 || fabs(seat->cursor->cursor->y-op->start_y)>4)op->pair->last_click=0;
 if(pair_ratio(op->pair,(seat->cursor->cursor->x-parent->pending.x)/parent->pending.width)) {
  arrange_container(parent);transaction_commit_dirty();
 }
}
static void resize_button(struct sway_seat *seat,uint32_t time,struct wlr_input_device *device,uint32_t button,enum wl_pointer_button_state state) {
 (void)time;(void)device;(void)button;(void)state;
 if(!seat->cursor->pressed_button_count)seatop_begin_default(seat);
}
static void resize_unref(struct sway_seat *seat,struct sway_container *con) {
 struct resize_operation *op=seat->seatop_data;
 if(con==op->pair->parent||con==op->pair->members[0].con||con==op->pair->members[1].con)seatop_begin_default(seat);
}
static const struct sway_seatop_impl resize_impl={.pointer_motion=resize_motion,.button=resize_button,.unref=resize_unref};
bool lumen_pair_cancel_resize(struct sway_seat *seat) {
 if(seat->seatop_impl!=&resize_impl)return false;
 struct resize_operation *op=seat->seatop_data;op->pair->last_click=0;pair_ratio(op->pair,op->original);arrange_container(op->pair->parent);seatop_begin_default(seat);transaction_commit_dirty();return true;
}
bool lumen_pair_button(struct sway_seat *seat,uint32_t time,uint32_t button,enum wl_pointer_button_state state) {
 if(button!=BTN_LEFT||state!=WL_POINTER_BUTTON_STATE_PRESSED||server.session_lock.lock||seat->cursor->active_constraint)return false;
 double x=seat->cursor->cursor->x,y=seat->cursor->cursor->y;
 struct sway_lumen_pair *pair;
 wl_list_for_each(pair,&pairs,link){struct sway_container *parent=pair->parent;
  if(!parent->pending.workspace || parent->pending.workspace->fullscreen!=parent ||
    output_get_active_workspace(parent->pending.workspace->output)!=parent->pending.workspace)continue;
  double divider=parent->pending.x+parent->pending.width*pair->ratio;
  if(fabs(x-divider)>6||y<parent->pending.y||y>=parent->pending.y+parent->pending.height)continue;
  if(pair->last_click && time-pair->last_click<300 && fabs(x-pair->last_click_x)<=4 && fabs(y-pair->last_click_y)<=4){pair->last_click=0;pair_ratio(pair,.5);arrange_container(parent);transaction_commit_dirty();return true;}
  pair->last_click=time;pair->last_click_x=x;pair->last_click_y=y;
  struct resize_operation *op=calloc(1,sizeof(*op));if(!op)return true;
  op->pair=pair;op->original=pair->ratio;op->start_x=x;op->start_y=y;seatop_end(seat);seat->seatop_impl=&resize_impl;seat->seatop_data=op;
  wlr_seat_pointer_notify_clear_focus(seat->wlr_seat);return true;
 }
 return false;
}
struct cmd_results *cmd_lumen_pair(int argc,char **argv) {
 if(argc<2)return cmd_results_new(CMD_INVALID,"Select exact paired window identities");
 uint64_t first;if(!identity(argv[1],&first))return cmd_results_new(CMD_INVALID,"Invalid window identity");
 struct sway_container *con=find(first);bool ok=false;
 if(argc==3 && (!strcmp(argv[0],"create")||!strcmp(argv[0],"replace"))){uint64_t second;
  if(!identity(argv[2],&second))return cmd_results_new(CMD_INVALID,"Invalid partner identity");
  ok=!strcmp(argv[0],"create")?create(con,find(second)):replace(con,find(second));
 }else if(argc==2&&!strcmp(argv[0],"leave")&&con){
  if((con->lumen_pair || con->lumen_pair_restore) && lumen_pair_revealed(con))container_lumen_show_desktop(0);
  if(con->lumen_pair&&con->lumen_pair->parent!=con){leave(con,true);ok=true;}
  else if(con->lumen_pair_restore)ok=lumen_pair_fullscreen(con,FULLSCREEN_NONE);
 }else if(argc==2&&!strcmp(argv[0],"swap")&&con&&con->lumen_pair&&con->lumen_pair->parent!=con){
  if(lumen_pair_revealed(con))container_lumen_show_desktop(0);
  struct sway_lumen_pair *pair=con->lumen_pair;struct lumen_pair_member old=pair->members[0];pair->members[0]=pair->members[1];pair->members[1]=old;
  void *child=pair->parent->pending.children->items[0];pair->parent->pending.children->items[0]=pair->parent->pending.children->items[1];pair->parent->pending.children->items[1]=child;
  pair_ratio(pair,pair->ratio);arrange_container(pair->parent);ok=true;
 }else if(argc==3&&!strcmp(argv[0],"ratio")&&con&&con->lumen_pair&&con->lumen_pair->parent!=con){
  char *end;errno=0;double value=strtod(argv[2],&end);
  if(!errno&&!*end&&isfinite(value)&&value>0&&value<1){if(lumen_pair_revealed(con))container_lumen_show_desktop(0);ok=pair_ratio(con->lumen_pair,value);if(ok)arrange_container(con->lumen_pair->parent);}
 }
 if(!ok)return cmd_results_new(CMD_INVALID,"The selected windows cannot perform this paired layout action");
 transaction_commit_dirty();return cmd_results_new(CMD_SUCCESS,NULL);
}
