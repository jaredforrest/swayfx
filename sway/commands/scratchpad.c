#include "sway/tree/lumen_display_spaces.h"
#include "sway/tree/lumen_groups.h"
#include "sway/tree/lumen_projection.h"
#include <errno.h>
#include <stdlib.h>
#include "log.h"
#include "sway/commands.h"
#include "sway/config.h"
#include "sway/input/input-manager.h"
#include "sway/input/seat.h"
#include "sway/ipc-server.h"
#include "sway/tree/container.h"
#include "sway/tree/root.h"
#include "sway/tree/workspace.h"
#include "sway/tree/view.h"
#include "sway/desktop/transaction.h"

static void scratchpad_toggle_auto(void) {
	struct sway_seat *seat = input_manager_current_seat();
	struct sway_container *focus = seat_get_focused_container(seat);
	struct sway_workspace *ws = seat_get_focused_workspace(seat);
	if (!ws) {
		sway_log(SWAY_DEBUG,
				"No focused workspace to toggle scratchpad windows on");
		return;
	}

	// If the focus is in a floating split container,
	// operate on the split container instead of the child.
	if (focus && container_is_floating_or_child(focus)) {
		while (focus->pending.parent) {
			focus = focus->pending.parent;
		}
	}

	// Check if the currently focused window is a scratchpad window and should
	// be hidden again.
	if (focus && focus->scratchpad) {
		sway_log(SWAY_DEBUG, "Focus is a scratchpad window - hiding %s",
				focus->title);
		root_scratchpad_hide(focus);
		return;
	}

	// Check if there is an unfocused scratchpad window on the current workspace
	// and focus it.
	for (int i = 0; i < ws->floating->length; ++i) {
		struct sway_container *floater = ws->floating->items[i];
		if (floater->scratchpad && focus != floater) {
			sway_log(SWAY_DEBUG,
					"Focusing other scratchpad window (%s) in this workspace",
					floater->title);
			root_scratchpad_show(floater);
			return;
		}
	}

	// Check if there is a visible scratchpad window on another workspace.
	// In this case we move it to the current workspace.
	for (int i = 0; i < root->scratchpad->length; ++i) {
		struct sway_container *con = root->scratchpad->items[i];
		if (con->pending.parent) {
			sway_log(SWAY_DEBUG,
					"Moving a visible scratchpad window (%s) to this workspace",
					con->title);
			root_scratchpad_show(con);
			ipc_event_window(con, "move");
			return;
		}
	}

	// Take the container at the bottom of the scratchpad list
	if (!sway_assert(root->scratchpad->length, "Scratchpad is empty")) {
		return;
	}
	struct sway_container *con = root->scratchpad->items[0];
	sway_log(SWAY_DEBUG, "Showing %s from list", con->title);
	root_scratchpad_show(con);
	ipc_event_window(con, "move");
}

static void scratchpad_toggle_container(struct sway_container *con) {
	if (!sway_assert(con->scratchpad, "Container isn't in the scratchpad")) {
		return;
	}

	struct sway_seat *seat = input_manager_current_seat();
	struct sway_workspace *ws = seat_get_focused_workspace(seat);
	// Check if it matches a currently visible scratchpad window and hide it.
	if (con->pending.workspace && ws == con->pending.workspace) {
		root_scratchpad_hide(con);
		return;
	}

	root_scratchpad_show(con);
	ipc_event_window(con, "move");
}

struct cmd_results *cmd_scratchpad(int argc, char **argv) {
	struct cmd_results *error = NULL;
	if ((error = checkarg(argc, "scratchpad", EXPECTED_EQUAL_TO, 1))) {
		return error;
	}
	if (strcmp(argv[0], "show") != 0) {
		return cmd_results_new(CMD_INVALID, "Expected 'scratchpad show'");
	}
	if (!root->outputs->length) {
		return cmd_results_new(CMD_INVALID,
				"Can't run this command while there's no outputs connected.");
	}
	if (!root->scratchpad->length) {
		return cmd_results_new(CMD_INVALID, "Scratchpad is empty");
	}

	if (config->handler_context.node_overridden) {
		struct sway_container *con = config->handler_context.container;

		// If the container is in a floating split container,
		// operate on the split container instead of the child.
		if (con && container_is_floating_or_child(con)) {
			while (con->pending.parent) {
				con = con->pending.parent;
			}
		}

		// If using criteria, this command is executed for every container which
		// matches the criteria. If this container isn't in the scratchpad,
		// we'll return an error. The same is true if the
		// overridden node is not a container.
		if (!con || !con->scratchpad) {
			return cmd_results_new(CMD_INVALID, "Container is not in scratchpad.");
		}
		scratchpad_toggle_container(con);
	} else {
		scratchpad_toggle_auto();
	}

	return cmd_results_new(CMD_SUCCESS, NULL);
}

struct cmd_results *cmd_lumen_window(int argc, char **argv) {
 if(argc>0 && !strcmp(argv[0],"display-spaces"))return lumen_display_spaces_command(argc-1,argv+1);
 if (argc == 3 && strcmp(argv[0], "preferred-size") == 0) {
  char *endw, *endh;
  errno = 0;
  long width = strtol(argv[1], &endw, 10), height = strtol(argv[2], &endh, 10);
  if (errno || !argv[1][0] || *endw || !argv[2][0] || *endh ||
    width < 1 || height < 1 || width > 32768 || height > 32768 ||
    !container_lumen_preferred_size(config->handler_context.container, width, height))
   return cmd_results_new(CMD_INVALID, "Invalid preferred client size");
  transaction_commit_dirty();
  return cmd_results_new(CMD_SUCCESS, NULL);
 }
 if (argc > 0 && strcmp(argv[0], "groups") == 0) return lumen_groups_command(argc - 1, argv + 1);
 if (argc == 4 && strcmp(argv[0], "rehome") == 0) {
  struct sway_container *con = config->handler_context.container;
  if (!container_lumen_rehome(con, argv[1], argv[2], argv[3]))
   return cmd_results_new(CMD_INVALID, "Cannot rehome saved window placements");
  transaction_commit_dirty();
  return cmd_results_new(CMD_SUCCESS, NULL);
 }
 if (argc == 2) {
  if (container_lumen_configure(argv[0], argv[1])) return cmd_results_new(CMD_SUCCESS, NULL);
  return cmd_results_new(CMD_INVALID, "Invalid layout configuration");
 }
 struct cmd_results *error = checkarg(argc, "lumen_window", EXPECTED_EQUAL_TO, 1);
 if (error) return error;
 if (strcmp(argv[0], "show-desktop") == 0 || strcmp(argv[0], "show-desktop-on") == 0 || strcmp(argv[0], "show-desktop-off") == 0) {
  container_lumen_show_desktop(strcmp(argv[0], "show-desktop") == 0 ? -1 : strcmp(argv[0], "show-desktop-on") == 0);
  transaction_commit_dirty();
  return cmd_results_new(CMD_SUCCESS, NULL);
 }
 struct sway_container *con = config->handler_context.container;
 if (!con || !con->view) return cmd_results_new(CMD_INVALID, "Select an application window");
 bool minimize = strcmp(argv[0], "minimize") == 0;
 bool placement = strcmp(argv[0], "fill") == 0 ||
  strcmp(argv[0], "zoom") == 0 || strcmp(argv[0], "fullscreen") == 0 ||
  strcmp(argv[0], "left") == 0 || strcmp(argv[0], "right") == 0 ||
  strcmp(argv[0], "top") == 0 || strcmp(argv[0], "bottom") == 0 ||
  strcmp(argv[0], "top-left") == 0 || strcmp(argv[0], "top-right") == 0 ||
  strcmp(argv[0], "bottom-left") == 0 || strcmp(argv[0], "bottom-right") == 0;
 bool fullscreen_exit = strcmp(argv[0], "fullscreen") == 0 &&
  con->pending.fullscreen_mode != FULLSCREEN_NONE;
 if ((minimize && !container_lumen_action_enabled(con, 1)) ||
   (placement && !fullscreen_exit && !container_lumen_action_enabled(con, 2))) {
  return cmd_results_new(CMD_INVALID, "Window action is unavailable");
 }
 if (!strcmp(argv[0], "fullscreen") && !fullscreen_exit && !lumen_projection_prepare_fullscreen(con))
  return cmd_results_new(CMD_INVALID, "Focus projected window before fullscreen");
 if (strcmp(argv[0], "close") == 0) view_close(con->view);
 else if (strcmp(argv[0], "hide") == 0) container_lumen_hide(con);
 else if (strcmp(argv[0], "unhide") == 0) container_lumen_unhide(con);
 else if (strcmp(argv[0], "minimize") == 0) container_lumen_minimize(con);
 else if (strcmp(argv[0], "fill") == 0) container_lumen_fill(con);
 else if (strcmp(argv[0], "zoom") == 0) {
  if (!container_lumen_zoom(con)) return cmd_results_new(CMD_INVALID, "Preferred size is unavailable for this window");
 }
 else if (strcmp(argv[0], "restore") == 0) container_lumen_restore(con);
 else if (strcmp(argv[0], "left") == 0) container_lumen_tile(con, 0, 0, 2, 1);
 else if (strcmp(argv[0], "right") == 0) container_lumen_tile(con, 1, 0, 2, 1);
 else if (strcmp(argv[0], "top") == 0) container_lumen_tile(con, 0, 0, 1, 2);
 else if (strcmp(argv[0], "bottom") == 0) container_lumen_tile(con, 0, 1, 1, 2);
 else if (strcmp(argv[0], "top-left") == 0) container_lumen_tile(con, 0, 0, 2, 2);
 else if (strcmp(argv[0], "top-right") == 0) container_lumen_tile(con, 1, 0, 2, 2);
 else if (strcmp(argv[0], "bottom-left") == 0) container_lumen_tile(con, 0, 1, 2, 2);
 else if (strcmp(argv[0], "bottom-right") == 0) container_lumen_tile(con, 1, 1, 2, 2);
 else if (strcmp(argv[0], "fullscreen") == 0) container_set_fullscreen(con,
  con->pending.fullscreen_mode == FULLSCREEN_NONE ? FULLSCREEN_WORKSPACE : FULLSCREEN_NONE);
 else return cmd_results_new(CMD_INVALID, "Expected close, minimize, fill, fullscreen, hide, unhide, restore or a layout direction");
 transaction_commit_dirty();
 return cmd_results_new(CMD_SUCCESS, NULL);
}
