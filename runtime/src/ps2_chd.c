/*
 * Copyright (c) 2026 Noe Marley Ginting
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef _WIN32
#define _FILE_OFFSET_BITS 64
#endif

#include "ps2_chd.h"
#include <libchdr/chd.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CHD_ISO_SECTOR     2048u
#define CHD_PVD_LSN        16u
#define CHD_CACHE_TARGET   (4u << 20)
#define CHD_CACHE_MIN      16u
#define CHD_CACHE_MAX      256u
#define CHD_READAHEAD_BUDGET (1u << 20)

typedef struct {
    int fd;
    u64 pos;
    u64 size;
} chd_fd_ctx;

typedef struct {
    u32 hunk_idx;
    u64 lru_tick;
    int valid;
} chd_cache_slot;

struct ps2_chd {
    chd_fd_ctx      fd_ctx;
    chd_file       *chd;
    u32             version;
    u32             hunk_bytes;
    u32             unit_bytes;
    u32             units_per_hunk;
    u32             total_hunks;
    u32             sector_data_off;
    u32             cache_slots;
    u8             *cache_data;
    chd_cache_slot *cache_meta;
    u64             lru_clock;
    u64             cache_hits;
    u64             cache_misses;
    u64             bytes_decompressed;
    char            codecs[32];
};

static ssize_t pread_retry(int fd, void *buf, size_t n, off_t off) {
    for (;;) {
        ssize_t r = pread(fd, buf, n, off);
        if (r < 0 && errno == EINTR) continue;
        return r;
    }
}

static uint64_t cf_fsize(void *argp) {
    chd_fd_ctx *ctx = (chd_fd_ctx *)argp;
    if (!ctx || ctx->fd < 0) return (uint64_t)-1;
    return ctx->size;
}

static size_t cf_fread(void *ptr, size_t size, size_t nmemb, void *argp) {
    chd_fd_ctx *ctx = (chd_fd_ctx *)argp;
    if (!ctx || ctx->fd < 0 || size == 0 || nmemb == 0) return 0;
    if (ctx->pos >= ctx->size) return 0;

    if (nmemb > (size_t)-1 / size) return 0;
    size_t want = size * nmemb;
    u64 avail = ctx->size - ctx->pos;
    if ((u64)want > avail) want = (size_t)avail;

    u8 *dst = (u8 *)ptr;
    size_t got = 0;
    while (got < want) {
        ssize_t r = pread_retry(ctx->fd, dst + got, want - got,
                                (off_t)(ctx->pos + got));
        if (r <= 0) break;
        got += (size_t)r;
    }
    ctx->pos += got;
    return got / size;
}

static int cf_fseek(void *argp, int64_t offset, int whence) {
    chd_fd_ctx *ctx = (chd_fd_ctx *)argp;
    if (!ctx || ctx->fd < 0) return -1;

    int64_t base = 0;
    switch (whence) {
    case SEEK_SET: base = 0; break;
    case SEEK_CUR: base = (int64_t)ctx->pos; break;
    case SEEK_END: base = (int64_t)ctx->size; break;
    default: return -1;
    }
    int64_t target = base + offset;
    if (target < 0) return -1;
    ctx->pos = (u64)target;
    return 0;
}

/* Ownership of fd remains with ps2_vfs (closed once by fclose(image_fp)). */
static int cf_fclose(void *argp) {
    (void)argp;
    return 0;
}

static const core_file_callbacks k_chd_fd_callbacks = {
    .fsize  = cf_fsize,
    .fread  = cf_fread,
    .fclose = cf_fclose,
    .fseek  = cf_fseek,
};

static u64 detect_fd_size(int fd) {
    struct stat st;
    if (fstat(fd, &st) == 0 && st.st_size > 0) {
        return (u64)st.st_size;
    }
    off_t end = lseek(fd, 0, SEEK_END);
    if (end > 0) {
        return (u64)end;
    }
    return 0;
}

static void format_codecs(const chd_header *hdr, char *out, size_t cap) {
    size_t pos = 0;
    out[0] = 0;
    for (int i = 0; i < 4; i++) {
        u32 tag = hdr->compression[i];
        if (!tag) continue;
        char c0 = (char)((tag >> 24) & 0xFFu);
        char c1 = (char)((tag >> 16) & 0xFFu);
        char c2 = (char)((tag >> 8) & 0xFFu);
        char c3 = (char)(tag & 0xFFu);
        int w = snprintf(out + pos, cap - pos, "%s%c%c%c%c",
                         pos ? "," : "", c0, c1, c2, c3);
        if (w <= 0 || (size_t)w >= cap - pos) break;
        pos += (size_t)w;
    }
    if (!pos) snprintf(out, cap, "none");
}

static const u8 *chd_get_hunk(ps2_chd *c, u32 hunk_idx) {
    if (hunk_idx >= c->total_hunks) return NULL;

    u32 victim = 0;
    u64 oldest = ~(u64)0;
    for (u32 i = 0; i < c->cache_slots; i++) {
        chd_cache_slot *s = &c->cache_meta[i];
        if (s->valid && s->hunk_idx == hunk_idx) {
            s->lru_tick = ++c->lru_clock;
            c->cache_hits++;
            return c->cache_data + (size_t)i * c->hunk_bytes;
        }
        if (!s->valid) {
            victim = i;
            oldest = 0;
        } else if (oldest != 0 && s->lru_tick < oldest) {
            oldest = s->lru_tick;
            victim = i;
        }
    }

    u8 *dst = c->cache_data + (size_t)victim * c->hunk_bytes;
    chd_error err = chd_read(c->chd, hunk_idx, dst);
    if (err != CHDERR_NONE) {
        c->cache_meta[victim].valid = 0;
        ps2_log("chd: chd_read(hunk=%u) failed: %s", hunk_idx, chd_error_string(err));
        return NULL;
    }

    c->cache_meta[victim].hunk_idx = hunk_idx;
    c->cache_meta[victim].lru_tick = ++c->lru_clock;
    c->cache_meta[victim].valid = 1;
    c->cache_misses++;
    c->bytes_decompressed += c->hunk_bytes;
    return dst;
}

int ps2_chd_probe_fd(int fd) {
    u8 magic[8];
    if (fd < 0) return 0;
    if (pread_retry(fd, magic, sizeof magic, 0) != (ssize_t)sizeof magic) {
        return 0;
    }
    return memcmp(magic, "MComprHD", 8) == 0 ? 1 : 0;
}

ps2_chd *ps2_chd_open_fd(int fd, const char *label) {
    if (fd < 0) return NULL;
    u64 fsz = detect_fd_size(fd);
    if (fsz == 0) {
        ps2_log("chd: '%s' (fd=%d) reports empty/unknown size",
                label ? label : "?", fd);
        return NULL;
    }

    ps2_chd *c = (ps2_chd *)calloc(1, sizeof *c);
    if (!c) {
        ps2_log("chd: out of memory allocating context");
        return NULL;
    }
    c->fd_ctx.fd = fd;
    c->fd_ctx.pos = 0;
    c->fd_ctx.size = fsz;

    chd_error err = chd_open_core_file_callbacks(
        &k_chd_fd_callbacks, &c->fd_ctx, CHD_OPEN_READ, NULL, &c->chd);
    if (err != CHDERR_NONE || !c->chd) {
        ps2_log("chd: failed to open '%s': %s",
                label ? label : "?", chd_error_string(err));
        free(c);
        return NULL;
    }

    const chd_header *hdr = chd_get_header(c->chd);
    if (!hdr || hdr->hunkbytes == 0 || hdr->unitbytes < CHD_ISO_SECTOR
        || (hdr->hunkbytes % hdr->unitbytes) != 0 || hdr->totalhunks == 0) {
        ps2_log("chd: unsupported geometry in '%s' (v%u unit=%u hunk=%u hunks=%u)",
                label ? label : "?",
                hdr ? hdr->version : 0u,
                hdr ? hdr->unitbytes : 0u,
                hdr ? hdr->hunkbytes : 0u,
                hdr ? hdr->totalhunks : 0u);
        ps2_chd_close(c);
        return NULL;
    }

    c->version = hdr->version;
    c->hunk_bytes = hdr->hunkbytes;
    c->unit_bytes = hdr->unitbytes;
    c->units_per_hunk = hdr->hunkbytes / hdr->unitbytes;
    c->total_hunks = hdr->totalhunks;
    format_codecs(hdr, c->codecs, sizeof c->codecs);

    /* Optional compressed read-ahead window reduces pread transactions on SD/SAF. */
    chd_set_cache_budget(c->chd, CHD_READAHEAD_BUDGET);

    u32 slots = CHD_CACHE_TARGET / c->hunk_bytes;
    if (slots < CHD_CACHE_MIN) slots = CHD_CACHE_MIN;
    if (slots > CHD_CACHE_MAX) slots = CHD_CACHE_MAX;
    c->cache_slots = slots;
    c->cache_data = (u8 *)malloc((size_t)slots * c->hunk_bytes);
    c->cache_meta = (chd_cache_slot *)calloc(slots, sizeof *c->cache_meta);
    if (!c->cache_data || !c->cache_meta) {
        ps2_log("chd: out of memory allocating %u-slot hunk cache (%u bytes/hunk)",
                slots, c->hunk_bytes);
        ps2_chd_close(c);
        return NULL;
    }

    /* Probe LSN 16 to detect ISO9660 user-data offset (createdvd vs legacy createcd). */
    u32 pvd_hunk = CHD_PVD_LSN / c->units_per_hunk;
    u32 pvd_unit = CHD_PVD_LSN % c->units_per_hunk;
    const u8 *hbuf = chd_get_hunk(c, pvd_hunk);
    if (!hbuf) {
        ps2_log("chd: cannot read LSN %u from '%s'", CHD_PVD_LSN, label ? label : "?");
        ps2_chd_close(c);
        return NULL;
    }
    const u8 *u = hbuf + (size_t)pvd_unit * c->unit_bytes;

    static const u32 k_dvd_offs[] = { 0u };
    static const u32 k_cd_offs[]  = { 0u, 16u, 24u };
    const u32 *offs = (c->unit_bytes == CHD_ISO_SECTOR) ? k_dvd_offs : k_cd_offs;
    size_t noffs = (c->unit_bytes == CHD_ISO_SECTOR)
                 ? (sizeof k_dvd_offs / sizeof k_dvd_offs[0])
                 : (sizeof k_cd_offs / sizeof k_cd_offs[0]);

    int found = 0;
    for (size_t i = 0; i < noffs; i++) {
        u32 off = offs[i];
        if (off + CHD_ISO_SECTOR > c->unit_bytes) continue;
        if (memcmp(u + off + 1u, "CD001", 5) == 0) {
            c->sector_data_off = off;
            found = 1;
            break;
        }
    }
    if (!found) {
        ps2_log("chd: '%s' has no ISO9660 PVD ('CD001') at LSN %u (unit=%u)",
                label ? label : "?", CHD_PVD_LSN, c->unit_bytes);
        ps2_chd_close(c);
        return NULL;
    }

    ps2_log("chd: opened '%s' (v%u, codecs=%s, unit=%u, hunk=%u, hunks=%u, "
            "data_off=%u, cache=%u hunks / %.1f MB, readahead=%.1f MB)",
            label ? label : "?", c->version, c->codecs,
            c->unit_bytes, c->hunk_bytes, c->total_hunks,
            c->sector_data_off, c->cache_slots,
            (double)((u64)c->cache_slots * c->hunk_bytes) / (1024.0 * 1024.0),
            (double)chd_get_cache_budget(c->chd) / (1024.0 * 1024.0));
    return c;
}

void ps2_chd_close(ps2_chd *c) {
    if (!c) return;
    if (c->chd) {
        chd_close(c->chd);
        c->chd = NULL;
    }
    free(c->cache_data);
    free(c->cache_meta);
    free(c);
}

int ps2_chd_read_at(ps2_chd *c, u64 logical_iso_off, u32 len, u8 *dst) {
    if (!c || !c->chd || !dst) return -1;
    if (!len) return 0;

    u32 pos = 0;
    int fast = (c->unit_bytes == CHD_ISO_SECTOR && c->sector_data_off == 0u);

    while (pos < len) {
        u64 cur = logical_iso_off + pos;
        u64 lsn = cur / CHD_ISO_SECTOR;
        u32 in_sec = (u32)(cur & (CHD_ISO_SECTOR - 1u));
        u64 hunk64 = lsn / c->units_per_hunk;
        if (hunk64 >= c->total_hunks) return -1;
        u32 hunk = (u32)hunk64;
        u32 unit_in_hunk = (u32)(lsn % c->units_per_hunk);

        const u8 *hbuf = chd_get_hunk(c, hunk);
        if (!hbuf) return -1;

        u32 take;
        if (fast) {
            u32 in_hunk = unit_in_hunk * CHD_ISO_SECTOR + in_sec;
            take = c->hunk_bytes - in_hunk;
            if (take > len - pos) take = len - pos;
            memcpy(dst + pos, hbuf + in_hunk, take);
        } else {
            take = CHD_ISO_SECTOR - in_sec;
            if (take > len - pos) take = len - pos;
            memcpy(dst + pos,
                   hbuf + (size_t)unit_in_hunk * c->unit_bytes
                        + c->sector_data_off + in_sec,
                   take);
        }
        pos += take;
    }
    return 0;
}

void ps2_chd_report(const ps2_chd *c) {
    if (!c) return;
    u64 total = c->cache_hits + c->cache_misses;
    double hit_pct = total ? (100.0 * (double)c->cache_hits / (double)total) : 0.0;
    uint64_t ra_hits = 0, ra_misses = 0;
    chd_get_cache_stats(c->chd, &ra_hits, &ra_misses);
    ps2_log("   chd: codecs=%s unit=%u hunk=%u data_off=%u | "
            "hunk cache %llu hits / %llu misses (%.1f%% hit), %.1f MB decompressed | "
            "readahead %llu hits / %llu misses",
            c->codecs, c->unit_bytes, c->hunk_bytes, c->sector_data_off,
            (unsigned long long)c->cache_hits,
            (unsigned long long)c->cache_misses,
            hit_pct,
            (double)c->bytes_decompressed / (1024.0 * 1024.0),
            (unsigned long long)ra_hits,
            (unsigned long long)ra_misses);
}
