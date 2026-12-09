#pragma once

// runtime_cfg: settings the server can change without a reflash (handoff 5.7).
// The server's reply carries "cfg": {"ver", "interval_s", "conn_mode"} when ver differs from
// ours. UplinkTask applies it, it's saved in nvs_state, and every reading reports cfg_ver.

#include <stdbool.h>
#include <stdint.h>

#define DEFAULT_INTERVAL_S 60       // until the server sets one
#define CFG_CONN_MODE_SUPPORTED 1   // highest conn_mode this firmware can do (2 not built yet)

// at boot, after telemnyx_nvs_init(): the saved config, or the defaults.
void load_runtime_cfg();

// validates, applies and saves a config from the server. false (nothing changed) if any value
// is out of range or not supported. if saving fails it still applies in RAM and logs it.
bool apply_runtime_cfg(uint32_t ver, uint32_t interval_s, uint32_t conn_mode);

uint32_t get_cfg_ver(); // 0 = never set by the server
uint32_t get_interval_s();
uint32_t get_conn_mode();
