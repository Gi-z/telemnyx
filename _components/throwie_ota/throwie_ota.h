#include <stdbool.h>

#pragma once
const char* get_current_app_version();
void run_ota_update();
void setup_ota(char *firmware_path, char *firmware_version_path,
               bool is_polling);
void verify_successful_ota();

extern int UPDATE_AVAILABLE;
extern int IS_UPDATING;
