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

typedef enum ps2_setup_phase {
    PS2_SETUP_READY      = 0,
    PS2_SETUP_IDLE       = 1,
    PS2_SETUP_PROCESSING = 2,
    PS2_SETUP_ERROR      = 3
} ps2_setup_phase;

void ps2_android_set_setup_state(int waiting_for_disc, const char *msg);
void ps2_android_set_setup_phase(ps2_setup_phase phase, float progress,
                                 const char *msg, const char *detail);
ps2_setup_phase ps2_android_setup_phase(void);
float ps2_android_setup_progress(void);
int   ps2_android_waiting_for_disc(void);
const char *ps2_android_setup_msg(void);
const char *ps2_android_setup_detail(void);

void ps2_android_open_iso_picker(void);
int  ps2_android_open_saved_iso_fd(char *name_out, size_t cap);
void ps2_android_clear_saved_iso(void);
int  ps2_android_take_picked_iso_fd(char *name_out, size_t cap);

void ps2_android_request_rescan(void);
int  ps2_android_take_rescan(void);

void ps2_android_set_safe_insets(int left, int top, int right, int bottom);
void ps2_android_get_safe_insets(int *left, int *top, int *right, int *bottom);

#ifdef __cplusplus
}
#endif

#endif
