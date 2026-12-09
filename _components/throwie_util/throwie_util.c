#include "throwie_util.h"
#include <esp_ota_ops.h>
#include "esp_log.h"
#include "esp_mac.h"
#include "mdns.h"
#include "lwip/netdb.h"

const char* UTIL_TAG = "throwie_util";

int sock;
struct sockaddr_in dest_addr;

int failed = 0;

uint8_t* get_mac() {
    static uint8_t base_mac_addr[6] = {0};
    esp_read_mac(base_mac_addr, ESP_MAC_EFUSE_FACTORY);
    return base_mac_addr;
}

const char *get_app_version() {
    const esp_app_desc_t *desc = esp_app_get_description();
    return desc->version;
}

int64_t xx_time_get_time() {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (tv.tv_sec * 1000000L + tv.tv_usec);
}

mdns_service_info_t find_mdns_service(const char *service_name, const char *proto) {
    ESP_LOGI(UTIL_TAG, "Query PTR: %s.%s.local", service_name, proto);

    mdns_service_info_t info = {0};

    mdns_result_t *results = NULL;
    esp_err_t err = mdns_query_ptr(service_name, proto, 3000, 1, &results);
    if (err) {
        ESP_LOGE(UTIL_TAG, "Query Failed");
        return info;
    }
    if (!results) {
        ESP_LOGW(UTIL_TAG, "No results found!");
        return info;
    }

    mdns_result_t *r = results;
    while (r) {
        if (r->instance_name) {
            printf("  PTR : %s\n", r->instance_name);
        }
        if (r->hostname) {
            printf("  SRV : %s.local:%u\n", r->hostname, r->port);
        }
        if (r->txt_count) {
            printf("  TXT : [%u] ", r->txt_count);
            for (int t = 0; t < r->txt_count; t++) {
                printf("%s=%s; ", r->txt[t].key, r->txt[t].value);
            }
            printf("\n");
        }

        esp_ip4_addr_t addr;
        if (r->hostname && mdns_query_a(r->hostname, 3000, &addr) == ESP_OK) {
            info.ip = addr;
            info.port = r->port;
            mdns_query_results_free(results);
            return info;
        }

        r = r->next;
    }

    mdns_query_results_free(results);

    ESP_LOGW(UTIL_TAG, "Did not parse IP from results.");
    return info;
}

void set_up_socket(const char *proxy_addr, int port) {
    int addr_family = 0;
    int ip_protocol = 0;

    dest_addr.sin_addr.s_addr = inet_addr(proxy_addr);
    dest_addr.sin_family = AF_INET;
    dest_addr.sin_port = htons(port);
    addr_family = AF_INET;
    ip_protocol = IPPROTO_IP;

    sock = socket(addr_family, SOCK_DGRAM, ip_protocol);
    if (sock < 0) {
        ESP_LOGE(UTIL_TAG, "Unable to create socket: errno %d", errno);
    }
    ESP_LOGI(UTIL_TAG, "Socket created, sending to %s:%d", proxy_addr, port);
}

void set_up_proxy_socket() {
    mdns_service_info_t r = find_mdns_service("_throwieproxy", "_udp");

    int port = r.port;
    char proxy_ip[16];

    sprintf(proxy_ip, "" IPSTR "", IP2STR(&(r.ip)));

    if (strcmp(proxy_ip, "0.0.0.0") == 0) {
        sprintf(proxy_ip, "10.0.0.1");
        port = 6969;
    }

    ESP_LOGI(UTIL_TAG, "Found proxy server running on: %s:%i", proxy_ip, port);

    set_up_socket(proxy_ip, port);
}

int udp_client_task(void *sendbuf, size_t buflen) {
    int err = sendto(sock, sendbuf, buflen, 0, (struct sockaddr *) &dest_addr, sizeof(dest_addr));
    if (err < 0) {
        ESP_LOGE(UTIL_TAG, "Error occurred during sending: errno %d", errno);
        failed += 1;

        if (failed >= 50) {
             esp_restart();
        }
    }

    return err;
}
