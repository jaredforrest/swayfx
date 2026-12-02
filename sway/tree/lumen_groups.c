#include "sway/tree/lumen_display_spaces.h"
/* Independent scene visibility; never changes document placement or hide reasons. */
#include <errno.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <wlr/types/wlr_xdg_shell.h>
#include "sway/commands.h"
#include "sway/desktop/transaction.h"
#include "sway/input/input-manager.h"
#include "sway/input/seat.h"
#include "sway/server.h"
#include "sway/output.h"
#include "sway/tree/container.h"
#include "sway/tree/lumen_groups.h"
#include "sway/tree/root.h"
#include "sway/tree/view.h"
#include "sway/tree/workspace.h"

#define GROUP_LIMIT 256
struct group {
 uint64_t id, workspace, recent;
 size_t members;
 bool selected;
};
static struct group groups[GROUP_LIMIT];
static bool enabled, changing, one_at_a_time;
static uint64_t revision, counter, next_id, focus_counter;

static bool con_id(struct sway_container *con, void *data) {
 return !con->node.destroying && con->node.id == *(uint64_t *)data;
}
static bool ws_id(struct sway_workspace *ws, void *data) {
 return !ws->node.destroying && ws->node.id == *(uint64_t *)data;
}
static struct sway_workspace *workspace(uint64_t id) {
 return root_find_workspace(ws_id, &id);
}
static struct group *find(uint64_t id) {
 for (size_t i = 0; i < GROUP_LIMIT; i++) if (groups[i].id == id && id) return &groups[i];
 return NULL;
}
static struct sway_container *parent(struct sway_container *con) {
 struct sway_view *owner = NULL;
 int modal;
 if (!con->view || !lumen_view_relationship(con->view, &owner, &modal)) return NULL;
 return owner ? owner->container : NULL;
}
static bool supported_view(struct sway_container *con) {
 if (!con->view || con->node.destroying || con->view->pid <= 0) return false;
 struct sway_view *owner = NULL;
 int modal;
 if (!lumen_view_relationship(con->view, &owner, &modal)) return false;
#if WLR_HAS_XWAYLAND
 if (con->view->type == SWAY_VIEW_XWAYLAND) return true;
#endif
 if (con->view->type != SWAY_VIEW_XDG_SHELL) return false;
 const char *app = view_get_app_id(con->view);
 return !app || strcmp(app, "org.quickshell") != 0;
}
static bool eligible(struct sway_container *con) {
 return supported_view(con) && con->pending.workspace &&
     !con->pending.workspace->node.destroying && !container_is_sticky_or_child(con);
}
struct suspension {struct sway_workspace *ws; bool suspended;};
static void suspension_check(struct sway_container *con, void *data) {
 struct suspension *s = data;
 if (con->pending.workspace == s->ws &&
     (con->pending.fullscreen_mode != FULLSCREEN_NONE || con->lumen_pair || con->lumen_pair_restore)) s->suspended = true;
 if (con->lumen_desktop_hidden && !strcmp(con->lumen_desktop_hidden->workspace, s->ws->name)) s->suspended = true;
}
static bool suspended(uint64_t id) {
 if(!lumen_display_spaces_separate())return true;
 struct suspension s = {.ws = workspace(id)};
 if (!s.ws || !s.ws->output || root->fullscreen_global) return true;
 root_for_each_container(suspension_check, &s);
 return s.suspended;
}
static struct group *allocate(uint64_t ws) {
 for (size_t i = 0; i < GROUP_LIMIT; i++) if (!groups[i].id) {
  groups[i] = (struct group){.id = ++next_id, .workspace = ws, .recent = ++counter};
  revision++;
  return &groups[i];
 }
 return NULL;
}
static void select_group(struct group *target) {
 if (target->selected) return;
 for (size_t i = 0; i < GROUP_LIMIT; i++) if (groups[i].workspace == target->workspace) groups[i].selected = false;
 target->selected = true; target->recent = ++counter; revision++;
}
static void reconcile_member(struct sway_container *con, void *data) {
 (void)data;
 struct group *g = find(con->lumen_group_id);
 if (g && !workspace(g->workspace)) {con->lumen_group_id = 0; g = NULL; revision++;}
 if (!eligible(con)) {
  /* Scratchpad members retain their identity without gaining visibility. */
  if (g && supported_view(con) && !con->pending.workspace) g->members++;
  else if (con->lumen_group_id) {con->lumen_group_id = 0; revision++;}
  return;
 }
 struct sway_container *owner = parent(con);
 if (owner) return; /* Parents are assigned before descendants in a second pass. */
 if (!g || g->workspace != con->pending.workspace->node.id) {
  g = allocate(con->pending.workspace->node.id);
  con->lumen_group_id = g ? g->id : 0;
 }
 if (g) g->members++;
}
static void reconcile_child(struct sway_container *con, void *data) {
 (void)data;
 if (!eligible(con)) return;
 struct sway_container *owner = parent(con);
 if (!owner) return;
 unsigned depth = 0;
 while (parent(owner) && depth++ < 64) owner = parent(owner);
 struct group *g = depth < 64 ? find(owner->lumen_group_id) : NULL;
 if (g && g->workspace != con->pending.workspace->node.id) g = NULL;
 if (con->lumen_group_id != (g ? g->id : 0)) {con->lumen_group_id = g ? g->id : 0; revision++;}
 if (g) g->members++;
}
void lumen_groups_reconcile(void) {
 if (!enabled || changing) return;
 changing = true;
 for (size_t i = 0; i < GROUP_LIMIT; i++) groups[i].members = 0;
 root_for_each_container(reconcile_member, NULL);
 root_for_each_container(reconcile_child, NULL);
 for (size_t i = 0; i < GROUP_LIMIT; i++) if (groups[i].id && !groups[i].members) {groups[i] = (struct group){0}; revision++;}
 for (size_t i = 0; i < GROUP_LIMIT; i++) if (groups[i].id) {
  bool selected = false;
  for (size_t j = 0; j < GROUP_LIMIT; j++) if (groups[j].workspace == groups[i].workspace && groups[j].selected) selected = true;
  if (!selected) select_group(&groups[i]);
 }
 changing = false;
}
static struct sway_container *presentation_owner(struct sway_container *con) {
 unsigned depth = 0;
 while (parent(con) && depth++ < 64) con = parent(con);
 return depth < 64 ? con : NULL;
}
static bool same_application(struct sway_container *a, struct sway_container *b) {
 if (a == b) return true;
 if (!a->view || !b->view || a->view->type != b->view->type) return false;
 const char *left = NULL, *right = NULL;
 if (a->view->type == SWAY_VIEW_XDG_SHELL) {
  left = view_get_app_id(a->view); right = view_get_app_id(b->view);
#if WLR_HAS_XWAYLAND
 } else if (a->view->type == SWAY_VIEW_XWAYLAND) {
  left = view_get_class(a->view); right = view_get_class(b->view);
#endif
 }
 return left && *left && right && *right && !strcmp(left, right);
}
struct presentation_candidate {struct sway_container *owner, *winner;};
static void presentation_candidate(struct sway_container *con, void *data) {
 struct presentation_candidate *p = data;
 if (!eligible(con) || parent(con) || con->lumen_group_id != p->owner->lumen_group_id ||
     con->lumen_app_hidden || con->lumen_minimized || !same_application(con, p->owner)) return;
 if (!p->winner || con->lumen_group_focus > p->winner->lumen_group_focus ||
     (con->lumen_group_focus == p->winner->lumen_group_focus && con->node.id < p->winner->node.id)) p->winner = con;
}
bool lumen_groups_visible(struct sway_container *con) {
 if (!enabled || !con || server.session_lock.lock) return true;
 struct group *g = find(con->lumen_group_id);
 if (!g || suspended(g->workspace)) return true;
 if (!g->selected) return false;
 if (!one_at_a_time) return true;
 struct sway_container *owner = presentation_owner(con);
 if (!owner || !eligible(owner)) return true;
 struct presentation_candidate p = {.owner = owner};
 root_for_each_container(presentation_candidate, &p);
 return !p.winner || p.winner == owner;
}
static void mask(struct sway_container *con, void *data) {
 (void)data;
 if (con->scene_tree && !lumen_groups_visible(con)) wlr_scene_node_set_enabled(&con->scene_tree->node, false);
}
void lumen_groups_mask(void) {root_for_each_container(mask, NULL);}
static void close_outgoing_popup(struct sway_container *con, void *data) {
 (void)data;
 if (con->view && !lumen_groups_visible(con)) view_close_popups(con->view);
}
void lumen_groups_focus(struct sway_container *con) {
 if (changing || server.session_lock.lock) return;
 struct sway_container *owner = presentation_owner(con);
 if (owner && eligible(owner)) owner->lumen_group_focus = ++focus_counter;
 if (!enabled) return;
 lumen_groups_reconcile();
 struct group *g = find(con->lumen_group_id);
 if (g && !g->selected && !suspended(g->workspace)) {
  select_group(g); root_for_each_container(close_outgoing_popup, NULL);
  node_set_dirty(&root->node);
 }
 if (g && one_at_a_time && !suspended(g->workspace) && owner && eligible(owner)) {
  revision++;
  root_for_each_container(close_outgoing_popup, NULL); node_set_dirty(&root->node);
 }
}
static bool number(const char *text, uint64_t *value) {
 if (!text || !*text || *text == '-' || *text == '+') return false;
 for (const char *p = text; *p; p++) if (*p < '0' || *p > '9') return false;
 errno = 0; char *end; *value = strtoull(text, &end, 10);
 return !errno && !*end;
}
static void clear_member(struct sway_container *con, void *data) {(void)data; con->lumen_group_id = 0;}
struct focus_candidate {struct group *group; struct sway_container *con;};
static void candidate(struct sway_container *con, void *data) {
 struct focus_candidate *f = data;
 if (!one_at_a_time) {
  if (!f->con && con->lumen_group_id == f->group->id && eligible(con) && !con->lumen_app_hidden && !con->lumen_minimized) f->con = con;
  return;
 }
 if (con->lumen_group_id != f->group->id || !eligible(con) || parent(con) ||
     con->lumen_app_hidden || con->lumen_minimized || !lumen_groups_visible(con)) return;
 if (!f->con || con->lumen_group_focus > f->con->lumen_group_focus ||
     (con->lumen_group_focus == f->con->lumen_group_focus && con->node.id < f->con->node.id)) f->con = con;
}
static void focus_selected(struct group *g) {
 struct focus_candidate f = {.group = g}; root_for_each_container(candidate, &f);
 struct sway_seat *seat = input_manager_current_seat();
 if (f.con) seat_set_focus_container(seat, f.con);
 else {struct sway_workspace *ws = workspace(g->workspace); if (ws) seat_set_focus_workspace(seat, ws);}
}
static void repair_focus(struct group *g) {
 struct sway_container *focused = seat_get_focused_container(input_manager_current_seat());
 /* Unrelated shell controls keep their key focus during membership edits. */
 if (focused && !lumen_groups_visible(focused)) focus_selected(g);
}
struct cmd_results *lumen_groups_command(int argc, char **argv) {
 uint64_t expected;
 lumen_groups_reconcile();
 if (argc < 2 || !number(argv[0], &expected) || expected != revision)
  return cmd_results_new(CMD_INVALID, "Window groups changed; refresh before acting");
 if (server.session_lock.lock) return cmd_results_new(CMD_INVALID, "Window groups are unavailable while locked");
 const char *action = argv[1];
 if (argc == 3 && !strcmp(action, "mode")) {
  if (strcmp(argv[2], "all_together") && strcmp(argv[2], "one_at_a_time")) return cmd_results_new(CMD_INVALID, "Invalid window presentation mode");
  bool value = !strcmp(argv[2], "one_at_a_time");
  if (one_at_a_time != value) {one_at_a_time = value; revision++;}
 } else if (argc == 2 && (!strcmp(action, "on") || !strcmp(action, "off"))) {
  bool value = !strcmp(action, "on");
  if (value && !lumen_display_spaces_separate()) return cmd_results_new(CMD_INVALID, "Window groups require separate display spaces");
  if (enabled != value) {
   enabled = value; revision++;
   if (!value) {memset(groups, 0, sizeof(groups)); root_for_each_container(clear_member, NULL);}
   else {lumen_groups_reconcile(); struct sway_container *con = seat_get_focused_container(input_manager_current_seat()); if (con) lumen_groups_focus(con);}
  }
 } else {
  if (!enabled) return cmd_results_new(CMD_INVALID, "Enable window groups first");
  uint64_t gid;
  if (argc < 3 || !number(argv[2], &gid)) return cmd_results_new(CMD_INVALID, "Invalid group target");
  struct group *g = find(gid);
  if (!g || suspended(g->workspace)) return cmd_results_new(CMD_INVALID, "Group is unavailable in the current presentation");
  if ((argc == 8 && !strcmp(action, "add-scoped")) || (argc == 7 && !strcmp(action, "remove-scoped"))) {
   uint64_t wid, cid, pid, source_id = 0;
   struct sway_output *output = output_by_name_or_id(argv[4]);
   if (!number(argv[3], &wid) || wid != g->workspace || !output ||
       output_get_active_workspace(output) != workspace(wid) || workspace(wid)->output != output ||
       !number(argv[5], &cid) || !number(argv[6], &pid) ||
       (argc == 8 && !number(argv[7], &source_id)))
    return cmd_results_new(CMD_INVALID, "The captured group desktop or output changed");
   if (argc == 7) source_id = gid;
   struct sway_container *con = root_find_container(con_id, &cid);
   struct group *source = find(source_id);
   if (!con || !source || source->workspace != wid || con->lumen_group_id != source_id ||
       !con->view || (uint64_t)con->view->pid != pid || (argc == 8 && source_id == gid))
    return cmd_results_new(CMD_INVALID, "The captured source membership changed");
   char *next[] = {argv[0], argc == 8 ? "add" : "remove", argv[2], argv[5], argv[6]};
   return lumen_groups_command(5, next);
  } else if (argc == 5 && !strcmp(action, "select-scoped")) {
   uint64_t wid;
   struct sway_output *output = output_by_name_or_id(argv[4]);
   if (!number(argv[3], &wid) || wid != g->workspace || !output ||
       output_get_active_workspace(output) != workspace(wid) || workspace(wid)->output != output)
    return cmd_results_new(CMD_INVALID, "The selected desktop or output changed; refresh before acting");
   select_group(g); focus_selected(g);
  } else if (argc == 3 && !strcmp(action, "select")) {select_group(g); focus_selected(g);}
  else if (argc == 5 && (!strcmp(action, "add") || !strcmp(action, "remove"))) {
   uint64_t cid, pid;
   if (!number(argv[3], &cid) || !number(argv[4], &pid)) return cmd_results_new(CMD_INVALID, "Invalid exact window identity");
   struct sway_container *con = root_find_container(con_id, &cid);
   if (!con || !eligible(con) || parent(con) || (uint64_t)con->view->pid != pid ||
       con->pending.workspace->node.id != g->workspace || suspended(g->workspace))
    return cmd_results_new(CMD_INVALID, "Window target changed or has unsupported ownership");
   if (!strcmp(action, "remove")) {
    if (con->lumen_group_id != g->id) return cmd_results_new(CMD_INVALID, "Window is not a member of the captured group");
    struct group *fresh = allocate(g->workspace);
    if (!fresh) return cmd_results_new(CMD_INVALID, "Window group limit reached");
    con->lumen_group_id = fresh->id; select_group(fresh); repair_focus(fresh);
   } else {con->lumen_group_id = g->id; select_group(g); repair_focus(g);}
   revision++; lumen_groups_reconcile();
  } else return cmd_results_new(CMD_INVALID, "Invalid window group action");
 }
 root_for_each_container(close_outgoing_popup, NULL);
 node_set_dirty(&root->node); transaction_commit_dirty();
 return cmd_results_new(CMD_SUCCESS, NULL);
}
struct member_json {json_object *array; uint64_t id;};
static void append_member(struct sway_container *con, void *data) {
 struct member_json *m = data;
 if (con->lumen_group_id != m->id || !con->view || con->node.destroying) return;
 json_object *row = json_object_new_object();
 json_object_object_add(row, "id", json_object_new_int64(con->node.id));
 json_object_object_add(row, "pid", json_object_new_int64(con->view->pid));
 json_object_object_add(row, "group_hidden", json_object_new_boolean(!lumen_groups_visible(con)));
 json_object_array_add(m->array, row);
}
json_object *lumen_groups_json(void) {
 lumen_groups_reconcile();
 json_object *state = json_object_new_object(), *items = json_object_new_array();
 json_object_object_add(state, "version", json_object_new_int(1));
 json_object_object_add(state, "enabled", json_object_new_boolean(enabled));
 json_object_object_add(state, "window_mode", json_object_new_string(one_at_a_time ? "one_at_a_time" : "all_together"));
 json_object_object_add(state, "revision", json_object_new_int64(revision));
 json_object_object_add(state, "separate_displays", json_object_new_boolean(lumen_display_spaces_separate()));
 json_object_object_add(state, "locked", json_object_new_boolean(server.session_lock.lock != NULL));
 json_object_object_add(state, "groups", items);
 for (size_t i = 0; i < GROUP_LIMIT; i++) if (groups[i].id) {
  struct group *g = &groups[i]; json_object *row = json_object_new_object(), *members = json_object_new_array();
  json_object_object_add(row, "id", json_object_new_int64(g->id));
  json_object_object_add(row, "workspace", json_object_new_int64(g->workspace));
  json_object_object_add(row, "selected", json_object_new_boolean(g->selected));
  json_object_object_add(row, "recent", json_object_new_int64(g->recent));
  json_object_object_add(row, "suspended", json_object_new_boolean(suspended(g->workspace)));
  struct member_json m = {.array = members, .id = g->id}; root_for_each_container(append_member, &m);
  json_object_object_add(row, "members", members); json_object_array_add(items, row);
 }
 return state;
}
