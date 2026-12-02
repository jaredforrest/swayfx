#ifndef SWAY_LUMEN_GROUPS_H
#define SWAY_LUMEN_GROUPS_H
#include <stdbool.h>
#include <json-c/json.h>
struct sway_container;
struct cmd_results;
void lumen_groups_reconcile(void);
void lumen_groups_mask(void);
bool lumen_groups_visible(struct sway_container *con);
void lumen_groups_focus(struct sway_container *con);
json_object *lumen_groups_json(void);
struct cmd_results *lumen_groups_command(int argc, char **argv);
#endif
