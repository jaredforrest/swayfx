#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <wlr/types/wlr_keyboard.h>
#include <wlr/types/wlr_seat.h>
#include <xkbcommon/xkbcommon.h>
#include "sway/config.h"
#include "sway/input/seat.h"
#include "lumen_shortcut_layout.h"

// Read-only metadata. Never export depressed keys, commands or content.
// Bound strings, records and key arrays before allocating their JSON copies.
static json_object *binding_scopes(void) {
	json_object *result = json_object_new_object();
	json_object *names = json_object_new_array();
	json_object *records = json_object_new_array();
	size_t count = 0, bytes = 0;
	bool bounded = config->modes && config->modes->length <= 128;
	if (bounded) {
		for (int i = 0; i < config->modes->length && bounded; ++i) {
			struct sway_mode *mode = config->modes->items[i];
			size_t mode_size = mode->name ? strnlen(mode->name, 129) : 129;
			if (mode_size > 128 || !mode->keysym_bindings || !mode->keycode_bindings) {
				bounded = false;
				break;
			}
			json_object_array_add(names, json_object_new_string(mode->name));
			list_t *lists[] = {mode->keysym_bindings, mode->keycode_bindings};
			for (size_t kind = 0; kind < 2 && bounded; ++kind) {
				for (int j = 0; j < lists[kind]->length; ++j) {
					struct sway_binding *binding = lists[kind]->items[j];
					const char *input = binding->input ? binding->input : "*";
					size_t input_size = strnlen(input, 257);
					if (count >= 2048 || input_size > 256 || !binding->keys ||
							binding->keys->length < 1 || binding->keys->length > 8 ||
							bytes + mode_size + input_size + 256 > 256 * 1024) {
						bounded = false;
						break;
					}
					++count;
					bytes += mode_size + input_size + 256;
					json_object *record = json_object_new_object();
					json_object *keys = json_object_new_array();
					for (int key = 0; key < binding->keys->length; ++key) {
						json_object_array_add(keys, json_object_new_int64(
							*(uint32_t *)binding->keys->items[key]));
					}
					json_object_object_add(record, "keys", keys);
					json_object_object_add(record, "kind", json_object_new_string(kind ? "code" : "symbol"));
					json_object_object_add(record, "mode", json_object_new_string(mode->name));
					json_object_object_add(record, "device", json_object_new_string(input));
					json_object_object_add(record, "modifiers", json_object_new_int64(binding->modifiers));
					json_object_object_add(record, "group", binding->group == XKB_LAYOUT_INVALID ? NULL :
						json_object_new_int64(binding->group));
					json_object_object_add(record, "release", json_object_new_boolean(binding->flags & BINDING_RELEASE));
					json_object_object_add(record, "locked", json_object_new_boolean(binding->flags & BINDING_LOCKED));
					json_object_object_add(record, "inhibited", json_object_new_boolean(binding->flags & BINDING_INHIBITED));
					json_object_object_add(record, "noRepeat", json_object_new_boolean(binding->flags & BINDING_NOREPEAT));
					json_object_array_add(records, record);
				}
			}
		}
	}
	json_object_object_add(result, "version", json_object_new_int(1));
	json_object_object_add(result, "bounded", json_object_new_boolean(bounded));
	json_object_object_add(result, "modes", names);
	json_object_object_add(result, "records", records);
	const char *mode = config->current_mode ? config->current_mode->name : NULL;
	json_object_object_add(result, "activeMode", mode && strnlen(mode, 129) <= 128 ?
		json_object_new_string(mode) : NULL);
	return result;
}
void lumen_shortcut_observation_init(struct lumen_shortcut_observation *observation) {
	*observation = (struct lumen_shortcut_observation){
		.remaining = 512 * 1024,
		.bindings = binding_scopes(),
	};
}
void lumen_shortcut_observation_finish(struct lumen_shortcut_observation *observation) {
	json_object_put(observation->bindings);
}
static json_object *unavailable(json_object *result, const char *reason) {
	json_object_object_add(result, "available", json_object_new_boolean(false));
	json_object_object_add(result, "reason", json_object_new_string(reason));
	return result;
}
json_object *lumen_shortcut_layout(struct sway_seat *seat,
		struct lumen_shortcut_observation *observation) {
	json_object *result = json_object_new_object();
	json_object_object_add(result, "version", json_object_new_int(1));
	if (++observation->seats > 16) {
		return unavailable(result, "Keyboard seat limit exceeded");
	}
	if (observation->seats == 1) {
		json_object_object_add(result, "bindings", json_object_get(observation->bindings));
	}
	struct wlr_keyboard *keyboard = wlr_seat_get_keyboard(seat->wlr_seat);
	if (!keyboard || !keyboard->keymap || !keyboard->xkb_state ||
			!keyboard->keymap_string || keyboard->keymap_size < 2) {
		return unavailable(result, "No current keyboard keymap");
	}
	size_t size = keyboard->keymap_size - 1;
	if (size > 128 * 1024 || size > observation->remaining ||
			strnlen(keyboard->keymap_string, keyboard->keymap_size) != size ||
			xkb_keymap_max_keycode(keyboard->keymap) > 1023 ||
			xkb_keymap_num_layouts(keyboard->keymap) > 8) {
		return unavailable(result, "Keyboard keymap exceeds observation limits");
	}
	observation->remaining -= size;
	xkb_layout_index_t layout = xkb_state_serialize_layout(keyboard->xkb_state,
		XKB_STATE_LAYOUT_EFFECTIVE);
	if (layout >= xkb_keymap_num_layouts(keyboard->keymap)) {
		return unavailable(result, "Current keyboard layout is unavailable");
	}
	const char *name = xkb_keymap_layout_get_name(keyboard->keymap, layout);
	if (!name || strnlen(name, 257) > 256) {
		return unavailable(result, "Current keyboard layout name is unavailable");
	}
	json_object_object_add(result, "available", json_object_new_boolean(true));
	json_object_object_add(result, "layout", json_object_new_int64(layout));
	json_object_object_add(result, "name", json_object_new_string(name));
	json_object_object_add(result, "keymap", json_object_new_string_len(
		keyboard->keymap_string, (int)size));
	json_object *indexes = json_object_new_array();
	for (size_t i = 0; i < WLR_MODIFIER_COUNT; ++i) {
		json_object_array_add(indexes, json_object_new_int64(keyboard->mod_indexes[i]));
	}
	json_object_object_add(result, "modifierIndexes", indexes);
	return result;
}
