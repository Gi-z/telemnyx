#include <stdint.h>
#include "esp_netif_ip_addr.h"

typedef struct {
    esp_ip4_addr_t ip;
    uint16_t port;
} mdns_service_info_t;

int64_t xx_time_get_time();
mdns_service_info_t find_mdns_service(const char *service_name, const char *proto);
void set_up_socket(const char* proxy_addr, int port);
void set_up_proxy_socket();
int udp_client_task(void *sendbuf, size_t buflen);
uint8_t *get_mac();
const char *get_app_version();
