#include <stdbool.h>
#include <stdint.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"

#include "csimsg.pb-c.h"
#include "miniz.h"
#include "string.h"

#include "throwie_defs.h"
#include "throwie_util.h"

uint8_t *csi_buffer;
uint8_t *csi_copy;
uint8_t *csi_send;

const char* COMP_TAG = "throwie_compression";

TaskHandle_t CompressTaskHandle = NULL;

int frame_counter = 0;

int get_msg_buffer_size() {
    return THROWIEDATA_MSGLEN * THROWIEDATA_BATCHSIZE;
}

size_t compress_buffer() {
    memset(csi_send, 0, get_msg_buffer_size());

    // int free_space = heap_caps_get_free_size(MALLOC_CAP_8BIT);
    // printf("Free space is %d\n", free_space);

    size_t inbytes = 0, outbytes = 0, inpos = 0, compsz;
    size_t outpos = 3; // setting initial index to offset payload type and size

    // printf("Allocating compressor with size: %d\r\n", sizeof(tdefl_compressor));
    tdefl_compressor *comp = calloc(1, sizeof(tdefl_compressor));

    // free_space = heap_caps_get_free_size(MALLOC_CAP_8BIT);
    // printf("Free space is %d\n", free_space);

    // printf("Compressing...\r\n");
    tdefl_status comp_status =
        tdefl_init(comp, NULL, NULL, TDEFL_WRITE_ZLIB_HEADER | 1500); // 1500 = level 10

    while (1) {
        outbytes = get_msg_buffer_size() - outpos;
        inbytes = get_msg_buffer_size() - inpos;
        comp_status = tdefl_compress(
            comp, &csi_copy[inpos], &inbytes, &csi_send[outpos], &outbytes, TDEFL_FINISH
        );
        inpos += inbytes;
        outpos += outbytes;
        // printf("...Compressed %d into %d bytes\r\n", inpos, outpos);
        if (comp_status == TDEFL_STATUS_DONE) {
            break;
        }
    }

    compsz = outpos;
    free(comp);

    // mark payload type
    csi_send[0] = THROWIEDATA_FORMAT_COMPRESSED;

    // add payload size
    uint16_t payload_size = outpos - 3;

    csi_send[1] = (uint8_t) (payload_size & 0xFF);
    csi_send[2] = (uint8_t) ((payload_size >> 8) & 0xFF);

    int udp_payload_size = compsz + 3;

    return udp_payload_size;
}

void compression_task() {
    // rest should run in task.
    size_t comp_size = compress_buffer();
    //ESP_LOGI(COMP_TAG, "Returned from compression with size: %d", comp_size);
    udp_client_task(csi_send, comp_size);

    // ESP_LOGI(TAG, "Completed compression task");

    vTaskDelete(CompressTaskHandle);
}

void add_frame_to_buffer(Throwie__CSIMessage *msg, bool is_compression) {
    // Put packed length of protobuf at the start of csi_msg.
    size_t len = throwie__csimessage__get_packed_size(msg);

    if (is_compression) {
        // put into compression buffer
        memset(csi_buffer + (THROWIEDATA_MSGLEN * frame_counter), len, 1);
        throwie__csimessage__pack(msg, csi_buffer + (THROWIEDATA_MSGLEN * frame_counter) + 1);
        frame_counter += 1;

        if (frame_counter == THROWIEDATA_BATCHSIZE) {
            // reset counter for next compression buffer
            frame_counter = 0;

            // copy csi_buffer to csi_copy, so the task has isolated access to the copy
            memcpy(csi_copy, csi_buffer, get_msg_buffer_size());
            memset(csi_buffer, 0, get_msg_buffer_size());

            // run task and move on to next spi transaction
            xTaskCreatePinnedToCore(
                compression_task, "CompressTask", 8192, NULL, 5, &CompressTaskHandle, 0
            );
        }
    } else {
        // repack the protobuf into the same buffer, prepending proto type flag
        csi_buffer[0] = THROWIEDATA_FORMAT_UNCOMPRESSED; // flag: uncompressed csi
        throwie__csimessage__pack(msg, csi_buffer + 1);
        udp_client_task(csi_buffer, len + 1);
    }
}

void init_compression_buffers() {
    free(csi_buffer);
    free(csi_copy);
    free(csi_send);

    frame_counter = 0;

    csi_buffer = (uint8_t *) malloc(get_msg_buffer_size());
    csi_copy = (uint8_t *) malloc(get_msg_buffer_size());
    csi_send = (uint8_t *) malloc(get_msg_buffer_size());
}
