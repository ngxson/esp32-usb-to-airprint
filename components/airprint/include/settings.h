// Settings changed from the web UI. For now one: the device's name, which
// the printers are announced under (the built-in model as "<name>", others
// as "<model> @ <name>").
//
//   POST /api/name      body: the new name as UTF-8 text
//                       200 {"ok":true,"name":"...","host":"..."}, 400 / 500 {"ok":false,"error":"..."}
//   events source       {"name":"...","name_max":32,"host":"..."}  (the "device"
//                       member of the /events and /api/state snapshot)
//
// The platform keeps the name (the board: in NVS) and renames its queues.
// The network host name follows a name set here (settings_hostname): "host"
// is it without ".local", "" when the platform has none.
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "airprint.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SETTINGS_NAME_MAX 32    // bytes of UTF-8: "<model> @ <name> 2" stays a DNS label (63)

typedef struct {
    const char *(*get_name)(void *ctx);
    // name is valid (settings_clean_name); 0 = stored and in use. Called from
    // several connections at once: the platform makes one rename at a time.
    int (*set_name)(void *ctx, const char *name);
    // the host name in use (after set_name: the new one); may be NULL
    const char *(*get_host)(void *ctx);
    void *ctx;
} settings_hooks_t;

// hooks must stay valid
void settings_init(const settings_hooks_t *hooks);
// A name as typed into out: spaces trimmed. NULL if ok, else why not (empty,
// longer than SETTINGS_NAME_MAX bytes, control characters, not well-formed
// UTF-8: overlong forms, surrogates and values past U+10FFFF are refused).
const char *settings_clean_name(const char *in, size_t len, char out[SETTINGS_NAME_MAX + 1]);
// The host name of a device with this name: its ASCII letters (lower case)
// and digits, everything else a hyphen (none at the ends, no two in a row),
// at most 63 characters. "ESPAirPrint" -> "espairprint", "Büro (2. OG)" ->
// "b-ro-2-og". False (out "") when nothing is left.
bool settings_hostname(const char *name, char *out, size_t n);
// events.h source
int settings_json(void *ctx, char *buf, size_t n);
// POST /api/name; false for other requests.
bool settings_http(airprint_http_t *h, const char *method, const char *path);

#ifdef __cplusplus
}
#endif
