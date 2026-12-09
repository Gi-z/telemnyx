#pragma once

#ifdef __cplusplus
extern "C" {
#endif

void control_setup();
extern int IS_COMPRESSION;
extern int IS_COMPRESSION_CHANGE_NOTIFICATION;
extern int IS_READY;
extern int IS_BATCH_CHANGE_NOTIFICATION;

extern int MSG_BATCH_SIZE;

#ifdef __cplusplus
}
#endif