#pragma once

#ifdef __cplusplus
extern "C" {
#endif

void wifi_init_sta(const char *TAG, const char *ssid, const char *password);
int is_wifi_connected();

#ifdef __cplusplus
}
#endif
