#ifndef _SWAY_LOCK_H
#define _SWAY_LOCK_H

#include <json-c/json.h>
json_object *session_lock_state_json(void);
void arrange_locks(void);

#endif
