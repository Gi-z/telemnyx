#pragma once

#include <stdbool.h>
#include <stdint.h>

void set_up_pir();

// motion triggers since the last call, then resets to 0.
uint32_t take_motion_count();

// waits up to timeout_ms. true if motion asked for a reading now.
bool wait_for_motion_reading(uint32_t timeout_ms);
