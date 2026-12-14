#ifndef PS2_ANDROID_H
#define PS2_ANDROID_H

#include <stddef.h>
#include <pthread.h>

#ifdef __cplusplus
extern "C" {
#endif

void ps2_android_init_paths(void);
const char *ps2_android_internal_dir(void);
const char *ps2_android_external_dir(void);

int  ps2_android_find_disc(char *out, size_t cap);
void ps2_android_save_disc_path(const char *path);

int  ps2_android_pthread_create(pthread_t *th, void *(*fn)(void *), void *arg);

void ps2_android_set_setup_state(int waiting_for_disc, const char *msg);
int  ps2_android_waiting_for_disc(void);
const char *ps2_android_setup_msg(void);

void ps2_android_request_rescan(void);
int  ps2_android_take_rescan(void);

void ps2_android_set_safe_insets(int left, int top, int right, int bottom);
void ps2_android_get_safe_insets(int *left, int *top, int *right, int *bottom);

#ifdef __cplusplus
}
#endif

#endif
