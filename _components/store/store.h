#pragma once

// store: the on-flash queue of readings waiting to be sent (handoff 5.5).
//
// Readings are appended to numbered segment files of STORE_SEGMENT_RECORDS fixed-size records
// (q00000007.bin). The oldest unsent reading is tracked in a small "pos" file. Fully sent segments
// are deleted. Appends only ever go to the end of the newest segment, which is cheap on LittleFS
// (overwriting the middle of a file is not).
//
// Plain C file/directory calls only, so it is tested on the host against a temp folder.
// Mounting LittleFS is in store_mount.c (ESP-IDF builds only).

#include <stdbool.h>
#include <stdint.h>

#include "telemetry.h"

#define STORE_CAPACITY 2000      // readings. when full, the oldest is dropped
#define STORE_SEGMENT_RECORDS 50 // readings per segment file
#define STORE_BASE_PATH_MAX 32   // chars, without NUL

// opens the queue in base_path (a folder that exists). finds what's already queued.
// returns 0, or -1 if base_path can't be read.
int store_init(const char *base_path);

// adds a reading at the end. when full, drops the oldest first and counts it.
// returns 0, or -1 if it couldn't be written (the reading is lost; the caller logs it).
int store_push(const reading_t *reading);

// copies up to max of the oldest readings into out, oldest first, without removing them.
// returns how many were copied (0 when empty), or -1 on a read error.
int store_peek(reading_t *out, int max);

// removes the n oldest readings. returns 0, or -1 if the new position couldn't be saved.
int store_pop(int n);

// removes everything (BOOT held 10 s). returns 0 or -1.
int store_clear();

uint32_t store_count();
uint32_t store_dropped(); // readings dropped since boot because the queue was full

#ifdef ESP_PLATFORM
// mounts the littlefs partition at base_path (store_mount.c). returns ESP_OK or an error.
#include "esp_err.h"
esp_err_t store_mount(const char *base_path, const char *partition_label);
#endif
