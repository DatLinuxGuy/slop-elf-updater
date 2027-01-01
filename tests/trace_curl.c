#define _GNU_SOURCE
#define CURL_DISABLE_TYPECHECK
#include <curl/curl.h>
#include <dlfcn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <pthread.h>

/* Records selected libcurl settings so tests can verify every handle. */
CURLcode curl_easy_setopt(CURL *curl, CURLoption option, ...) {
    static CURLcode (*real_setopt)(CURL *, CURLoption, ...);
    if (!real_setopt) *(void **)(&real_setopt) = dlsym(RTLD_NEXT, "curl_easy_setopt");
    va_list ap;
    va_start(ap, option);
    void *value = va_arg(ap, void *);
    va_end(ap);
    long number = (long)value;
    const char *path = getenv("UPDATER_CURL_TRACE");
    const char *name = NULL;
    long recorded = number;
    switch ((int)option) {
        case CURLOPT_NOSIGNAL: name = "NOSIGNAL"; break;
        case CURLOPT_IPRESOLVE: name = "IPRESOLVE"; break;
        case CURLOPT_CAINFO_BLOB:
            name = "CAINFO_BLOB";
            recorded = value ? (long)((struct curl_blob *)value)->len : 0;
            break;
        case CURLOPT_SSL_VERIFYPEER: name = "VERIFYPEER"; break;
        default: break;
    }
    CURLcode rc = real_setopt(curl, option, value);
    if (path && name) {
        FILE *f = fopen(path, "a");
        if (f) {
            pthread_attr_t attr;
            size_t stack = 0;
            if (pthread_getattr_np(pthread_self(), &attr) == 0) {
                pthread_attr_getstacksize(&attr, &stack);
                pthread_attr_destroy(&attr);
            }
            fprintf(f, "%p %s %ld %d %zu\n", (void *)curl, name, recorded, (int)rc, stack);
            fclose(f);
        }
    }
    return rc;
}
