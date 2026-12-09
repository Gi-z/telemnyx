#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "lwip/netdb.h"
#include "throwie_nvs.h"
#include "throwie_reset.h"

#define CONFIG_EXAMPLE_IPV4 true
#define PORT 6970
#define TAG "throwie_control"

char rx_buffer[128];
char addr_str[128];

int IS_COMPRESSION = 1;
int IS_COMPRESSION_CHANGE_NOTIFICATION = 0;
int IS_READY = 0;
int IS_BATCH_CHANGE_NOTIFICATION = 0;
int MSG_BATCH_SIZE = 13;

int LOCATION_VALUE_MAX_LENGTH = 50;

enum {
    REBOOT = 0x1,
    STOP_TRANSMISSION = 0x2,
    START_TRANSMISSION = 0x3,
    UPDATE_BATCH_SIZE = 0x4,
    STOP_COMPRESSION = 0x5,
    START_COMPRESSION = 0x6,
    SET_LOCATION = 0x7,
    IDENTIFY = 0x8,
};

void handle_command(int length) {
    int command_type = rx_buffer[0];

    switch (command_type) {
    case REBOOT:
        esp_restart();
        break;
    case STOP_TRANSMISSION:
        IS_READY = 0;
        break;
    case START_TRANSMISSION:
        IS_READY = 1;
        break;
    case UPDATE_BATCH_SIZE:
        MSG_BATCH_SIZE = rx_buffer[1];
        IS_BATCH_CHANGE_NOTIFICATION = 1;

        ESP_LOGE(TAG, "Updated batch size: %d", MSG_BATCH_SIZE);
        break;
    case STOP_COMPRESSION:
        IS_COMPRESSION = 0;
        IS_COMPRESSION_CHANGE_NOTIFICATION = 1;
        break;
    case START_COMPRESSION:
        IS_COMPRESSION = 1;
        IS_COMPRESSION_CHANGE_NOTIFICATION = 1;
        break;
    case SET_LOCATION:
        int location_value_length = length - 1;
        ESP_LOGI(TAG, "Location size: %d", location_value_length);

        if (location_value_length > LOCATION_VALUE_MAX_LENGTH) {
            ESP_LOGE(
                TAG,
                "Exceeded max location value length (%d): %d",
                LOCATION_VALUE_MAX_LENGTH,
                length
            );
        }

        char *location = calloc(location_value_length, 1);
        if (location == NULL) {
            //oom.
            ESP_LOGE(TAG, "Could not allocate memory for location value from control message.");
        }

        // read location bytes from the command buffer.
        strncat(location, rx_buffer + 1, location_value_length);
        ESP_LOGI(TAG, "Received new location name: %s", location);

        // store them in nvs.
        write_string_to_nvs("location", location);

        // restart because that's easier than refactoring mdns code
        esp_restart();

        break;
    case IDENTIFY:
        ESP_LOGI(TAG, "Received IDENTIFY command.");
        identify();
    }
}

void udp_server_task(void *pvParameters)
{
    int addr_family = (int)pvParameters;
    int ip_protocol = 0;
    struct sockaddr_in6 dest_addr;

    while (1) {
        struct sockaddr_in *dest_addr_ip4 = (struct sockaddr_in *)&dest_addr;
        dest_addr_ip4->sin_addr.s_addr = htonl(INADDR_ANY);
        dest_addr_ip4->sin_family = AF_INET;
        dest_addr_ip4->sin_port = htons(PORT);
        ip_protocol = IPPROTO_IP;

        //int sock = socket(addr_family, SOCK_DGRAM, ip_protocol); // UDP
        int sock = socket(addr_family, SOCK_STREAM, IPPROTO_IP); // TCP
        if (sock < 0) {
            ESP_LOGE(TAG, "Unable to create socket: errno %d", errno);
            break;
        }
        ESP_LOGI(TAG, "Socket created");

        // Set timeout
        struct timeval timeout;
        timeout.tv_sec = 300;
        timeout.tv_usec = 0;
        setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);

        int err = bind(sock, (struct sockaddr *)&dest_addr, sizeof(dest_addr));
        if (err < 0) {
            ESP_LOGE(TAG, "Socket unable to bind: errno %d", errno);
        }
        ESP_LOGI(TAG, "Socket bound, port %d", PORT);

        // TCP-specific
        listen(sock, 1);

        struct sockaddr_storage source_addr; // Large enough for both IPv4 or IPv6
        socklen_t socklen = sizeof(source_addr);

        // UDP recv loop
        //while (1) {
        //    // ESP_LOGI(TAG, "Waiting for data");
        //    int len = recvfrom(sock, rx_buffer, sizeof(rx_buffer) - 1, 0, (struct sockaddr *)&source_addr, &socklen);

        //    // Error occurred during receiving
        //    if (len < 0) {
        //        // ESP_LOGE(TAG, "recvfrom failed: errno %d", errno);
        //        break;
        //    }
        //    // Data received
        //    else {
        //        // Get the sender's ip address as string
        //        inet_ntoa_r(((struct sockaddr_in *)&source_addr)->sin_addr, addr_str, sizeof(addr_str) - 1);

        //        rx_buffer[len] = 0; // Null-terminate whatever we received and treat like a string...
        //        // ESP_LOGI(TAG, "Received %d bytes from %s:", len, addr_str);
        //        // ESP_LOGI(TAG, "%s", rx_buffer);

        //        handle_command(len);
        //    }
        //}

        while (1) {
            int client_sock;
            struct sockaddr_in6 source_addr;
            socklen_t addr_len = sizeof(source_addr);

            client_sock = accept(sock, (struct sockaddr *) &source_addr, &addr_len);
            if (client_sock < 0) {
                ESP_LOGE(TAG, "Unable to accept connection: errno %d", errno);
                continue;
            }
            ESP_LOGI(TAG, "Client connected");

            // Optionally get the address string
            inet_ntoa_r(((struct sockaddr_in *)&source_addr)->sin_addr, addr_str, sizeof(addr_str));

            while(1) {
                int len = recv(client_sock, rx_buffer, sizeof(rx_buffer) - 1, 0);
                if (len < 0) {
                    ESP_LOGE(TAG, "recv failed: errno %d", errno);
                    break;
                } else if (len == 0) {
                    ESP_LOGI(TAG, "Connection closed");
                    break;
                } else {
                    rx_buffer[len] = 0; // Null-terminate whatever we received and treat like a string...
                    ESP_LOGI(TAG, "Received %d bytes from %s:", len, addr_str);
                    ESP_LOGI(TAG, "%s", rx_buffer);

                    handle_command(len);
                }
            }

            shutdown(client_sock, 0);
            close(client_sock);
        }

        // ESP_LOGE(TAG, "Shutting down socket and restarting...");
        shutdown(sock, 0);
        close(sock);
    }
    vTaskDelete(NULL);
}

void control_setup() {
    //xTaskCreate(udp_server_task, "udp_server", 4096, (void *) AF_INET, 1, NULL);
    xTaskCreate(udp_server_task, "tcp_server", 4096, (void *) AF_INET, 1, NULL);
}
