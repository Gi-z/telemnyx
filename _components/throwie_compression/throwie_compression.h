#include <stdbool.h>
#include "csimsg.pb-c.h"

int get_msg_buffer_size();
void add_frame_to_buffer(Throwie__CSIMessage *msg, bool is_compression);
void init_compression_buffers();
void set_up_proxy_socket();
size_t compress_buffer();
void compression_task();
