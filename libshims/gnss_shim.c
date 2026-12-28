#define _GNU_SOURCE
#define LOG_TAG "libshims_gnss"

#include <ctype.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <android/log.h>

/*
 * From loc_target.h:
 *   GNSS_MSM = 1, NO_SSC = 0
 *   TARGET_MSM_NO_SSC = (GNSS_MSM << 1) | NO_SSC = 2
 */
#define TARGET_MSM_NO_SSC 2U
#define MAX_SUBSYS_NAME_LEN 32

unsigned int loc_get_target(void) {
    return TARGET_MSM_NO_SSC;
}

static bool is_valid_subsys_name(const char *s) {
    if (!s || s[0] == '\0') {
        return false;
    }
    for (size_t i = 0; i < MAX_SUBSYS_NAME_LEN; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (c == '\0') {
            return i > 0;
        }
        if (!isalnum(c) && c != '_' && c != '-') {
            return false;
        }
    }
    return false;
}

typedef void (*pm_client_notifier_t)(void *client_data, int event);
typedef int (*pm_client_register_fn)(pm_client_notifier_t cb,
                                     void *client_data,
                                     const char *dev_name,
                                     const char *client_name,
                                     int *state,
                                     void **handle);

static pthread_once_t g_resolve_once = PTHREAD_ONCE_INIT;
static pm_client_register_fn g_real_pm_client_register = NULL;

static void resolve_pm_client_register(void) {
#ifdef __LP64__
    void *h = dlopen("/system/vendor/lib64/libperipheral_client.so",
                     RTLD_LAZY | RTLD_NOLOAD);
#else
    void *h = dlopen("/system/vendor/lib/libperipheral_client.so",
                     RTLD_LAZY | RTLD_NOLOAD);
#endif
    if (!h) {
        h = dlopen("libperipheral_client.so", RTLD_LAZY | RTLD_NOLOAD);
    }
    if (h) {
        g_real_pm_client_register =
            (pm_client_register_fn)dlsym(h, "pm_client_register");
    }
    if (!g_real_pm_client_register) {
        g_real_pm_client_register =
            (pm_client_register_fn)dlsym(RTLD_NEXT, "pm_client_register");
    }
}

int pm_client_register(pm_client_notifier_t cb,
                       void *client_data,
                       const char *dev_name,
                       const char *client_name,
                       int *state,
                       void **handle) {
    pthread_once(&g_resolve_once, resolve_pm_client_register);
    if (!g_real_pm_client_register) {
        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG,
                            "Failed to resolve real pm_client_register");
        return -1;
    }

    if (!dev_name || dev_name == (const char *)client_data ||
        !is_valid_subsys_name(dev_name)) {
        __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                            "Invalid dev_name for client '%s', substituting \"modem\"",
                            client_name ? client_name : "(null)");
        dev_name = "modem";
    }

    return g_real_pm_client_register(cb, client_data, dev_name, client_name,
                                     state, handle);
}
