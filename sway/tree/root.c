#include <scenefx/types/wlr_scene.h>
#include <stdbool.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <wlr/types/wlr_foreign_toplevel_management_v1.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/util/transform.h>
#include "sway/desktop/transaction.h"
#include "sway/input/seat.h"
#include "sway/ipc-server.h"
#include "sway/output.h"
#include "sway/scene_descriptor.h"
#include "sway/tree/arrange.h"
#include "sway/tree/container.h"
#include "sway/tree/root.h"
#include "sway/tree/workspace.h"
#include "sway/tree/view.h"
#include "sway/tree/lumen_pair.h"
#include "sway/tree/lumen_projection.h"
#include "list.h"
#include "log.h"
#include "util.h"

struct sway_root *root;

struct sway_root *root_create(struct wl_display *wl_display) {
	struct sway_root *root = calloc(1, sizeof(struct sway_root));
	if (!root) {
		sway_log(SWAY_ERROR, "Unable to allocate sway_root");
		return NULL;
	}

	struct wlr_scene *root_scene = wlr_scene_create();
	if (!root_scene) {
		sway_log(SWAY_ERROR, "Unable to allocate root scene node");
		free(root);
		return NULL;
	}

	node_init(&root->node, N_ROOT, root);
	root->root_scene = root_scene;

	bool failed = false;
	root->staging = alloc_scene_tree(&root_scene->tree, &failed);
	root->layer_tree = alloc_scene_tree(&root_scene->tree, &failed);

	root->layers.shell_background = alloc_scene_tree(root->layer_tree, &failed);
	root->layers.shell_bottom = alloc_scene_tree(root->layer_tree, &failed);
	root->layers.blur_tree = alloc_scene_tree(root->layer_tree, &failed);
	root->layers.tiling = alloc_scene_tree(root->layer_tree, &failed);
	root->layers.floating = alloc_scene_tree(root->layer_tree, &failed);
	root->layers.shell_top = alloc_scene_tree(root->layer_tree, &failed);
	root->layers.fullscreen = alloc_scene_tree(root->layer_tree, &failed);
	root->layers.fullscreen_global = alloc_scene_tree(root->layer_tree, &failed);
#if WLR_HAS_XWAYLAND
	root->layers.unmanaged = alloc_scene_tree(root->layer_tree, &failed);
#endif
	root->layers.shell_overlay = alloc_scene_tree(root->layer_tree, &failed);
	root->layers.popup = alloc_scene_tree(root->layer_tree, &failed);
	root->layers.seat = alloc_scene_tree(root->layer_tree, &failed);
	root->layers.session_lock = alloc_scene_tree(root->layer_tree, &failed);

	if (!failed && !scene_descriptor_assign(&root->layers.seat->node,
			SWAY_SCENE_DESC_NON_INTERACTIVE, (void *)1)) {
		failed = true;
	}

	if (failed) {
		wlr_scene_node_destroy(&root_scene->tree.node);
		free(root);
		return NULL;
	}

	wlr_scene_node_set_enabled(&root->staging->node, false);

	root->output_layout = wlr_output_layout_create(wl_display);
	wl_list_init(&root->all_outputs);
	wl_signal_init(&root->events.new_node);
	root->outputs = create_list();
	root->non_desktop_outputs = create_list();
	root->scratchpad = create_list();

	return root;
}

void root_destroy(struct sway_root *root) {
	list_free(root->scratchpad);
	list_free(root->non_desktop_outputs);
	list_free(root->outputs);
	wlr_scene_node_destroy(&root->root_scene->tree.node);
	free(root);
}

/* Set minimized state from scratchpad container `show` state */
static void root_scratchpad_set_minimize(struct sway_container *con, bool minimize) {
	if (con->view) {
#if WLR_HAS_XWAYLAND
		struct wlr_xwayland_surface *xsurface;
		if ((xsurface = wlr_xwayland_surface_try_from_wlr_surface(con->view->surface))) {
			wlr_xwayland_surface_set_minimized(xsurface, minimize);
			return;
		}
#endif
		struct wlr_foreign_toplevel_handle_v1 *foreign_toplevel = NULL;
		if ((foreign_toplevel = con->view->foreign_toplevel)) {
			wlr_foreign_toplevel_handle_v1_set_minimized(foreign_toplevel, minimize);
		}
	}
}

static void set_container_transform(struct sway_workspace *ws,
			struct sway_container *con) {
	struct sway_output *output = ws->output;
	struct wlr_box box = {0};
	if (output) {
		output_get_box(output, &box);
	}
	con->transform = box;
}


void container_lumen_placement_free(struct sway_lumen_placement *p) {
 if (p) { free(p->workspace); free(p->output_name); free(p); }
}

bool container_lumen_rehome(struct sway_container *con, const char *source, const char *target, const char *output) {
 if (!con || !con->view || !output_by_name_or_id(output)) return false;
 struct sway_lumen_placement *all[] = {con->lumen_minimized, con->lumen_filled, con->lumen_hidden, con->lumen_desktop_hidden};
 struct sway_lumen_placement *placements[4] = {0};
 char *names[4] = {0}, *outputs[4] = {0};
 int count = 0;
 for (int i = 0; i < 4; i++) {
  if (!all[i] || strcmp(all[i]->workspace, source) != 0) continue;
  bool duplicate = false;
  for (int j = 0; j < count; j++) if (placements[j] == all[i]) duplicate = true;
  if (duplicate) continue;
  placements[count] = all[i];
  names[count] = strdup(target); outputs[count] = strdup(output);
  if (!names[count] || !outputs[count]) {
   for (int j = 0; j <= count; j++) {free(names[j]); free(outputs[j]);}
   return false;
  }
  count++;
 }
 for (int i = 0; i < count; i++) {
  free(placements[i]->workspace); free(placements[i]->output_name);
  placements[i]->workspace = names[i]; placements[i]->output_name = outputs[i];
  placements[i]->parent_id = 0; placements[i]->index = 0;
 }
 node_set_dirty(&con->node);
 return true;
}


bool container_lumen_action_enabled(struct sway_container *con, int action) {
 if (!con || con->node.destroying || !con->view || !con->view->surface) return false;
 if (action == 0) return true;
 if(action==1 && (con->lumen_pair || con->lumen_pair_restore))return false;
 if (action == 2) {
  double minw,maxw,minh,maxh;view_get_constraints(con->view,&minw,&maxw,&minh,&maxh);
  if (minw==maxw || minh==maxh) return false;
 }
 const char *app = view_get_app_id(con->view);
 if (app && strcmp(app, "org.quickshell") == 0 && con->title) {
  if (strcmp(con->title, "Window Overview") == 0 || strcmp(con->title, "Quick Look") == 0) return false;
  if (action == 2 && strcmp(con->title, "Text Tools") == 0) return false;
 }
 return true;
}

static struct sway_lumen_placement *lumen_save(struct sway_container *con) {
 if (!con->pending.workspace) return NULL;
 struct sway_lumen_placement *p = calloc(1, sizeof(*p));
 if (!p) return NULL;
 p->workspace = strdup(con->pending.workspace->name);
 if (!p->workspace) { free(p); return NULL; }
 p->output_name = strdup(con->pending.workspace->output->wlr_output->name);
 if (!p->output_name) { free(p->workspace); free(p); return NULL; }
 p->parent_id = con->pending.parent ? con->pending.parent->node.id : 0;
 p->index = list_find(container_get_siblings(con), con);
 p->floating = container_is_floating(con);
 p->box = (struct wlr_box){con->pending.x, con->pending.y, con->pending.width, con->pending.height};
 p->fullscreen = con->pending.fullscreen_mode;
 if (p->fullscreen != FULLSCREEN_NONE) p->box = (struct wlr_box){con->saved_x, con->saved_y, con->saved_width, con->saved_height};
 p->border = con->pending.border;
 p->width_fraction = con->width_fraction; p->height_fraction = con->height_fraction;
 return p;
}

static bool lumen_parent_matches(struct sway_container *con, void *data) {
 return con->node.id == *(uint64_t *)data && !con->node.destroying && !con->view;
}

static void lumen_restore(struct sway_container *con, struct sway_lumen_placement *p, bool focus) {
 struct sway_workspace *ws = workspace_by_name(p->workspace);
 if (!ws) {
  struct sway_workspace *focused = seat_get_focused_workspace(input_manager_current_seat());
  if (!focused) return;
  struct sway_output *output = p->output_name ? output_by_name_or_id(p->output_name) : NULL;
  ws = workspace_create(output ? output : focused->output, p->workspace);
 }
 if (ws->width <= 0 || ws->height <= 0) arrange_workspace(ws);
 struct sway_container *parent = p->parent_id ? root_find_container(lumen_parent_matches, &p->parent_id) : NULL;
 if (parent && parent->pending.workspace != ws) parent = NULL;
 if (con->scratchpad) root_scratchpad_remove_container(con);
 container_detach(con);
 workspace_add_floating(ws, con);
 if (!p->floating) {
  container_set_floating(con, false);
  container_detach(con);
  list_t *siblings = parent ? parent->pending.children : ws->tiling;
  int index = p->index < 0 ? 0 : p->index > siblings->length ? siblings->length : p->index;
  if (parent) container_insert_child(parent, con, index);
  else workspace_insert_tiling_direct(ws, con, index);
  double width = parent ? parent->pending.width : ws->width;
  double height = parent ? parent->pending.height : ws->height;
  double wf = width > 0 ? p->box.width / width : p->width_fraction;
  double hf = height > 0 ? p->box.height / height : p->height_fraction;
  if (wf > 1) wf = 1;
  if (hf > 1) hf = 1;
  double totalw = 0, totalh = 0;
  for (int i = 0; i < siblings->length; i++) {
   struct sway_container *other = siblings->items[i];
   if (other != con) { totalw += other->width_fraction; totalh += other->height_fraction; }
  }
  for (int i = 0; i < siblings->length; i++) {
   struct sway_container *other = siblings->items[i];
   if (other != con) {
    if (totalw > 0) other->width_fraction *= (1-wf) / totalw;
    if (totalh > 0) other->height_fraction *= (1-hf) / totalh;
   }
  }
  con->width_fraction = wf; con->height_fraction = hf;
 }
 con->pending.x = p->box.x; con->pending.y = p->box.y;
 con->pending.width = p->box.width; con->pending.height = p->box.height;
 con->pending.border = p->border;
 if (p->floating) {
  // Restore onto the surviving work area when an output was removed or resized.
  if (con->pending.width > ws->width) con->pending.width = ws->width;
  if (con->pending.height > ws->height) con->pending.height = ws->height;
  if (con->pending.x < ws->x) con->pending.x = ws->x;
  if (con->pending.y < ws->y) con->pending.y = ws->y;
  if (con->pending.x + con->pending.width > ws->x + ws->width) con->pending.x = ws->x + ws->width - con->pending.width;
  if (con->pending.y + con->pending.height > ws->y + ws->height) con->pending.y = ws->y + ws->height - con->pending.height;
 }
 arrange_workspace(ws);
 node_set_dirty(&con->node);
 if (con->view && con->view->foreign_toplevel) wlr_foreign_toplevel_handle_v1_set_minimized(con->view->foreign_toplevel, false);
 if (p->fullscreen != FULLSCREEN_NONE) container_set_fullscreen(con, p->fullscreen);
 if (focus) seat_set_focus(input_manager_current_seat(), &con->node);
}

static bool lumen_desktop_revealed;
static uint64_t lumen_desktop_focus;

static void lumen_desktop_collect(struct sway_container *con, void *data) {
 list_t *targets = data;
 if ((!con->view && !con->lumen_pair) || con->node.destroying || (con->view && con->lumen_pair)) return;
 if (lumen_desktop_revealed) {
  if (con->lumen_desktop_hidden) list_add(targets, con);
 } else if (!con->scratchpad) {
  struct sway_workspace *effective = lumen_projection_workspace(con);
  if (effective && workspace_is_visible(effective)) list_add(targets, con);
 }
}

static bool lumen_desktop_focus_matches(struct sway_container *con, void *data) {
 return con->node.id == *(uint64_t *)data && con->view && !con->node.destroying;
}

void container_lumen_show_desktop(int mode) {
 bool show = mode < 0 ? !lumen_desktop_revealed : mode != 0;
 if (show == lumen_desktop_revealed) return;
 list_t *targets = create_list();
 if (!targets) return;
 root_for_each_container(lumen_desktop_collect, targets);
 struct sway_seat *seat = input_manager_current_seat();
 if (show) {
  struct sway_container *focused = seat_get_focused_container(seat);
  lumen_desktop_focus = focused ? focused->node.id : 0;
 }
 for (int i = 0; i < targets->length; ++i) {
  struct sway_container *con = targets->items[i];
  if (show) {
   con->lumen_desktop_hidden = lumen_save(con);
   if (con->lumen_desktop_hidden) root_scratchpad_add_container(con, NULL);
  } else {
   struct sway_lumen_placement *saved = con->lumen_desktop_hidden;
   con->lumen_desktop_hidden = NULL;
   if(con->lumen_pair || con->lumen_pair_restore)lumen_pair_restore_revealed(con,saved);
   else lumen_restore(con, saved, false);
   container_lumen_placement_free(saved);
  }
  node_set_dirty(&con->node);
 }
 list_free(targets);
 lumen_desktop_revealed = show;
 if (!show) {
  struct sway_container *focused = root_find_container(lumen_desktop_focus_matches, &lumen_desktop_focus);
  if (focused && !focused->scratchpad) seat_set_focus(seat, &focused->node);
  lumen_desktop_focus = 0;
 }
}

void container_lumen_hide(struct sway_container *con) {
 lumen_pair_prepare_action(con);
 if (!container_lumen_action_enabled(con, 0) || con->lumen_app_hidden) return;
 if (con->lumen_desktop_hidden) {
  con->lumen_hidden = con->lumen_desktop_hidden;
  con->lumen_desktop_hidden = NULL;
 } else if (!con->scratchpad) {
  con->lumen_hidden = lumen_save(con);
  if (!con->lumen_hidden) return;
  root_scratchpad_add_container(con, NULL);
 }
 con->lumen_app_hidden = true;
 node_set_dirty(&con->node);
}

void container_lumen_unhide(struct sway_container *con) {
 if (!con || !con->lumen_app_hidden) return;
 con->lumen_app_hidden = false;
 if (con->lumen_hidden) {
  struct sway_lumen_placement *p = con->lumen_hidden; con->lumen_hidden = NULL;
  lumen_restore(con, p, false); container_lumen_placement_free(p);
 }
 node_set_dirty(&con->node);
}

void container_lumen_minimize(struct sway_container *con) {
 if (!container_lumen_action_enabled(con, 1)) return;
 if (con->lumen_desktop_hidden) {
  con->lumen_minimized = con->lumen_desktop_hidden;
  con->lumen_desktop_hidden = NULL;
  node_set_dirty(&con->node);
  if (con->view->foreign_toplevel) wlr_foreign_toplevel_handle_v1_set_minimized(con->view->foreign_toplevel, true);
  return;
 }
 if (con->scratchpad) { root_scratchpad_hide(con); return; }
 con->lumen_minimized = lumen_save(con);
 if (!con->lumen_minimized) return;
 root_scratchpad_add_container(con, NULL);
 if (con->view->foreign_toplevel) wlr_foreign_toplevel_handle_v1_set_minimized(con->view->foreign_toplevel, true);
}

static bool lumen_tile_margins = true;
static int lumen_titlebar_action = 1;
static bool lumen_edge_tiling = true, lumen_option_tiling = true;
static bool lumen_top_edge_fill = true, lumen_top_edge_overview = true;
static int lumen_tile_gap = 8;

bool container_lumen_drag_setting(const char *name) {
 if (strcmp(name, "edge-tiling") == 0) return lumen_edge_tiling;
 if (strcmp(name, "option-tiling") == 0) return lumen_option_tiling;
 if (strcmp(name, "top-edge-fill") == 0) return lumen_top_edge_fill;
 if (strcmp(name, "top-edge-overview") == 0) return lumen_top_edge_overview;
 return false;
}

struct sway_lumen_placement *container_lumen_snapshot(struct sway_container *con) {
 return lumen_save(con);
}

void container_lumen_tile_box(struct sway_workspace *ws, int column, int row,
  int columns, int rows, struct wlr_box *box) {
 int gap = lumen_tile_margins && ws->width > 64 && ws->height > 64 ? lumen_tile_gap : 0;
 int left = gap + (ws->width-gap)*column/columns;
 int right = gap + (ws->width-gap)*(column+1)/columns-gap;
 int top = gap + (ws->height-gap)*row/rows;
 int bottom = gap + (ws->height-gap)*(row+1)/rows-gap;
 *box = (struct wlr_box){ws->x+left, ws->y+top, right-left, bottom-top};
}


bool container_lumen_configure(const char *setting, const char *value) {
 if (strcmp(setting,"tile-gap")==0) {
  char *end=NULL;long gap=strtol(value,&end,10);
  if (!value[0] || *end || gap<0 || gap>32) return false;
  lumen_tile_gap=gap;return true;
 }
 bool *drag_setting = strcmp(setting,"edge-tiling")==0 ? &lumen_edge_tiling :
  strcmp(setting,"option-tiling")==0 ? &lumen_option_tiling :
  strcmp(setting,"top-edge-fill")==0 ? &lumen_top_edge_fill :
  strcmp(setting,"top-edge-overview")==0 ? &lumen_top_edge_overview : NULL;
 if (drag_setting) {
  if (strcmp(value,"enable")!=0 && strcmp(value,"disable")!=0) return false;
  *drag_setting=strcmp(value,"enable")==0;return true;
 }

 if (strcmp(setting, "margins") == 0) {
  if (strcmp(value, "enable") != 0 && strcmp(value, "disable") != 0) return false;
  lumen_tile_margins = strcmp(value, "enable") == 0; return true;
 }
 if (strcmp(setting, "titlebar-action") == 0) {
  if (strcmp(value, "none") == 0) lumen_titlebar_action = 0;
  else if (strcmp(value, "fill") == 0) lumen_titlebar_action = 1;
  else if (strcmp(value, "minimize") == 0) lumen_titlebar_action = 2;
  else if (strcmp(value, "zoom") == 0) lumen_titlebar_action = 3;
  else return false;
  return true;
 }
 return false;
}

void container_lumen_titlebar_action(struct sway_container *con) {
 if (lumen_titlebar_action == 1) container_lumen_fill(con);
 else if (lumen_titlebar_action == 2) container_lumen_minimize(con);
 else if (lumen_titlebar_action == 3) container_lumen_zoom(con);
}

void container_lumen_restore_snapshot(struct sway_container *con,struct sway_lumen_placement *placement,bool focus) { lumen_restore(con,placement,focus); }

static void lumen_mark_restoring(struct sway_container *con) {
 con->lumen_restoring = con->view && con->view->type == SWAY_VIEW_XDG_SHELL;
 con->lumen_restore_serial_valid = false;
}

void container_lumen_restore(struct sway_container *con) {
 lumen_pair_prepare_action(con);
 if (!con || !con->lumen_filled) return;
 struct sway_lumen_placement *p = con->lumen_filled;
 con->lumen_filled = NULL;
 con->lumen_zoomed = false;
 if (con->pending.fullscreen_mode != FULLSCREEN_NONE) container_fullscreen_disable(con);
 lumen_restore(con, p, true);
 lumen_mark_restoring(con);
 container_lumen_placement_free(p);
}

bool container_lumen_preferred_size(struct sway_container *con, int width, int height) {
 if (!con || con->node.destroying || !con->view || !con->view->surface ||
   width < 1 || height < 1 || width > 32768 || height > 32768) return false;
 con->lumen_preferred_width = width;
 con->lumen_preferred_height = height;
 node_set_dirty(&con->node);
 return true;
}

bool container_lumen_zoom_supported(struct sway_container *con) {
 if (!container_lumen_action_enabled(con, 2) || !con->pending.workspace ||
   con->scratchpad || con->pending.fullscreen_mode != FULLSCREEN_NONE ||
   con->lumen_pair || con->lumen_pair_restore || !container_is_floating(con) ||
   con->lumen_preferred_width < 1 || con->lumen_preferred_height < 1) return false;
 struct sway_view *parent = NULL;
 int modal = -1;
 if (!lumen_view_relationship(con->view, &parent, &modal) || parent || modal == 1) return false;
 int border = con->pending.border == B_CSD || con->pending.border == B_NONE ?
  0 : con->pending.border_thickness;
 double top = con->pending.border == B_NORMAL ? (double)container_titlebar_height() : border;
 double minw, maxw, minh, maxh;
 view_get_constraints(con->view, &minw, &maxw, &minh, &maxh);
 return isfinite(minw) && isfinite(minh) && maxw >= 1 && maxh >= 1 &&
  minw <= maxw && minh <= maxh &&
  minw <= con->pending.workspace->width - 2 * border &&
  minh <= con->pending.workspace->height - top - border;
}

bool container_lumen_zoom(struct sway_container *con) {
 if (!container_lumen_zoom_supported(con)) return false;
 if (con->lumen_zoomed && con->lumen_filled) {
  container_lumen_restore(con);
  return true;
 }
 struct sway_workspace *ws = con->pending.workspace;
 int border = con->pending.border == B_CSD || con->pending.border == B_NONE ?
  0 : con->pending.border_thickness;
 double top = con->pending.border == B_NORMAL ? (double)container_titlebar_height() : border;
 double minw, maxw, minh, maxh;
 view_get_constraints(con->view, &minw, &maxw, &minh, &maxh);
 double availablew = ws->width - 2 * border;
 double availableh = ws->height - top - border;
 if (availablew < 1 || availableh < 1 || minw > availablew || minh > availableh) return false;
 double width = fmin(availablew, fmin(maxw, fmax(minw, con->lumen_preferred_width)));
 double height = fmin(availableh, fmin(maxh, fmax(minh, con->lumen_preferred_height)));
 if (!isfinite(width) || !isfinite(height) || width < 1 || height < 1) return false;
 if (!con->lumen_filled) con->lumen_filled = lumen_save(con);
 if (!con->lumen_filled) return false;
 con->lumen_zoomed = true;
 con->pending.content_width = width;
 con->pending.content_height = height;
 double x = fmax(ws->x, fmin(con->pending.x, ws->x + ws->width - width - 2 * border));
 double y = fmax(ws->y, fmin(con->pending.y, ws->y + ws->height - height - top - border));
 con->pending.content_x = x + border;
 con->pending.content_y = y + top;
 container_set_geometry_from_content(con);
 arrange_workspace(ws);
 node_set_dirty(&con->node);
 return true;
}

void container_lumen_tile(struct sway_container *con, int column, int row, int columns, int rows) {
 lumen_pair_prepare_action(con);
 if (!container_lumen_action_enabled(con, 2) || !con->pending.workspace || con->scratchpad) return;
 if (columns < 1 || rows < 1 || column < 0 || row < 0 || column >= columns || row >= rows) return;
 struct sway_workspace *ws = con->pending.workspace;
 struct wlr_box tile_box;container_lumen_tile_box(ws,column,row,columns,rows,&tile_box);
 double minw,maxw,minh,maxh;view_get_constraints(con->view,&minw,&maxw,&minh,&maxh);
 if (tile_box.width<minw || tile_box.height<minh || tile_box.width>maxw || tile_box.height>maxh) return;
 if (con->pending.fullscreen_mode != FULLSCREEN_NONE) container_fullscreen_disable(con);
 if (!con->lumen_filled) con->lumen_filled = lumen_save(con);
 if (!con->lumen_filled) return;
 container_set_floating(con, true);
 con->pending.border = con->lumen_filled->border;
 con->lumen_zoomed = false;
 con->pending.x=tile_box.x;con->pending.y=tile_box.y;
 con->pending.width=tile_box.width;con->pending.height=tile_box.height;
 arrange_workspace(ws);
 node_set_dirty(&con->node);
}

void container_lumen_fill(struct sway_container *con) {
 lumen_pair_prepare_action(con);
 if (!container_lumen_action_enabled(con, 2)) return;
 if (con->pending.fullscreen_mode != FULLSCREEN_NONE) { container_fullscreen_disable(con); return; }
 if (con->lumen_filled && !con->lumen_zoomed) {
  struct sway_lumen_placement *p = con->lumen_filled; con->lumen_filled = NULL;
  lumen_restore(con, p, true); lumen_mark_restoring(con); container_lumen_placement_free(p); return;
 }
 if (!con->lumen_filled) con->lumen_filled = lumen_save(con);
 if (!con->lumen_filled) return;
 con->lumen_zoomed = false;
 struct sway_workspace *ws = con->pending.workspace;
 container_set_floating(con, true);
 con->pending.border = con->lumen_filled->border;
 con->pending.x = ws->x; con->pending.y = ws->y;
 con->pending.width = ws->width; con->pending.height = ws->height;
 arrange_workspace(ws); node_set_dirty(&con->node);
}

void root_scratchpad_add_container(struct sway_container *con, struct sway_workspace *ws) {
	if (!sway_assert(!con->scratchpad, "Container is already in scratchpad")) {
		return;
	}

	struct sway_container *parent = con->pending.parent;
	struct sway_workspace *workspace = con->pending.workspace;
 struct sway_seat *projection_seat = input_manager_current_seat();
 struct sway_node *projection_focus = seat_get_focus(projection_seat);
 bool projection_owned_focus = projection_focus &&
  (projection_focus == &con->node || node_has_ancestor(projection_focus, &con->node));
 struct sway_workspace *projection_focus_workspace = con->lumen_projection_enabled ?
  projection_seat->workspace : NULL;

	set_container_transform(workspace, con);

	// Clear the fullscreen mode when sending to the scratchpad
	if (con->pending.fullscreen_mode != FULLSCREEN_NONE) {
		container_fullscreen_disable(con);
	}

	// When a tiled window is sent to scratchpad, center and resize it.
	if (!container_is_floating(con)) {
		container_set_floating(con, true);
		container_floating_set_default_size(con);
		container_floating_move_to_center(con);
	}

	container_detach(con);
	con->scratchpad = true;
	list_add(root->scratchpad, con);
	if (ws) {
		workspace_add_floating(ws, con);
	}

	if (!ws) {
		struct sway_seat *seat = input_manager_current_seat();
		struct sway_node *new_focus = NULL;
		if (parent) {
			arrange_container(parent);
			new_focus = seat_get_focus_inactive(seat, &parent->node);
		}
		if (!new_focus) {
			arrange_workspace(workspace);
			new_focus = seat_get_focus_inactive(seat, &workspace->node);
		}
  if (projection_focus_workspace) {
   if (projection_owned_focus) {
    new_focus = seat_get_focus_inactive(seat, &projection_focus_workspace->node);
    seat_set_focus(seat, new_focus ? new_focus : &projection_focus_workspace->node);
   }
  } else {
   seat_set_focus(seat, new_focus);
  }
	}

	// Set minimize state to minimized
	if (config->scratchpad_minimize) {
		root_scratchpad_set_minimize(con, true);
	}

	ipc_event_window(con, "move");
}

void root_scratchpad_remove_container(struct sway_container *con) {
	if (!sway_assert(con->scratchpad, "Container is not in scratchpad")) {
		return;
	}
	con->scratchpad = false;
	int index = list_find(root->scratchpad, con);
	if (index != -1) {
		list_del(root->scratchpad, index);
		ipc_event_window(con, "move");
	}
}

void root_scratchpad_show(struct sway_container *con) {
 if (lumen_pair_revealed(con)) {
  container_lumen_show_desktop(0);
  seat_set_focus(input_manager_current_seat(), &con->node);
  return;
 }
 if (con->lumen_app_hidden) {
  container_lumen_unhide(con);
  if (!con->scratchpad) { seat_set_focus(input_manager_current_seat(), &con->node); return; }
 }
 if (con->lumen_minimized) {
  struct sway_lumen_placement *p = con->lumen_minimized; con->lumen_minimized = NULL;
  lumen_restore(con, p, true); container_lumen_placement_free(p); return;
 }
	struct sway_seat *seat = input_manager_current_seat();
	struct sway_workspace *new_ws = seat_get_focused_workspace(seat);
	if (!new_ws) {
		sway_log(SWAY_DEBUG, "No focused workspace to show scratchpad on");
		return;
	}
	struct sway_workspace *old_ws = con->pending.workspace;

	// If the current con or any of its parents are in fullscreen mode, we
	// first need to disable it before showing the scratchpad con.
	if (new_ws->fullscreen) {
		container_fullscreen_disable(new_ws->fullscreen);
	}
	if (root->fullscreen_global) {
		container_fullscreen_disable(root->fullscreen_global);
	}

	// Show the container
	if (old_ws) {
		container_detach(con);
		// Make sure the last inactive container on the old workspace is above
		// the workspace itself in the focus stack.
		struct sway_node *node = seat_get_focus_inactive(seat, &old_ws->node);
		seat_set_raw_focus(seat, node);
	} else {
		// Act on the ancestor of scratchpad hidden split containers
		while (con->pending.parent) {
			con = con->pending.parent;
		}
	}
	workspace_add_floating(new_ws, con);

	// Set minimize state to normalized
	if (config->scratchpad_minimize) {
		root_scratchpad_set_minimize(con, false);
	}

	if (new_ws->output) {
		struct wlr_box output_box;
		output_get_box(new_ws->output, &output_box);
		floating_fix_coordinates(con, &con->transform, &output_box);
	}
	set_container_transform(new_ws, con);

	arrange_workspace(new_ws);
	seat_set_focus(seat, seat_get_focus_inactive(seat, &con->node));
	if (old_ws) {
		workspace_consider_destroy(old_ws);
	}

	container_raise_floating(con);
}

static void disable_fullscreen(struct sway_container *con, void *data) {
	if (con->pending.fullscreen_mode != FULLSCREEN_NONE) {
		container_fullscreen_disable(con);
	}
}

void root_scratchpad_hide(struct sway_container *con) {
	struct sway_seat *seat = input_manager_current_seat();
	struct sway_node *focus = seat_get_focus_inactive(seat, &root->node);
	struct sway_workspace *ws = con->pending.workspace;
 struct sway_workspace *focus_workspace = con->lumen_projection_enabled ? seat->workspace : ws;

	if (!con->pending.workspace) {
		return;
	}

	// Set minimize state to minimized
	if (config->scratchpad_minimize) {
		root_scratchpad_set_minimize(con, true);
	}

	set_container_transform(con->pending.workspace, con);

	disable_fullscreen(con, NULL);
	container_for_each_child(con, disable_fullscreen, NULL);
	container_detach(con);
	arrange_workspace(ws);
	if (&con->node == focus || node_has_ancestor(focus, &con->node)) {
		seat_set_focus(seat, seat_get_focus_inactive(seat, &focus_workspace->node));
	}
	list_move_to_end(root->scratchpad, con);

	ipc_event_window(con, "move");
}

void root_for_each_workspace(void (*f)(struct sway_workspace *ws, void *data),
		void *data) {
	for (int i = 0; i < root->outputs->length; ++i) {
		struct sway_output *output = root->outputs->items[i];
		output_for_each_workspace(output, f, data);
	}
}

void root_for_each_container(void (*f)(struct sway_container *con, void *data),
		void *data) {
	for (int i = 0; i < root->outputs->length; ++i) {
		struct sway_output *output = root->outputs->items[i];
		output_for_each_container(output, f, data);
	}

	// Scratchpad
	for (int i = 0; i < root->scratchpad->length; ++i) {
		struct sway_container *container = root->scratchpad->items[i];
		if (container_is_scratchpad_hidden(container)) {
			f(container, data);
			container_for_each_child(container, f, data);
		}
	}

	// Saved workspaces
	for (int i = 0; i < root->fallback_output->workspaces->length; ++i) {
		struct sway_workspace *ws = root->fallback_output->workspaces->items[i];
		workspace_for_each_container(ws, f, data);
	}
}

struct sway_output *root_find_output(
		bool (*test)(struct sway_output *output, void *data), void *data) {
	for (int i = 0; i < root->outputs->length; ++i) {
		struct sway_output *output = root->outputs->items[i];
		if (test(output, data)) {
			return output;
		}
	}
	return NULL;
}

struct sway_workspace *root_find_workspace(
		bool (*test)(struct sway_workspace *ws, void *data), void *data) {
	struct sway_workspace *result = NULL;
	for (int i = 0; i < root->outputs->length; ++i) {
		struct sway_output *output = root->outputs->items[i];
		if ((result = output_find_workspace(output, test, data))) {
			return result;
		}
	}
	return NULL;
}

struct sway_container *root_find_container(
		bool (*test)(struct sway_container *con, void *data), void *data) {
	struct sway_container *result = NULL;
	for (int i = 0; i < root->outputs->length; ++i) {
		struct sway_output *output = root->outputs->items[i];
		if ((result = output_find_container(output, test, data))) {
			return result;
		}
	}

	// Scratchpad
	for (int i = 0; i < root->scratchpad->length; ++i) {
		struct sway_container *container = root->scratchpad->items[i];
		if (container_is_scratchpad_hidden(container)) {
			if (test(container, data)) {
				return container;
			}
			if ((result = container_find_child(container, test, data))) {
				return result;
			}
		}
	}

	// Saved workspaces
	for (int i = 0; i < root->fallback_output->workspaces->length; ++i) {
		struct sway_workspace *ws = root->fallback_output->workspaces->items[i];
		if ((result = workspace_find_container(ws, test, data))) {
			return result;
		}
	}

	return NULL;
}

void root_get_box(struct sway_root *root, struct wlr_box *box) {
	box->x = root->x;
	box->y = root->y;
	box->width = root->width;
	box->height = root->height;
}
