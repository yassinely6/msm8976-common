#define _GNU_SOURCE
#define LOG_TAG "libshims_gnss"

#include <ctype.h>
#include <dlfcn.h>
#include <stdbool.h>
#include <stddef.h>
#include <android/log.h>

/*
 * From loc_target.h:
 *   GNSS_MSM = 1, NO_SSC = 0
 *   TARGET_MSM_NO_SSC = (GNSS_MSM << 1) | NO_SSC = 2
 */
#define TARGET_MSM_NO_SSC 2U

unsigned int loc_get_target(void) {
    return TARGET_MSM_NO_SSC;
}

static bool has_alnum(const char *s) {
    if (!s) {
        return false;
    }
    for (const unsigned char *p = (const unsigned char *)s; *p != '\0'; ++p) {
        if (isalnum(*p)) {
            return true;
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

int pm_client_register(pm_client_notifier_t cb,
                       void *client_data,
                       const char *dev_name,
                       const char *client_name,
                       int *state,
                       void **handle) {
    static pm_client_register_fn real_fn = NULL;

    if (!real_fn) {
        real_fn = (pm_client_register_fn)dlsym(RTLD_NEXT, "pm_client_register");
    }
    if (!real_fn) {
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
            real_fn = (pm_client_register_fn)dlsym(h, "pm_client_register");
        }
    }
    if (!real_fn) {
        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG,
                            "Failed to resolve real pm_client_register");
        return -1;
    }

    if (!has_alnum(dev_name)) {
        __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                            "Invalid dev_name for client '%s', substituting \"modem\"",
                            client_name ? client_name : "(null)");
        dev_name = "modem";
    }

    return real_fn(cb, client_data, dev_name, client_name, state, handle);
}
