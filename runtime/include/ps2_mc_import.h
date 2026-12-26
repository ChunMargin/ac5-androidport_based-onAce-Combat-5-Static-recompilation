/*
 * Copyright (c) 2026 Noe Marley Ginting
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef PS2_MC_IMPORT_H
#define PS2_MC_IMPORT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PS2_MC_IMP_MAX_SAVES 64
#define PS2_MC_IMP_MAX_FILES 64
#define PS2_MC_IMP_NAME_MAX  32

typedef struct ps2_mc_file_blob {
    char     name[PS2_MC_IMP_NAME_MAX];
    uint8_t  created[8];
    uint8_t  modified[8];
    uint16_t mode;
    uint32_t size;
    uint8_t *data;
} ps2_mc_file_blob;

typedef struct ps2_mc_dir_payload {
    char              dir_name[PS2_MC_IMP_NAME_MAX];
    uint8_t           created[8];
    uint8_t           modified[8];
    uint16_t          mode;
    int               file_count;
    ps2_mc_file_blob *files;
} ps2_mc_dir_payload;

typedef struct ps2_mc_slot_dir_info {
    char     dir_name[PS2_MC_IMP_NAME_MAX];
    char     title[96];
    int      file_count;
    uint32_t total_bytes;
    int      is_ac5_ntscu; /* 1 if starts with BASLUS-20851 */
} ps2_mc_slot_dir_info;

typedef enum ps2_mc_src_kind {
    PS2_MC_SRC_NONE     = 0,
    PS2_MC_SRC_PS2_CARD = 1, /* .ps2 / .mcd / .bin (plain or ECC) */
    PS2_MC_SRC_PSU      = 2  /* .psu single-save container */
} ps2_mc_src_kind;

typedef struct ps2_mc_preview_entry {
    char     dir_name[PS2_MC_IMP_NAME_MAX];
    char     title[96];
    char     region_tag[24];
    int      file_count;
    uint32_t total_bytes;
    int      is_ac5_ntscu;    /* 1 if BASLUS-20851* */
    int      region_mismatch; /* 1 if AC5 PAL/JP mismatch */
    int      will_overwrite;  /* 1 if dir_name already exists on Slot 1 */
} ps2_mc_preview_entry;

typedef struct ps2_mc_preview_state {
    int                  pending;         /* 1 = show confirmation modal */
    int                  error;           /* 1 = inspection failed */
    ps2_mc_src_kind      src_kind;
    int                  has_ecc;
    uint32_t             src_bytes;
    char                 src_name[256];
    char                 error_msg[256];
    int                  count;
    int                  recommended_idx; /* auto-selected AC5 NTSC-U index, or 0 */
    ps2_mc_preview_entry entries[PS2_MC_IMP_MAX_SAVES];
} ps2_mc_preview_state;

/* Host-side mutex-guarded memory card management (ps2_memcard.c). */
int  ps2_memcard_list_dirs(int port, ps2_mc_slot_dir_info *out, int max_out, int *out_backup_count);
int  ps2_memcard_backup_now(int port, char *out_path, size_t out_cap, char *err_out, size_t err_cap);
int  ps2_memcard_import_dir(int port, const ps2_mc_dir_payload *dir,
                            char *backup_path, size_t backup_cap,
                            char *err_out, size_t err_cap);
int  ps2_memcard_read_dir(int port, const char *dir_name, ps2_mc_dir_payload *out,
                          char *err_out, size_t err_cap);
void ps2_memcard_flush_all(void);
void ps2_mc_free_dir_payload(ps2_mc_dir_payload *dir);

/* Pure C23 .ps2/.mcd/.psu parser, preview session, and .psu exporter (ps2_mc_import.c). */
int  ps2_mc_import_inspect_fd(int fd, const char *display_name);
int  ps2_mc_import_inspect_path(const char *path);
void ps2_mc_import_get_preview(ps2_mc_preview_state *out);
int  ps2_mc_import_apply(int save_index, int port, char *msg_out, size_t msg_cap);
void ps2_mc_import_discard(void);

void ps2_mc_import_set_pending_export(const char *dir_name);
int  ps2_mc_export_to_fd(int fd, const char *display_name);
int  ps2_mc_export_to_path(int port, const char *dir_name, const char *out_path,
                           char *msg_out, size_t msg_cap);

void ps2_mc_import_get_last_status(int *out_ok, char *msg_out, size_t msg_cap);
void ps2_mc_import_set_last_status(int ok, const char *msg);
void ps2_mc_decode_icon_title(const uint8_t *blob, uint32_t size, char *out, size_t cap);

#ifdef __cplusplus
}
#endif

#endif
