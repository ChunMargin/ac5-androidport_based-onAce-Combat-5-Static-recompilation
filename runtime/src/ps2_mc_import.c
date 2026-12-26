/*
 * Copyright (c) 2026 Noe Marley Ginting
 * SPDX-License-Identifier: Apache-2.0
 */

#include "ps2_mc_import.h"
#include "ps2_runtime.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#define PS2_MC_MAGIC_STR   "Sony PS2 Memory Card Format "
#define PS2_MC_MAGIC_LEN   28u
#define PS2_MC_DIRENT_SZ   512u
#define PS2_MC_PSU_CLUSTER 1024u
#define PS2_MC_MAX_READ_SZ (36u * 1024u * 1024u)

#define DF_READ   0x0001u
#define DF_WRITE  0x0002u
#define DF_EXEC   0x0004u
#define DF_FILE   0x0010u
#define DF_DIR    0x0020u
#define DF_CLOSED 0x0080u
#define DF_0400   0x0400u
#define DF_EXISTS 0x8000u

#define MODE_DIR_DEFAULT  (DF_EXISTS | DF_0400 | DF_DIR  | DF_READ | DF_WRITE | DF_EXEC)
#define MODE_FILE_DEFAULT (DF_EXISTS | DF_0400 | DF_CLOSED | DF_FILE | DF_READ | DF_WRITE | DF_EXEC)

#define FAT_ALLOCATED 0x80000000u
#define FAT_NEXT_MASK 0x7FFFFFFFu

typedef struct mc_dirent_parsed {
    uint16_t mode;
    uint32_t length;
    uint8_t  created[8];
    uint32_t cluster;
    uint32_t parent;
    uint8_t  modified[8];
    uint32_t attr;
    char     name[PS2_MC_IMP_NAME_MAX];
} mc_dirent_parsed;

typedef struct mc_card_view {
    const uint8_t *buf;
    size_t         size;
    int            has_ecc;
    uint32_t       page_len;
    uint32_t       ppc;
    uint32_t       spare;
    uint32_t       raw_page;
    uint32_t       cluster_size;
    uint32_t       clusters;
    uint32_t       alloc_offset;
    uint32_t       alloc_end;
    uint32_t       root_cluster;
    uint32_t       ifc_list[32];
} mc_card_view;

typedef struct imp_session {
    ps2_mc_preview_state preview;
    ps2_mc_dir_payload   dirs[PS2_MC_IMP_MAX_SAVES];
    int                  dir_count;
} imp_session;

static pthread_mutex_t g_imp_lock = PTHREAD_MUTEX_INITIALIZER;
static imp_session     g_imp_session;
static char            g_pending_export_dir[PS2_MC_IMP_NAME_MAX];
static int             g_last_ok = 1;
static char            g_last_msg[256];

static uint16_t rd16_le(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t rd32_le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void wr16_le(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void wr32_le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void set_status_locked(int ok, const char *msg) {
    g_last_ok = ok ? 1 : 0;
    snprintf(g_last_msg, sizeof(g_last_msg), "%s", msg ? msg : "");
}

void ps2_mc_import_set_last_status(int ok, const char *msg) {
    pthread_mutex_lock(&g_imp_lock);
    set_status_locked(ok, msg);
    pthread_mutex_unlock(&g_imp_lock);
}

void ps2_mc_import_get_last_status(int *out_ok, char *msg_out, size_t msg_cap) {
    pthread_mutex_lock(&g_imp_lock);
    if (out_ok) *out_ok = g_last_ok;
    if (msg_out && msg_cap > 0) snprintf(msg_out, msg_cap, "%s", g_last_msg);
    pthread_mutex_unlock(&g_imp_lock);
}

static int valid_save_name(const char *name) {
    if (!name || !name[0]) return 0;
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) return 0;
    size_t n = strlen(name);
    if (n == 0 || n >= PS2_MC_IMP_NAME_MAX) return 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)name[i];
        if (c < 0x20u || c == '/' || c == '\\' || c == ':'
            || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|')
            return 0;
    }
    return 1;
}

static void clear_session_locked(void) {
    for (int i = 0; i < g_imp_session.dir_count && i < PS2_MC_IMP_MAX_SAVES; i++) {
        ps2_mc_free_dir_payload(&g_imp_session.dirs[i]);
    }
    memset(&g_imp_session, 0, sizeof(g_imp_session));
}

static void append_char(char *out, size_t cap, size_t *pos, char c) {
    if (*pos + 1 >= cap) return;
    if (c == ' ' && (*pos == 0 || out[*pos - 1] == ' ')) return;
    out[(*pos)++] = c;
    out[*pos] = 0;
}

static void decode_sjis_slice(const uint8_t *raw, size_t len, char *out, size_t cap, size_t *pos) {
    size_t i = 0;
    while (i < len && raw[i] != 0 && *pos + 1 < cap) {
        uint8_t b = raw[i];
        if (b >= 0x20u && b <= 0x7Eu) {
            append_char(out, cap, pos, (char)b);
            i++;
            continue;
        }
        if ((b == 0x81u || b == 0x82u) && i + 1 < len) {
            uint8_t b2 = raw[i + 1];
            char mapped = 0;
            if (b == 0x81u) {
                if (b2 == 0x40u) mapped = ' ';
                else if (b2 == 0x46u) mapped = ':';
                else if (b2 == 0x5Bu || b2 == 0x7Cu) mapped = '-';
                else if (b2 == 0x5Eu) mapped = '/';
                else if (b2 == 0x69u) mapped = '(';
                else if (b2 == 0x6Au) mapped = ')';
                else if (b2 == 0x43u) mapped = ',';
                else if (b2 == 0x44u) mapped = '.';
                else if (b2 == 0x49u) mapped = '!';
                else if (b2 == 0x48u) mapped = '?';
            } else if (b == 0x82u) {
                if (b2 >= 0x4Fu && b2 <= 0x58u) mapped = (char)('0' + (b2 - 0x4Fu));
                else if (b2 >= 0x60u && b2 <= 0x79u) mapped = (char)('A' + (b2 - 0x60u));
                else if (b2 >= 0x81u && b2 <= 0x9Au) mapped = (char)('a' + (b2 - 0x81u));
            }
            if (mapped) append_char(out, cap, pos, mapped);
            i += 2;
            continue;
        }
        if ((b >= 0x81u && b <= 0x9Fu) || (b >= 0xE0u && b <= 0xEFu)) {
            i += (i + 1 < len) ? 2 : 1;
            continue;
        }
        i++;
    }
    while (*pos > 0 && out[*pos - 1] == ' ') out[--(*pos)] = 0;
}

void ps2_mc_decode_icon_title(const uint8_t *blob, uint32_t size, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = 0;
    if (!blob || size < 0x104u || memcmp(blob, "PS2D", 4) != 0) return;

    uint16_t brk = rd16_le(blob + 6);
    const uint8_t *raw = blob + 0xC0u;
    size_t max_len = 0x44u;
    size_t n = 0;
    while (n < max_len && raw[n] != 0) n++;
    if (brk > n) brk = (uint16_t)n;

    size_t pos = 0;
    decode_sjis_slice(raw, brk, out, cap, &pos);
    size_t first_end = pos;

    char line2[96] = "";
    size_t pos2 = 0;
    decode_sjis_slice(raw + brk, n - brk, line2, sizeof(line2), &pos2);
    if (pos2 > 0) {
        if (first_end > 0) {
            snprintf(out + pos, cap - pos, " / %s", line2);
        } else {
            snprintf(out, cap, "%s", line2);
        }
    }
}

static void parse_dirent(const uint8_t *raw, mc_dirent_parsed *d) {
    memset(d, 0, sizeof(*d));
    d->mode = rd16_le(raw + 0);
    d->length = rd32_le(raw + 4);
    memcpy(d->created, raw + 8, 8);
    d->cluster = rd32_le(raw + 16);
    d->parent = rd32_le(raw + 20);
    memcpy(d->modified, raw + 24, 8);
    d->attr = rd32_le(raw + 32);
    size_t n = 0;
    while (n < PS2_MC_IMP_NAME_MAX - 1 && raw[64 + n] != 0) {
        d->name[n] = (char)raw[64 + n];
        n++;
    }
    d->name[n] = 0;
}

static void pack_dirent(uint8_t *out, uint16_t mode, uint32_t length,
                        const uint8_t created[8], const uint8_t modified[8],
                        const char *name) {
    memset(out, 0, PS2_MC_DIRENT_SZ);
    wr16_le(out + 0, mode);
    wr32_le(out + 4, length);
    if (created) memcpy(out + 8, created, 8);
    if (modified) memcpy(out + 24, modified, 8);
    if (name && *name) {
        size_t n = strlen(name);
        if (n >= PS2_MC_IMP_NAME_MAX) n = PS2_MC_IMP_NAME_MAX - 1;
        memcpy(out + 64, name, n);
    }
}

static uint8_t *read_all_from_fd(int fd, size_t *out_len, char *err, size_t err_cap) {
    size_t cap = 64u * 1024u;
    size_t len = 0;
    uint8_t *buf = (uint8_t *)malloc(cap);
    if (!buf) {
        if (err && err_cap) snprintf(err, err_cap, "Out of memory reading save file.");
        return NULL;
    }

    for (;;) {
        if (len == cap) {
            if (cap >= PS2_MC_MAX_READ_SZ) {
                free(buf);
                if (err && err_cap) snprintf(err, err_cap, "Save file exceeds 36 MB limit.");
                return NULL;
            }
            size_t new_cap = cap * 2u;
            if (new_cap > PS2_MC_MAX_READ_SZ) new_cap = PS2_MC_MAX_READ_SZ;
            uint8_t *nb = (uint8_t *)realloc(buf, new_cap);
            if (!nb) {
                free(buf);
                if (err && err_cap) snprintf(err, err_cap, "Out of memory expanding save buffer.");
                return NULL;
            }
            buf = nb;
            cap = new_cap;
        }
        ssize_t got = read(fd, buf + len, cap - len);
        if (got < 0) {
            if (errno == EINTR) continue;
            free(buf);
            if (err && err_cap) snprintf(err, err_cap, "Read failed: %s", strerror(errno));
            return NULL;
        }
        if (got == 0) break;
        len += (size_t)got;
    }

    *out_len = len;
    return buf;
}

static int mc_read_cluster(const mc_card_view *cv, uint32_t cluster, uint8_t *dst) {
    if (cluster >= cv->clusters) return -1;
    if (!cv->has_ecc) {
        size_t off = (size_t)cluster * (size_t)cv->cluster_size;
        if (off + cv->cluster_size > cv->size) return -1;
        memcpy(dst, cv->buf + off, cv->cluster_size);
        return 0;
    }
    uint32_t base_page = cluster * cv->ppc;
    for (uint32_t p = 0; p < cv->ppc; p++) {
        size_t off = (size_t)(base_page + p) * (size_t)cv->raw_page;
        if (off + cv->page_len > cv->size) return -1;
        memcpy(dst + (size_t)p * cv->page_len, cv->buf + off, cv->page_len);
    }
    return 0;
}

static int mc_read_fat(const mc_card_view *cv, uint32_t n, uint32_t *out_val) {
    uint32_t epc = cv->cluster_size / 4u;
    if (epc == 0) return -1;
    uint32_t fat_idx = n / epc;
    uint32_t fat_ent = n % epc;
    uint32_t ind_idx = fat_idx / epc;
    uint32_t ind_ent = fat_idx % epc;
    if (ind_idx >= 32u || cv->ifc_list[ind_idx] == 0u) return -1;

    uint8_t *tmp = (uint8_t *)malloc(cv->cluster_size);
    if (!tmp) return -1;
    if (mc_read_cluster(cv, cv->ifc_list[ind_idx], tmp) != 0) {
        free(tmp);
        return -1;
    }
    uint32_t fat_cluster = rd32_le(tmp + (size_t)ind_ent * 4u);
    if (fat_cluster == 0u || fat_cluster >= cv->clusters) {
        free(tmp);
        return -1;
    }
    if (mc_read_cluster(cv, fat_cluster, tmp) != 0) {
        free(tmp);
        return -1;
    }
    *out_val = rd32_le(tmp + (size_t)fat_ent * 4u);
    free(tmp);
    return 0;
}

static uint8_t *mc_read_chain(const mc_card_view *cv, uint32_t start, uint32_t length,
                              char *err, size_t err_cap) {
    if (length == 0u) return NULL;
    if (length > 16u * 1024u * 1024u) {
        if (err && err_cap) snprintf(err, err_cap, "File exceeds 16 MB limit.");
        return NULL;
    }
    uint32_t need = (length + cv->cluster_size - 1u) / cv->cluster_size;
    size_t alloc_sz = (size_t)need * (size_t)cv->cluster_size;
    uint8_t *out = (uint8_t *)malloc(alloc_sz);
    uint8_t *visited = (uint8_t *)calloc(cv->alloc_end ? cv->alloc_end : 1u, 1u);
    if (!out || !visited) {
        free(out);
        free(visited);
        if (err && err_cap) snprintf(err, err_cap, "Out of memory reading cluster chain.");
        return NULL;
    }

    uint32_t cur = start;
    for (uint32_t i = 0; i < need; i++) {
        if (cur >= cv->alloc_end) {
            if (err && err_cap) snprintf(err, err_cap, "Corrupt card: cluster out of range.");
            free(out);
            free(visited);
            return NULL;
        }
        if (visited[cur]) {
            if (err && err_cap) snprintf(err, err_cap, "Corrupt card: cluster loop detected.");
            free(out);
            free(visited);
            return NULL;
        }
        visited[cur] = 1u;
        if (mc_read_cluster(cv, cv->alloc_offset + cur, out + (size_t)i * cv->cluster_size) != 0) {
            if (err && err_cap) snprintf(err, err_cap, "Corrupt card: short cluster read.");
            free(out);
            free(visited);
            return NULL;
        }
        if (i + 1u < need) {
            uint32_t val = 0;
            if (mc_read_fat(cv, cur, &val) != 0 || !(val & FAT_ALLOCATED)) {
                if (err && err_cap) snprintf(err, err_cap, "Corrupt card: broken FAT chain.");
                free(out);
                free(visited);
                return NULL;
            }
            uint32_t nxt = val & FAT_NEXT_MASK;
            if (nxt == FAT_NEXT_MASK) {
                if (err && err_cap) snprintf(err, err_cap, "Corrupt card: truncated FAT chain.");
                free(out);
                free(visited);
                return NULL;
            }
            cur = nxt;
        }
    }

    free(visited);
    return out;
}

static int parse_ps2_card(const uint8_t *buf, size_t size, imp_session *sess,
                          char *err, size_t err_cap) {
    mc_card_view cv;
    memset(&cv, 0, sizeof(cv));
    cv.buf = buf;
    cv.size = size;

    if (size < 0x154u || memcmp(buf, PS2_MC_MAGIC_STR, PS2_MC_MAGIC_LEN) != 0) {
        snprintf(err, err_cap, "Not a valid PS2 memory card image.");
        return -1;
    }

    cv.page_len = rd16_le(buf + 0x28);
    cv.ppc = rd16_le(buf + 0x2A);
    cv.clusters = rd32_le(buf + 0x30);
    cv.alloc_offset = rd32_le(buf + 0x34);
    cv.alloc_end = rd32_le(buf + 0x38);
    cv.root_cluster = rd32_le(buf + 0x3C);
    for (int i = 0; i < 32; i++) {
        cv.ifc_list[i] = rd32_le(buf + 0x50 + (size_t)i * 4u);
    }

    if (cv.page_len < 128u || (cv.page_len % 128u) != 0u || cv.page_len > 8192u
        || cv.ppc < 1u || cv.ppc > 16u || cv.clusters < 16u || cv.clusters > (1u << 22)) {
        snprintf(err, err_cap, "Invalid PS2 memory card superblock geometry.");
        return -1;
    }
    if (cv.alloc_end == 0u || cv.alloc_offset + cv.alloc_end > cv.clusters
        || cv.root_cluster >= cv.alloc_end) {
        snprintf(err, err_cap, "Invalid PS2 memory card allocation area.");
        return -1;
    }

    cv.cluster_size = cv.page_len * cv.ppc;
    cv.spare = ((cv.page_len + 127u) / 128u) * 4u;
    uint64_t pages = (uint64_t)cv.clusters * (uint64_t)cv.ppc;
    uint64_t plain_sz = pages * (uint64_t)cv.page_len;
    uint64_t ecc_sz = pages * (uint64_t)(cv.page_len + cv.spare);
    if ((uint64_t)size == ecc_sz) {
        cv.has_ecc = 1;
    } else if ((uint64_t)size == plain_sz) {
        cv.has_ecc = 0;
    } else {
        snprintf(err, err_cap, "Memory card image size mismatch (%zu bytes).", size);
        return -1;
    }
    cv.raw_page = cv.page_len + (cv.has_ecc ? cv.spare : 0u);

    uint8_t *root0_buf = mc_read_chain(&cv, cv.root_cluster, PS2_MC_DIRENT_SZ, err, err_cap);
    if (!root0_buf) return -1;
    mc_dirent_parsed root0;
    parse_dirent(root0_buf, &root0);
    free(root0_buf);

    if (!(root0.mode & DF_DIR) || root0.length < 2u || root0.length > 4096u) {
        snprintf(err, err_cap, "Memory card root directory is unformatted or damaged.");
        return -1;
    }

    uint8_t *root_blob = mc_read_chain(&cv, cv.root_cluster, root0.length * PS2_MC_DIRENT_SZ, err, err_cap);
    if (!root_blob) return -1;

    sess->preview.src_kind = PS2_MC_SRC_PS2_CARD;
    sess->preview.has_ecc = cv.has_ecc;
    sess->preview.src_bytes = (uint32_t)size;

    for (uint32_t i = 2u; i < root0.length && sess->dir_count < PS2_MC_IMP_MAX_SAVES; i++) {
        mc_dirent_parsed de;
        parse_dirent(root_blob + (size_t)i * PS2_MC_DIRENT_SZ, &de);
        if (!(de.mode & DF_EXISTS) || !(de.mode & DF_DIR)) continue;
        if (!valid_save_name(de.name)) continue;
        if (de.length < 2u || de.length > 512u) continue;

        char sub_err[128] = "";
        uint8_t *sub_blob = mc_read_chain(&cv, de.cluster, de.length * PS2_MC_DIRENT_SZ, sub_err, sizeof(sub_err));
        if (!sub_blob) continue;

        int max_files = (int)(de.length - 2u);
        if (max_files > PS2_MC_IMP_MAX_FILES) max_files = PS2_MC_IMP_MAX_FILES;

        ps2_mc_dir_payload *dst = &sess->dirs[sess->dir_count];
        memset(dst, 0, sizeof(*dst));
        snprintf(dst->dir_name, sizeof(dst->dir_name), "%s", de.name);
        memcpy(dst->created, de.created, 8);
        memcpy(dst->modified, de.modified, 8);
        dst->mode = de.mode;
        if (max_files > 0) {
            dst->files = (ps2_mc_file_blob *)calloc((size_t)max_files, sizeof(ps2_mc_file_blob));
            if (!dst->files) {
                free(sub_blob);
                continue;
            }
        }

        int valid_dir = 1;
        for (uint32_t j = 2u; j < de.length && dst->file_count < max_files; j++) {
            mc_dirent_parsed fe;
            parse_dirent(sub_blob + (size_t)j * PS2_MC_DIRENT_SZ, &fe);
            if (!(fe.mode & DF_EXISTS) || (fe.mode & DF_DIR) || !(fe.mode & DF_FILE)) continue;
            if (!valid_save_name(fe.name)) continue;

            ps2_mc_file_blob *fb = &dst->files[dst->file_count];
            snprintf(fb->name, sizeof(fb->name), "%s", fe.name);
            memcpy(fb->created, fe.created, 8);
            memcpy(fb->modified, fe.modified, 8);
            fb->mode = fe.mode;
            fb->size = fe.length;
            if (fe.length > 0u) {
                uint8_t *raw = mc_read_chain(&cv, fe.cluster, fe.length, sub_err, sizeof(sub_err));
                if (!raw) {
                    valid_dir = 0;
                    break;
                }
                fb->data = (uint8_t *)malloc(fe.length);
                if (!fb->data) {
                    free(raw);
                    valid_dir = 0;
                    break;
                }
                memcpy(fb->data, raw, fe.length);
                free(raw);
            }
            dst->file_count++;
        }
        free(sub_blob);

        if (!valid_dir) {
            ps2_mc_free_dir_payload(dst);
            continue;
        }
        sess->dir_count++;
    }

    free(root_blob);
    if (sess->dir_count == 0) {
        snprintf(err, err_cap, "No save folders found in this memory card image.");
        return -1;
    }
    return 0;
}

static int parse_psu(const uint8_t *buf, size_t size, imp_session *sess,
                     char *err, size_t err_cap) {
    if (size < 3u * PS2_MC_DIRENT_SZ) {
        snprintf(err, err_cap, "File is too short to be a .psu save.");
        return -1;
    }
    mc_dirent_parsed h0, h1, h2;
    parse_dirent(buf + 0, &h0);
    parse_dirent(buf + PS2_MC_DIRENT_SZ, &h1);
    parse_dirent(buf + 2u * PS2_MC_DIRENT_SZ, &h2);
    if (!(h0.mode & DF_DIR) || !(h1.mode & DF_DIR) || !(h2.mode & DF_DIR) || h0.length < 2u) {
        snprintf(err, err_cap, "Unrecognized save format (expected .ps2/.mcd card or .psu save).");
        return -1;
    }
    if (!valid_save_name(h0.name)) {
        snprintf(err, err_cap, "Invalid folder name inside .psu save.");
        return -1;
    }
    int count = (int)(h0.length - 2u);
    if (count < 0 || count > PS2_MC_IMP_MAX_FILES) {
        snprintf(err, err_cap, ".psu save has unsupported file count (%d).", count);
        return -1;
    }

    ps2_mc_dir_payload *dst = &sess->dirs[0];
    memset(dst, 0, sizeof(*dst));
    snprintf(dst->dir_name, sizeof(dst->dir_name), "%s", h0.name);
    memcpy(dst->created, h0.created, 8);
    memcpy(dst->modified, h0.modified, 8);
    dst->mode = h0.mode;
    if (count > 0) {
        dst->files = (ps2_mc_file_blob *)calloc((size_t)count, sizeof(ps2_mc_file_blob));
        if (!dst->files) {
            snprintf(err, err_cap, "Out of memory parsing .psu save.");
            return -1;
        }
    }

    size_t pos = 3u * PS2_MC_DIRENT_SZ;
    for (int i = 0; i < count; i++) {
        if (pos + PS2_MC_DIRENT_SZ > size) {
            ps2_mc_free_dir_payload(dst);
            snprintf(err, err_cap, ".psu save is truncated at file header %d.", i + 1);
            return -1;
        }
        mc_dirent_parsed fe;
        parse_dirent(buf + pos, &fe);
        pos += PS2_MC_DIRENT_SZ;
        if ((fe.mode & DF_DIR) || !(fe.mode & DF_FILE) || !valid_save_name(fe.name)) {
            ps2_mc_free_dir_payload(dst);
            snprintf(err, err_cap, ".psu save contains invalid entry '%s'.", fe.name);
            return -1;
        }
        if ((size_t)fe.length > size - pos) {
            ps2_mc_free_dir_payload(dst);
            snprintf(err, err_cap, ".psu save is truncated inside '%s'.", fe.name);
            return -1;
        }
        ps2_mc_file_blob *fb = &dst->files[dst->file_count];
        snprintf(fb->name, sizeof(fb->name), "%s", fe.name);
        memcpy(fb->created, fe.created, 8);
        memcpy(fb->modified, fe.modified, 8);
        fb->mode = fe.mode;
        fb->size = fe.length;
        if (fe.length > 0u) {
            fb->data = (uint8_t *)malloc(fe.length);
            if (!fb->data) {
                ps2_mc_free_dir_payload(dst);
                snprintf(err, err_cap, "Out of memory copying '%s'.", fe.name);
                return -1;
            }
            memcpy(fb->data, buf + pos, fe.length);
        }
        dst->file_count++;
        size_t pad = (PS2_MC_PSU_CLUSTER - ((size_t)fe.length % PS2_MC_PSU_CLUSTER)) % PS2_MC_PSU_CLUSTER;
        if (pad > size - (pos + (size_t)fe.length)) {
            pos = size;
        } else {
            pos += (size_t)fe.length + pad;
        }
    }

    sess->dir_count = 1;
    sess->preview.src_kind = PS2_MC_SRC_PSU;
    sess->preview.has_ecc = 0;
    sess->preview.src_bytes = (uint32_t)size;
    return 0;
}

static void populate_preview_locked(void) {
    ps2_mc_slot_dir_info existing[PS2_MC_IMP_MAX_SAVES];
    int existing_n = ps2_memcard_list_dirs(0, existing, PS2_MC_IMP_MAX_SAVES, NULL);
    if (existing_n < 0) existing_n = 0;

    g_imp_session.preview.count = g_imp_session.dir_count;
    g_imp_session.preview.recommended_idx = 0;
    int found_ac5 = 0;

    for (int i = 0; i < g_imp_session.dir_count; i++) {
        const ps2_mc_dir_payload *d = &g_imp_session.dirs[i];
        ps2_mc_preview_entry *pe = &g_imp_session.preview.entries[i];
        memset(pe, 0, sizeof(*pe));
        snprintf(pe->dir_name, sizeof(pe->dir_name), "%s", d->dir_name);
        pe->file_count = d->file_count;

        uint32_t total = 0u;
        for (int j = 0; j < d->file_count; j++) {
            total += d->files[j].size;
            if (strcasecmp(d->files[j].name, "icon.sys") == 0 && d->files[j].data) {
                ps2_mc_decode_icon_title(d->files[j].data, d->files[j].size,
                                         pe->title, sizeof(pe->title));
            }
        }
        pe->total_bytes = total;

        if (strncmp(d->dir_name, "BASLUS-20851", 12) == 0) {
            pe->is_ac5_ntscu = 1;
            pe->region_mismatch = 0;
            snprintf(pe->region_tag, sizeof(pe->region_tag), "NTSC-U (AC5)");
            if (!found_ac5) {
                g_imp_session.preview.recommended_idx = i;
                found_ac5 = 1;
            }
        } else if (strncmp(d->dir_name, "BESLES-53020", 12) == 0) {
            pe->region_mismatch = 1;
            snprintf(pe->region_tag, sizeof(pe->region_tag), "PAL AC5 (Mismatch)");
        } else if (strncmp(d->dir_name, "BISLPS-25418", 12) == 0) {
            pe->region_mismatch = 1;
            snprintf(pe->region_tag, sizeof(pe->region_tag), "JP AC5 (Mismatch)");
        } else if (strncmp(d->dir_name, "BA", 2) == 0) {
            snprintf(pe->region_tag, sizeof(pe->region_tag), "USA (Other)");
        } else if (strncmp(d->dir_name, "BE", 2) == 0) {
            snprintf(pe->region_tag, sizeof(pe->region_tag), "PAL (Other)");
        } else if (strncmp(d->dir_name, "BI", 2) == 0) {
            snprintf(pe->region_tag, sizeof(pe->region_tag), "JP (Other)");
        } else {
            snprintf(pe->region_tag, sizeof(pe->region_tag), "Other");
        }

        for (int k = 0; k < existing_n; k++) {
            if (strcmp(existing[k].dir_name, d->dir_name) == 0) {
                pe->will_overwrite = 1;
                break;
            }
        }
    }
}

static int inspect_buffer(const uint8_t *buf, size_t len, const char *display_name) {
    char err[256] = "";
    int rc = -1;

    pthread_mutex_lock(&g_imp_lock);
    clear_session_locked();
    snprintf(g_imp_session.preview.src_name, sizeof(g_imp_session.preview.src_name),
             "%s", (display_name && *display_name) ? display_name : "save");
    g_imp_session.preview.src_bytes = (uint32_t)len;

    if (len >= 0x154u && memcmp(buf, PS2_MC_MAGIC_STR, PS2_MC_MAGIC_LEN) == 0) {
        rc = parse_ps2_card(buf, len, &g_imp_session, err, sizeof(err));
    } else {
        rc = parse_psu(buf, len, &g_imp_session, err, sizeof(err));
    }

    g_imp_session.preview.pending = 1;
    if (rc != 0) {
        clear_session_locked();
        g_imp_session.preview.pending = 1;
        g_imp_session.preview.error = 1;
        snprintf(g_imp_session.preview.src_name, sizeof(g_imp_session.preview.src_name),
                 "%s", (display_name && *display_name) ? display_name : "save");
        snprintf(g_imp_session.preview.error_msg, sizeof(g_imp_session.preview.error_msg),
                 "%s", err[0] ? err : "Failed to parse save file.");
        set_status_locked(0, g_imp_session.preview.error_msg);
        pthread_mutex_unlock(&g_imp_lock);
        return -1;
    }

    populate_preview_locked();
    pthread_mutex_unlock(&g_imp_lock);
    ps2_log("mc-import: inspected '%s' (%d save(s), kind=%d, ecc=%d)",
            (display_name && *display_name) ? display_name : "save",
            g_imp_session.dir_count, (int)g_imp_session.preview.src_kind,
            g_imp_session.preview.has_ecc);
    return 0;
}

int ps2_mc_import_inspect_fd(int fd, const char *display_name) {
    if (fd < 0) return -1;
    size_t len = 0;
    char err[256] = "";
    uint8_t *buf = read_all_from_fd(fd, &len, err, sizeof(err));
    close(fd);
    if (!buf) {
        pthread_mutex_lock(&g_imp_lock);
        clear_session_locked();
        g_imp_session.preview.pending = 1;
        g_imp_session.preview.error = 1;
        snprintf(g_imp_session.preview.src_name, sizeof(g_imp_session.preview.src_name),
                 "%s", (display_name && *display_name) ? display_name : "save");
        snprintf(g_imp_session.preview.error_msg, sizeof(g_imp_session.preview.error_msg),
                 "%s", err[0] ? err : "Could not read save file.");
        set_status_locked(0, g_imp_session.preview.error_msg);
        pthread_mutex_unlock(&g_imp_lock);
        return -1;
    }
    int rc = inspect_buffer(buf, len, display_name);
    free(buf);
    return rc;
}

int ps2_mc_import_inspect_path(const char *path) {
    if (!path || !*path) return -1;
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        char msg[256];
        snprintf(msg, sizeof(msg), "Cannot open '%s': %s", path, strerror(errno));
        pthread_mutex_lock(&g_imp_lock);
        clear_session_locked();
        g_imp_session.preview.pending = 1;
        g_imp_session.preview.error = 1;
        snprintf(g_imp_session.preview.src_name, sizeof(g_imp_session.preview.src_name), "%s", path);
        snprintf(g_imp_session.preview.error_msg, sizeof(g_imp_session.preview.error_msg), "%s", msg);
        set_status_locked(0, msg);
        pthread_mutex_unlock(&g_imp_lock);
        return -1;
    }
    const char *base = strrchr(path, '/');
    return ps2_mc_import_inspect_fd(fd, base ? base + 1 : path);
}

void ps2_mc_import_get_preview(ps2_mc_preview_state *out) {
    if (!out) return;
    pthread_mutex_lock(&g_imp_lock);
    *out = g_imp_session.preview;
    pthread_mutex_unlock(&g_imp_lock);
}

int ps2_mc_import_apply(int save_index, int port, char *msg_out, size_t msg_cap) {
    pthread_mutex_lock(&g_imp_lock);
    if (g_imp_session.preview.error || save_index < 0 || save_index >= g_imp_session.dir_count) {
        const char *m = "Invalid save selection.";
        set_status_locked(0, m);
        if (msg_out && msg_cap) snprintf(msg_out, msg_cap, "%s", m);
        pthread_mutex_unlock(&g_imp_lock);
        return -1;
    }

    char backup_path[1024] = "";
    char err[256] = "";
    char dir_name[PS2_MC_IMP_NAME_MAX];
    snprintf(dir_name, sizeof(dir_name), "%s", g_imp_session.dirs[save_index].dir_name);
    int nfiles = g_imp_session.dirs[save_index].file_count;

    int rc = ps2_memcard_import_dir(port, &g_imp_session.dirs[save_index],
                                    backup_path, sizeof(backup_path), err, sizeof(err));
    clear_session_locked();

    char msg[256];
    if (rc == 0) {
        if (backup_path[0]) {
            snprintf(msg, sizeof(msg),
                     "Imported %s (%d file%s). Previous card backed up. Load from game menu or restart.",
                     dir_name, nfiles, nfiles == 1 ? "" : "s");
        } else {
            snprintf(msg, sizeof(msg),
                     "Imported %s (%d file%s) to Slot %d. Load from game menu or restart.",
                     dir_name, nfiles, nfiles == 1 ? "" : "s", port + 1);
        }
        set_status_locked(1, msg);
    } else {
        snprintf(msg, sizeof(msg), "%s", err[0] ? err : "Save import failed.");
        set_status_locked(0, msg);
    }
    if (msg_out && msg_cap) snprintf(msg_out, msg_cap, "%s", msg);
    pthread_mutex_unlock(&g_imp_lock);
    return rc;
}

void ps2_mc_import_discard(void) {
    pthread_mutex_lock(&g_imp_lock);
    clear_session_locked();
    pthread_mutex_unlock(&g_imp_lock);
}

void ps2_mc_import_set_pending_export(const char *dir_name) {
    pthread_mutex_lock(&g_imp_lock);
    snprintf(g_pending_export_dir, sizeof(g_pending_export_dir), "%s", dir_name ? dir_name : "");
    pthread_mutex_unlock(&g_imp_lock);
}

static uint8_t *build_psu_bytes(const ps2_mc_dir_payload *dir, size_t *out_len) {
    if (!dir || !out_len) return NULL;
    size_t total = 3u * PS2_MC_DIRENT_SZ;
    for (int i = 0; i < dir->file_count; i++) {
        size_t sz = dir->files[i].size;
        size_t pad = (PS2_MC_PSU_CLUSTER - (sz % PS2_MC_PSU_CLUSTER)) % PS2_MC_PSU_CLUSTER;
        total += PS2_MC_DIRENT_SZ + sz + pad;
    }

    uint8_t *buf = (uint8_t *)calloc(1u, total);
    if (!buf) return NULL;

    size_t pos = 0;
    uint16_t dmode = (uint16_t)(dir->mode ? (dir->mode | DF_EXISTS | DF_DIR) : MODE_DIR_DEFAULT);
    pack_dirent(buf + pos, dmode, (uint32_t)(dir->file_count + 2),
                dir->created, dir->modified, dir->dir_name);
    pos += PS2_MC_DIRENT_SZ;
    pack_dirent(buf + pos, (uint16_t)MODE_DIR_DEFAULT, 0u, dir->created, dir->created, ".");
    pos += PS2_MC_DIRENT_SZ;
    pack_dirent(buf + pos, (uint16_t)MODE_DIR_DEFAULT, 0u, dir->created, dir->created, "..");
    pos += PS2_MC_DIRENT_SZ;

    for (int i = 0; i < dir->file_count; i++) {
        const ps2_mc_file_blob *fb = &dir->files[i];
        uint16_t fmode = (uint16_t)(fb->mode ? (fb->mode | DF_EXISTS | DF_FILE) : MODE_FILE_DEFAULT);
        pack_dirent(buf + pos, fmode, fb->size, fb->created, fb->modified, fb->name);
        pos += PS2_MC_DIRENT_SZ;
        if (fb->size > 0u && fb->data) {
            memcpy(buf + pos, fb->data, fb->size);
        }
        size_t pad = (PS2_MC_PSU_CLUSTER - ((size_t)fb->size % PS2_MC_PSU_CLUSTER)) % PS2_MC_PSU_CLUSTER;
        pos += (size_t)fb->size + pad;
    }

    *out_len = total;
    return buf;
}

static int write_all_fd(int fd, const uint8_t *buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, buf + off, len - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        off += (size_t)n;
    }
    fsync(fd);
    return 0;
}

static int export_dir_to_fd_impl(int port, const char *dir_name, int fd,
                                 const char *display_name, char *msg_out, size_t msg_cap) {
    if (!dir_name || !dir_name[0] || fd < 0) {
        if (fd >= 0) close(fd);
        const char *m = "No save selected for export.";
        ps2_mc_import_set_last_status(0, m);
        if (msg_out && msg_cap) snprintf(msg_out, msg_cap, "%s", m);
        return -1;
    }

    ps2_mc_dir_payload dir;
    char err[256] = "";
    if (ps2_memcard_read_dir(port, dir_name, &dir, err, sizeof(err)) != 0) {
        close(fd);
        const char *m = err[0] ? err : "Failed reading save from Slot 1.";
        ps2_mc_import_set_last_status(0, m);
        if (msg_out && msg_cap) snprintf(msg_out, msg_cap, "%s", m);
        return -1;
    }

    size_t psu_len = 0;
    uint8_t *psu = build_psu_bytes(&dir, &psu_len);
    int nfiles = dir.file_count;
    ps2_mc_free_dir_payload(&dir);
    if (!psu) {
        close(fd);
        const char *m = "Out of memory building .psu export.";
        ps2_mc_import_set_last_status(0, m);
        if (msg_out && msg_cap) snprintf(msg_out, msg_cap, "%s", m);
        return -1;
    }

    int wrc = write_all_fd(fd, psu, psu_len);
    int saved_errno = errno;
    free(psu);
    close(fd);

    char msg[256];
    if (wrc != 0) {
        snprintf(msg, sizeof(msg), "Export write failed: %s", strerror(saved_errno));
        ps2_mc_import_set_last_status(0, msg);
        if (msg_out && msg_cap) snprintf(msg_out, msg_cap, "%s", msg);
        return -1;
    }

    snprintf(msg, sizeof(msg), "Exported %s (%d file%s, %u KB) -> %s",
             dir_name, nfiles, nfiles == 1 ? "" : "s",
             (unsigned)((psu_len + 1023u) / 1024u),
             (display_name && *display_name) ? display_name : "save.psu");
    ps2_mc_import_set_last_status(1, msg);
    if (msg_out && msg_cap) snprintf(msg_out, msg_cap, "%s", msg);
    ps2_log("mc-export: %s", msg);
    return 0;
}

int ps2_mc_export_to_fd(int fd, const char *display_name) {
    char dir_name[PS2_MC_IMP_NAME_MAX];
    pthread_mutex_lock(&g_imp_lock);
    snprintf(dir_name, sizeof(dir_name), "%s", g_pending_export_dir);
    g_pending_export_dir[0] = 0;
    pthread_mutex_unlock(&g_imp_lock);
    return export_dir_to_fd_impl(0, dir_name, fd, display_name, NULL, 0);
}

int ps2_mc_export_to_path(int port, const char *dir_name, const char *out_path,
                          char *msg_out, size_t msg_cap) {
    if (!out_path || !*out_path) {
        const char *m = "Invalid export path.";
        ps2_mc_import_set_last_status(0, m);
        if (msg_out && msg_cap) snprintf(msg_out, msg_cap, "%s", m);
        return -1;
    }
    int fd = open(out_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        char msg[256];
        snprintf(msg, sizeof(msg), "Cannot create '%s': %s", out_path, strerror(errno));
        ps2_mc_import_set_last_status(0, msg);
        if (msg_out && msg_cap) snprintf(msg_out, msg_cap, "%s", msg);
        return -1;
    }
    const char *base = strrchr(out_path, '/');
    return export_dir_to_fd_impl(port, dir_name, fd, base ? base + 1 : out_path, msg_out, msg_cap);
}
