#ifndef SWAY_LUMEN_PROJECTION_H
#define SWAY_LUMEN_PROJECTION_H
#include <stdbool.h>
#include <json.h>
struct sway_container;
struct sway_workspace;
struct sway_view;
struct sway_workspace *lumen_projection_map_workspace(struct sway_view *view, struct sway_workspace *proposed);
struct sway_workspace *lumen_projection_workspace(struct sway_container *con);
bool lumen_projection_presented(struct sway_container *con);
bool lumen_projection_reserved(struct sway_container *con);
bool lumen_projection_off_origin(struct sway_container *con);
void lumen_projection_reconcile(void);
void lumen_projection_origin_changed(struct sway_container *con);
void lumen_projection_workspace_changed(struct sway_workspace *old_ws, struct sway_workspace *new_ws);
bool lumen_projection_prepare_fullscreen(struct sway_container *con);
void lumen_projection_raise(struct sway_container *con);
json_object *lumen_projection_json(struct sway_container *con);
struct cmd_results *cmd_lumen_projection(int argc, char **argv);
#endif
