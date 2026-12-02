#ifndef SWAY_LUMEN_PAIR_H
#define SWAY_LUMEN_PAIR_H
#include <stdbool.h>
#include <stdint.h>
#include <json-c/json.h>
#include <wayland-server-protocol.h>
struct sway_lumen_placement;
struct sway_container;
struct sway_view;
struct sway_workspace;
struct sway_seat;
struct cmd_results;
struct cmd_results *cmd_lumen_pair(int argc, char **argv);
void lumen_pair_follow_dialogs(struct sway_container *con);
void lumen_pair_detach(struct sway_container *con);
void lumen_pair_destroy(struct sway_container *con);
bool lumen_pair_revealed(struct sway_container *con);
void lumen_pair_prepare_action(struct sway_container *con);
void lumen_pair_restore_revealed(struct sway_container *con,struct sway_lumen_placement *saved);
bool lumen_pair_fullscreen(struct sway_container *con, int mode);
void lumen_pair_arrange(struct sway_container *con);
bool lumen_pair_transient(struct sway_view *view,struct sway_container *parent);
struct sway_workspace *lumen_pair_map_workspace(struct sway_view *view,struct sway_workspace *space);
json_object *lumen_pair_json(struct sway_container *con);
bool lumen_pair_button(struct sway_seat *seat, uint32_t time, uint32_t button,
 enum wl_pointer_button_state state);
bool lumen_pair_cancel_resize(struct sway_seat *seat);
#endif
