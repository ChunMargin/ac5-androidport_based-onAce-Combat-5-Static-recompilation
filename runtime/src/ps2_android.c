/*
 * Copyright (c) 2026 Noe Marley Ginting
 * SPDX-License-Identifier: Apache-2.0
 */

#include "ps2_android.h"
#include "ps2_runtime.h"
#include "ps2_capture.h"
#include "ps2_mc_import.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdatomic.h>

#ifdef __ANDROID__
#include <SDL3/SDL.h>
#include <SDL3/SDL_system.h>
#include <jni.h>
#include <dirent.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

static char g_internal_dir[1024];
static char g_cache_dir[1024];
static char g_external_dir[1024];
static pthread_mutex_t g_setup_lock = PTHREAD_MUTEX_INITIALIZER;
static int  g_waiting_for_disc;
static ps2_setup_phase g_setup_phase = PS2_SETUP_READY;
static float g_setup_progress = 0.0f;
static char g_setup_msg[512];
static char g_setup_detail[512];
static int  g_picked_iso_fd = -1;
static char g_picked_iso_name[256];
static atomic_int g_rescan_req;
static atomic_int g_safe_insets[4];
static atomic_int g_display_rotation;
static pthread_mutex_t g_update_lock = PTHREAD_MUTEX_INITIALIZER;
static ps2_update_info g_update_info;

#ifdef __ANDROID__
static int path_exists(const char *p) {
    struct stat st;
    return p && *p && stat(p, &st) == 0;
}

static int file_exists(const char *p) {
    struct stat st;
    return p && *p && stat(p, &st) == 0 && S_ISREG(st.st_mode);
}

static int dir_exists(const char *p) {
    struct stat st;
    return p && *p && stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}

static int ends_with_ci(const char *s, const char *suf) {
    size_t ls = strlen(s), lf = strlen(suf);
    if (ls < lf) return 0;
    return strcasecmp(s + ls - lf, suf) == 0;
}

static void trim_trailing_slash(char *p) {
    size_t n = strlen(p);
    while (n > 1 && p[n - 1] == '/') p[--n] = 0;
}
static void migrate_legacy_cache_file(const char *old_dir, const char *new_dir, const char *name) {
    char src[1200], dst[1200];
    snprintf(src, sizeof src, "%s/%s", old_dir, name);
    if (!file_exists(src)) return;
    snprintf(dst, sizeof dst, "%s/%s", new_dir, name);
    if (file_exists(dst)) {
        unlink(src);
        return;
    }
    if (rename(src, dst) == 0) {
        ps2_log("android: migrated cache file %s -> %s", src, dst);
    }
}
#endif

void ps2_android_init_paths(void) {
#ifdef __ANDROID__
    const char *intp = SDL_GetAndroidInternalStoragePath();
    const char *cachep = SDL_GetAndroidCachePath();
    const char *extp = SDL_GetAndroidExternalStoragePath();
    char buf[1200];

    if (intp && *intp) {
        snprintf(g_internal_dir, sizeof g_internal_dir, "%s", intp);
        trim_trailing_slash(g_internal_dir);
    } else {
        snprintf(g_internal_dir, sizeof g_internal_dir, ".");
    }

    if (cachep && *cachep) {
        snprintf(g_cache_dir, sizeof g_cache_dir, "%s", cachep);
        trim_trailing_slash(g_cache_dir);
    } else {
        snprintf(g_cache_dir, sizeof g_cache_dir, "%s", g_internal_dir);
    }

    if (extp && *extp) {
        snprintf(g_external_dir, sizeof g_external_dir, "%s", extp);
        trim_trailing_slash(g_external_dir);
    } else {
        snprintf(g_external_dir, sizeof g_external_dir, "%s", g_internal_dir);
    }

    ps2_mkdir_p(g_internal_dir);
    ps2_mkdir_p(g_cache_dir);
    ps2_mkdir_p(g_external_dir);

    if (strcmp(g_cache_dir, g_internal_dir) != 0) {
        static const char *const k_legacy_cache[] = {
            "ps2_image.bin",
            "ps2_image.meta",
            "ac5_arm64_cache.bin",
            "ac5_pipelines.cache",
        };
        for (size_t i = 0; i < sizeof(k_legacy_cache) / sizeof(k_legacy_cache[0]); i++) {
            migrate_legacy_cache_file(g_internal_dir, g_cache_dir, k_legacy_cache[i]);
        }
    }

    snprintf(buf, sizeof buf, "%s/saves", g_external_dir);
    ps2_mkdir_p(buf);
    setenv("PS2_SAVE_DIR", buf, 0);

    snprintf(buf, sizeof buf, "%s/mods", g_external_dir);
    ps2_mkdir_p(buf);
    setenv("PS2_MOD_DIR", buf, 0);

    snprintf(buf, sizeof buf, "%s/ac5_settings.ini", g_internal_dir);
    setenv("PS2_SETTINGS_FILE", buf, 0);

    snprintf(buf, sizeof buf, "%s/ac5_pipelines", g_cache_dir);
    setenv("PS2_PIPELINE_CACHE", buf, 0);

    ps2_log("android: internal dir = %s", g_internal_dir);
    ps2_log("android: cache dir = %s", g_cache_dir);
    ps2_log("android: external dir = %s", g_external_dir);
#else
    snprintf(g_internal_dir, sizeof g_internal_dir, ".");
    snprintf(g_cache_dir, sizeof g_cache_dir, ".");
    snprintf(g_external_dir, sizeof g_external_dir, ".");
#endif
}

const char *ps2_android_internal_dir(void) {
    return g_internal_dir[0] ? g_internal_dir : ".";
}

const char *ps2_android_cache_dir(void) {
    return g_cache_dir[0] ? g_cache_dir : ps2_android_internal_dir();
}

const char *ps2_android_external_dir(void) {
    return g_external_dir[0] ? g_external_dir : ".";
}

int ps2_android_find_disc(char *out, size_t cap) {
#ifdef __ANDROID__
    char cand[1200];
    FILE *f;
    DIR *d;
    struct dirent *e;

    if (!out || cap == 0) return 0;
    out[0] = 0;

    /* 1. Saved path in <internal>/disc_path.txt */
    snprintf(cand, sizeof cand, "%s/disc_path.txt", ps2_android_internal_dir());
    f = fopen(cand, "r");
    if (f) {
        char saved[1024] = "";
        if (fgets(saved, sizeof saved, f)) {
            size_t len = strlen(saved);
            while (len > 0 && (saved[len - 1] == '\n' || saved[len - 1] == '\r' ||
                               saved[len - 1] == ' '  || saved[len - 1] == '\t'))
                saved[--len] = 0;
            if (path_exists(saved)) {
                snprintf(out, cap, "%s", saved);
                fclose(f);
                return 1;
            }
        }
        fclose(f);
    }

    /* 2. <external>/ac5.iso, AC5.iso, ac5.chd, or AC5.chd */
    snprintf(cand, sizeof cand, "%s/ac5.iso", ps2_android_external_dir());
    if (file_exists(cand)) { snprintf(out, cap, "%s", cand); return 1; }
    snprintf(cand, sizeof cand, "%s/AC5.iso", ps2_android_external_dir());
    if (file_exists(cand)) { snprintf(out, cap, "%s", cand); return 1; }
    snprintf(cand, sizeof cand, "%s/ac5.chd", ps2_android_external_dir());
    if (file_exists(cand)) { snprintf(out, cap, "%s", cand); return 1; }
    snprintf(cand, sizeof cand, "%s/AC5.chd", ps2_android_external_dir());
    if (file_exists(cand)) { snprintf(out, cap, "%s", cand); return 1; }

    /* 3. First *.iso / *.ISO / *.chd / *.CHD in <external> */
    d = opendir(ps2_android_external_dir());
    if (d) {
        while ((e = readdir(d)) != NULL) {
            if (e->d_name[0] == '.') continue;
            if (!ends_with_ci(e->d_name, ".iso") && !ends_with_ci(e->d_name, ".chd")) continue;
            snprintf(cand, sizeof cand, "%s/%s", ps2_android_external_dir(), e->d_name);
            if (file_exists(cand)) {
                snprintf(out, cap, "%s", cand);
                closedir(d);
                return 1;
            }
        }
        closedir(d);
    }

    /* 4. <external>/disc directory with SYSTEM.CNF */
    snprintf(cand, sizeof cand, "%s/disc", ps2_android_external_dir());
    if (dir_exists(cand)) {
        char cnf1[1280], cnf2[1280];
        snprintf(cnf1, sizeof cnf1, "%s/SYSTEM.CNF", cand);
        snprintf(cnf2, sizeof cnf2, "%s/system.cnf", cand);
        if (file_exists(cnf1) || file_exists(cnf2)) {
            snprintf(out, cap, "%s", cand);
            return 1;
        }
    }
    return 0;
#else
    (void)out; (void)cap;
    return 0;
#endif
}

void ps2_android_save_disc_path(const char *path) {
#ifdef __ANDROID__
    char file[1200];
    FILE *f;
    if (!path || !*path) return;
    snprintf(file, sizeof file, "%s/disc_path.txt", ps2_android_internal_dir());
    f = fopen(file, "w");
    if (!f) return;
    fprintf(f, "%s\n", path);
    fclose(f);
#else
    (void)path;
#endif
}

int ps2_android_pthread_create(pthread_t *th, void *(*fn)(void *), void *arg) {
#ifdef __ANDROID__
    pthread_attr_t attr;
    int rc;
    if (pthread_attr_init(&attr) != 0)
        return pthread_create(th, NULL, fn, arg);
    pthread_attr_setstacksize(&attr, 8u * 1024u * 1024u);
    rc = pthread_create(th, &attr, fn, arg);
    pthread_attr_destroy(&attr);
    return rc;
#else
    return pthread_create(th, NULL, fn, arg);
#endif
}

void ps2_android_set_setup_phase(ps2_setup_phase phase, float progress,
                                 const char *msg, const char *detail) {
    pthread_mutex_lock(&g_setup_lock);
    g_setup_phase = phase;
    if (progress < 0.0f) progress = 0.0f;
    if (progress > 1.0f) progress = 1.0f;
    g_setup_progress = progress;
    if (msg) snprintf(g_setup_msg, sizeof g_setup_msg, "%s", msg);
    else g_setup_msg[0] = 0;
    if (detail) snprintf(g_setup_detail, sizeof g_setup_detail, "%s", detail);
    else g_setup_detail[0] = 0;
    __atomic_store_n(&g_waiting_for_disc,
                     phase != PS2_SETUP_READY ? 1 : 0, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_setup_lock);
}

void ps2_android_set_setup_state(int waiting_for_disc, const char *msg) {
    ps2_android_set_setup_phase(
        waiting_for_disc ? PS2_SETUP_IDLE : PS2_SETUP_READY,
        waiting_for_disc ? 0.0f : 1.0f,
        msg, NULL);
}

ps2_setup_phase ps2_android_setup_phase(void) {
    pthread_mutex_lock(&g_setup_lock);
    ps2_setup_phase p = g_setup_phase;
    pthread_mutex_unlock(&g_setup_lock);
    return p;
}

float ps2_android_setup_progress(void) {
    pthread_mutex_lock(&g_setup_lock);
    float p = g_setup_progress;
    pthread_mutex_unlock(&g_setup_lock);
    return p;
}

int ps2_android_waiting_for_disc(void) {
    return __atomic_load_n(&g_waiting_for_disc, __ATOMIC_ACQUIRE);
}

const char *ps2_android_setup_msg(void) {
    static __thread char tls_msg[512];
    pthread_mutex_lock(&g_setup_lock);
    snprintf(tls_msg, sizeof tls_msg, "%s", g_setup_msg);
    pthread_mutex_unlock(&g_setup_lock);
    return tls_msg;
}

const char *ps2_android_setup_detail(void) {
    static __thread char tls_detail[512];
    pthread_mutex_lock(&g_setup_lock);
    snprintf(tls_detail, sizeof tls_detail, "%s", g_setup_detail);
    pthread_mutex_unlock(&g_setup_lock);
    return tls_detail;
}

#ifdef __ANDROID__
JNIEXPORT void JNICALL
Java_com_aeroee_android_AeroActivity_nativeOnIsoPicked(
    JNIEnv *env, jclass cls, jint fd, jstring jname) {
    const char *utf = NULL;
    (void)cls;
    pthread_mutex_lock(&g_setup_lock);
    if (g_picked_iso_fd >= 0 && g_picked_iso_fd != (int)fd) {
        close(g_picked_iso_fd);
    }
    g_picked_iso_fd = (int)fd;
    if (jname) {
        utf = (*env)->GetStringUTFChars(env, jname, NULL);
    }
    snprintf(g_picked_iso_name, sizeof g_picked_iso_name, "%s",
             (utf && *utf) ? utf : "ac5.iso");
    if (utf) {
        (*env)->ReleaseStringUTFChars(env, jname, utf);
    }
    pthread_mutex_unlock(&g_setup_lock);
}

static jclass get_activity_class(JNIEnv **out_env, jobject *out_act) {
    JNIEnv *env = (JNIEnv *)SDL_GetAndroidJNIEnv();
    jobject act = (jobject)SDL_GetAndroidActivity();
    if (!env || !act) return NULL;
    jclass cls = (*env)->GetObjectClass(env, act);
    if ((*env)->ExceptionCheck(env) || !cls) {
        (*env)->ExceptionClear(env);
        (*env)->DeleteLocalRef(env, act);
        return NULL;
    }
    *out_env = env;
    *out_act = act;
    return cls;
}

void ps2_android_open_iso_picker(void) {
    JNIEnv *env = NULL;
    jobject act = NULL;
    jclass cls = get_activity_class(&env, &act);
    if (!cls) return;
    jmethodID mid = (*env)->GetStaticMethodID(env, cls, "openIsoPicker", "()V");
    if ((*env)->ExceptionCheck(env) || !mid) {
        (*env)->ExceptionClear(env);
    } else {
        (*env)->CallStaticVoidMethod(env, cls, mid);
        if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    }
    (*env)->DeleteLocalRef(env, cls);
    (*env)->DeleteLocalRef(env, act);
}

JNIEXPORT void JNICALL
Java_com_aeroee_android_AeroActivity_nativeOnSavePicked(
    JNIEnv *env, jclass cls, jint fd, jstring jname) {
    const char *utf = NULL;
    char name[256];
    (void)cls;
    if (jname) {
        utf = (*env)->GetStringUTFChars(env, jname, NULL);
    }
    snprintf(name, sizeof name, "%s", (utf && *utf) ? utf : "save.ps2");
    if (utf) {
        (*env)->ReleaseStringUTFChars(env, jname, utf);
    }
    ps2_mc_import_inspect_fd((int)fd, name);
}

JNIEXPORT void JNICALL
Java_com_aeroee_android_AeroActivity_nativeOnSaveExportPicked(
    JNIEnv *env, jclass cls, jint fd, jstring jname) {
    const char *utf = NULL;
    char name[256];
    (void)cls;
    if (jname) {
        utf = (*env)->GetStringUTFChars(env, jname, NULL);
    }
    snprintf(name, sizeof name, "%s", (utf && *utf) ? utf : "save.psu");
    if (utf) {
        (*env)->ReleaseStringUTFChars(env, jname, utf);
    }
    ps2_mc_export_to_fd((int)fd, name);
}

void ps2_android_open_save_picker(void) {
    JNIEnv *env = NULL;
    jobject act = NULL;
    jclass cls = get_activity_class(&env, &act);
    if (!cls) return;
    jmethodID mid = (*env)->GetStaticMethodID(env, cls, "openSavePicker", "()V");
    if ((*env)->ExceptionCheck(env) || !mid) {
        (*env)->ExceptionClear(env);
    } else {
        (*env)->CallStaticVoidMethod(env, cls, mid);
        if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    }
    (*env)->DeleteLocalRef(env, cls);
    (*env)->DeleteLocalRef(env, act);
}

void ps2_android_open_save_exporter(const char *suggested_name) {
    JNIEnv *env = NULL;
    jobject act = NULL;
    jclass cls = get_activity_class(&env, &act);
    if (!cls) return;
    jmethodID mid = (*env)->GetStaticMethodID(
        env, cls, "openSaveExporter", "(Ljava/lang/String;)V");
    if ((*env)->ExceptionCheck(env) || !mid) {
        (*env)->ExceptionClear(env);
    } else {
        jstring jnm = (*env)->NewStringUTF(
            env, (suggested_name && *suggested_name) ? suggested_name : "BASLUS-20851.psu");
        if (jnm) {
            (*env)->CallStaticVoidMethod(env, cls, mid, jnm);
            if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
            (*env)->DeleteLocalRef(env, jnm);
        }
    }
    (*env)->DeleteLocalRef(env, cls);
    (*env)->DeleteLocalRef(env, act);
}

int ps2_android_open_saved_iso_fd(char *name_out, size_t cap) {
    JNIEnv *env = NULL;
    jobject act = NULL;
    jclass cls = get_activity_class(&env, &act);
    int fd = -1;
    if (!cls) return -1;
    jmethodID mid_fd = (*env)->GetStaticMethodID(env, cls, "openSavedIsoFd", "()I");
    if ((*env)->ExceptionCheck(env) || !mid_fd) {
        (*env)->ExceptionClear(env);
    } else {
        fd = (int)(*env)->CallStaticIntMethod(env, cls, mid_fd);
        if ((*env)->ExceptionCheck(env)) {
            (*env)->ExceptionClear(env);
            fd = -1;
        }
    }
    if (fd >= 0 && name_out && cap > 0) {
        snprintf(name_out, cap, "ac5.iso");
        jmethodID mid_nm = (*env)->GetStaticMethodID(
            env, cls, "getSavedIsoName", "()Ljava/lang/String;");
        if (!(*env)->ExceptionCheck(env) && mid_nm) {
            jstring jnm = (jstring)(*env)->CallStaticObjectMethod(env, cls, mid_nm);
            if (!(*env)->ExceptionCheck(env) && jnm) {
                const char *utf = (*env)->GetStringUTFChars(env, jnm, NULL);
                if (utf && *utf) snprintf(name_out, cap, "%s", utf);
                if (utf) (*env)->ReleaseStringUTFChars(env, jnm, utf);
                (*env)->DeleteLocalRef(env, jnm);
            } else {
                (*env)->ExceptionClear(env);
            }
        } else {
            (*env)->ExceptionClear(env);
        }
    }
    (*env)->DeleteLocalRef(env, cls);
    (*env)->DeleteLocalRef(env, act);
    return fd;
}

void ps2_android_clear_saved_iso(void) {
    JNIEnv *env = NULL;
    jobject act = NULL;
    jclass cls = get_activity_class(&env, &act);
    if (!cls) return;
    jmethodID mid = (*env)->GetStaticMethodID(env, cls, "clearSavedIso", "()V");
    if ((*env)->ExceptionCheck(env) || !mid) {
        (*env)->ExceptionClear(env);
    } else {
        (*env)->CallStaticVoidMethod(env, cls, mid);
        if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    }
    (*env)->DeleteLocalRef(env, cls);
    (*env)->DeleteLocalRef(env, act);
}

int ps2_android_take_picked_iso_fd(char *name_out, size_t cap) {
    pthread_mutex_lock(&g_setup_lock);
    int fd = g_picked_iso_fd;
    g_picked_iso_fd = -1;
    if (fd >= 0 && name_out && cap > 0) {
        snprintf(name_out, cap, "%s", g_picked_iso_name);
    }
    pthread_mutex_unlock(&g_setup_lock);
    return fd;
}
#else
void ps2_android_open_iso_picker(void) {}
void ps2_android_open_save_picker(void) {}
void ps2_android_open_save_exporter(const char *suggested_name) { (void)suggested_name; }
int ps2_android_open_saved_iso_fd(char *name_out, size_t cap) {
    if (name_out && cap > 0) name_out[0] = 0;
    return -1;
}
void ps2_android_clear_saved_iso(void) {}
int ps2_android_take_picked_iso_fd(char *name_out, size_t cap) {
    if (name_out && cap > 0) name_out[0] = 0;
    return -1;
}
#endif

void ps2_android_request_rescan(void) {
    atomic_store(&g_rescan_req, 1);
}

int ps2_android_take_rescan(void) {
    return atomic_exchange(&g_rescan_req, 0);
}

void ps2_android_set_safe_insets(int left, int top, int right, int bottom) {
    atomic_store(&g_safe_insets[0], left > 0 ? left : 0);
    atomic_store(&g_safe_insets[1], top > 0 ? top : 0);
    atomic_store(&g_safe_insets[2], right > 0 ? right : 0);
    atomic_store(&g_safe_insets[3], bottom > 0 ? bottom : 0);
}

void ps2_android_get_safe_insets(int *left, int *top, int *right, int *bottom) {
    if (left)   *left   = atomic_load(&g_safe_insets[0]);
    if (top)    *top    = atomic_load(&g_safe_insets[1]);
    if (right)  *right  = atomic_load(&g_safe_insets[2]);
    if (bottom) *bottom = atomic_load(&g_safe_insets[3]);
}

void ps2_android_set_display_rotation(int rotation) {
    atomic_store_explicit(&g_display_rotation, rotation & 3, memory_order_relaxed);
}

int ps2_android_get_display_rotation(void) {
    return atomic_load_explicit(&g_display_rotation, memory_order_relaxed);
}

#ifdef __ANDROID__
JNIEXPORT void JNICALL
Java_com_aeroee_android_AeroActivity_nativeSetDisplayRotation(
    JNIEnv *env, jclass cls, jint rotation) {
    (void)env;
    (void)cls;
    ps2_android_set_display_rotation((int)rotation);
}
#endif

#ifdef __ANDROID__
static void copy_jstring(JNIEnv *env, jstring jstr, char *dst, size_t cap) {
    if (!dst || cap == 0) return;
    dst[0] = 0;
    if (!jstr) return;
    const char *utf = (*env)->GetStringUTFChars(env, jstr, NULL);
    if (utf) {
        snprintf(dst, cap, "%s", utf);
        (*env)->ReleaseStringUTFChars(env, jstr, utf);
    }
}

JNIEXPORT void JNICALL
Java_com_aeroee_android_AeroActivity_nativeSetUpdateInfo(
    JNIEnv *env, jclass cls, jint status, jstring jver, jstring jtag, jstring jurl) {
    char ver[64], tag[64], url[256];
    int st = (int)status;
    (void)cls;
    if (st < PS2_UPDATE_IDLE || st > PS2_UPDATE_ERROR)
        st = PS2_UPDATE_IDLE;
    copy_jstring(env, jver, ver, sizeof ver);
    copy_jstring(env, jtag, tag, sizeof tag);
    copy_jstring(env, jurl, url, sizeof url);

    pthread_mutex_lock(&g_update_lock);
    if (ver[0])
        snprintf(g_update_info.current_version, sizeof g_update_info.current_version, "%s", ver);
    if (st == PS2_UPDATE_AVAILABLE && strcmp(g_update_info.latest_tag, tag) != 0)
        g_update_info.dismissed = 0;
    g_update_info.status = (ps2_update_status)st;
    snprintf(g_update_info.latest_tag, sizeof g_update_info.latest_tag, "%s", tag);
    snprintf(g_update_info.release_url, sizeof g_update_info.release_url, "%s", url);
    pthread_mutex_unlock(&g_update_lock);

    ps2_log("update: status=%d current=%s latest=%s", st,
            ver[0] ? ver : "-", tag[0] ? tag : "-");
}

void ps2_android_init_update_version(void) {
    JNIEnv *env = NULL;
    jobject act = NULL;
    jclass cls = get_activity_class(&env, &act);
    if (!cls) return;
    jmethodID mid = (*env)->GetStaticMethodID(
        env, cls, "getAppVersionName", "()Ljava/lang/String;");
    if ((*env)->ExceptionCheck(env) || !mid) {
        (*env)->ExceptionClear(env);
    } else {
        jstring jver = (jstring)(*env)->CallStaticObjectMethod(env, cls, mid);
        if (!(*env)->ExceptionCheck(env) && jver) {
            char ver[64];
            copy_jstring(env, jver, ver, sizeof ver);
            (*env)->DeleteLocalRef(env, jver);
            if (ver[0]) {
                pthread_mutex_lock(&g_update_lock);
                snprintf(g_update_info.current_version,
                         sizeof g_update_info.current_version, "%s", ver);
                pthread_mutex_unlock(&g_update_lock);
            }
        } else {
            (*env)->ExceptionClear(env);
        }
    }
    (*env)->DeleteLocalRef(env, cls);
    (*env)->DeleteLocalRef(env, act);
}

int ps2_android_is_recomp_launcher(void) {
    const char *v = getenv("RECOMPLAUNCHER");
    return (v && strcmp(v, "1") == 0) ? 1 : 0;
}

void ps2_android_check_updates(int force) {
    if (ps2_android_is_recomp_launcher()) return;
    JNIEnv *env = NULL;
    jobject act = NULL;
    jclass cls = get_activity_class(&env, &act);
    if (!cls) return;
    jmethodID mid = (*env)->GetStaticMethodID(env, cls, "checkForUpdates", "(Z)V");
    if ((*env)->ExceptionCheck(env) || !mid) {
        (*env)->ExceptionClear(env);
    } else {
        (*env)->CallStaticVoidMethod(env, cls, mid, force ? JNI_TRUE : JNI_FALSE);
        if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    }
    (*env)->DeleteLocalRef(env, cls);
    (*env)->DeleteLocalRef(env, act);
}

void ps2_android_open_update_url(void) {
    if (ps2_android_is_recomp_launcher()) return;
    char url[256];
    pthread_mutex_lock(&g_update_lock);
    snprintf(url, sizeof url, "%s", g_update_info.release_url);
    pthread_mutex_unlock(&g_update_lock);

    JNIEnv *env = NULL;
    jobject act = NULL;
    jclass cls = get_activity_class(&env, &act);
    if (!cls) return;
    jmethodID mid = (*env)->GetStaticMethodID(
        env, cls, "openUpdateUrl", "(Ljava/lang/String;)V");
    if ((*env)->ExceptionCheck(env) || !mid) {
        (*env)->ExceptionClear(env);
    } else {
        jstring jurl = (*env)->NewStringUTF(env, url);
        if (jurl) {
            (*env)->CallStaticVoidMethod(env, cls, mid, jurl);
            if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
            (*env)->DeleteLocalRef(env, jurl);
        }
    }
    (*env)->DeleteLocalRef(env, cls);
    (*env)->DeleteLocalRef(env, act);
}
#else
int ps2_android_is_recomp_launcher(void) {
    const char *v = getenv("RECOMPLAUNCHER");
    return (v && strcmp(v, "1") == 0) ? 1 : 0;
}
void ps2_android_init_update_version(void) {}
void ps2_android_check_updates(int force) { (void)force; }
void ps2_android_open_update_url(void) {}
#endif

void ps2_android_dismiss_update_banner(void) {
    pthread_mutex_lock(&g_update_lock);
    g_update_info.dismissed = 1;
    pthread_mutex_unlock(&g_update_lock);
}

void ps2_android_get_update_info(ps2_update_info *out) {
    if (!out) return;
    pthread_mutex_lock(&g_update_lock);
    *out = g_update_info;
    pthread_mutex_unlock(&g_update_lock);
}

int ps2_android_update_available(void) {
    if (ps2_android_is_recomp_launcher()) return 0;
    pthread_mutex_lock(&g_update_lock);
    int avail = (g_update_info.status == PS2_UPDATE_AVAILABLE && !g_update_info.dismissed) ? 1 : 0;
    pthread_mutex_unlock(&g_update_lock);
    return avail;
}
