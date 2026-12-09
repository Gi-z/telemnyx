#pragma once

#include <stdbool.h>

#include "telemetry.h"

// boot-time proof of the data path: logs the public IP and its network (ipinfo.io).
void log_public_ip();

// starts UplinkTask, which sends queued readings to identity->ingest_url.
void start_uplink(const device_identity_t *identity);

// SensorTask calls this after storing a reading, so UplinkTask doesn't wait for its next check.
void notify_reading_stored();

// state for the LEDs.
bool is_alert_active(); // the server's last answer said alert (LED4)
bool has_auth_error();  // the last POST got a 401 (LED5)
bool has_send_error();  // the last POST failed: network, TLS or server error (LED5)
bool take_post_success(); // true once per successful POST (LED3 flash)
