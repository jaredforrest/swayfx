#ifndef SWAY_TOPLEVEL_IDENTITY_H
#define SWAY_TOPLEVEL_IDENTITY_H
#include <stdbool.h>
struct wl_display;
struct wl_global;
bool sway_toplevel_identity_init(struct wl_display *display);
bool sway_toplevel_identity_is_privileged(const struct wl_global *global);
#endif
