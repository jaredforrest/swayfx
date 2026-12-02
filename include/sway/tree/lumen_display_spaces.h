#ifndef SWAY_LUMEN_DISPLAY_SPACES_H
#define SWAY_LUMEN_DISPLAY_SPACES_H
#include <stdbool.h>
#include <json-c/json.h>
struct sway_container;
struct sway_workspace;
struct sway_seat;
struct cmd_results;
bool lumen_display_spaces_separate(void);
bool lumen_display_spaces_pair_allowed(struct sway_container *con);
void lumen_display_spaces_focus(struct sway_seat *seat, struct sway_workspace *workspace);
void lumen_display_spaces_workspace_destroy(struct sway_workspace *workspace);
json_object *lumen_display_spaces_json(void);
struct cmd_results *lumen_display_spaces_command(int argc, char **argv);
#endif
