#include "app.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef __PROSPERO__
typedef struct notify_request {
    char useless1[45];
    char message[3075];
} notify_request_t;

int sceKernelSendNotificationRequest(int device, notify_request_t *req, size_t size, int blocking);
#endif

static pthread_mutex_t g_log_mu = PTHREAD_MUTEX_INITIALIZER;
static FILE *g_log_fp = NULL;

void sb_init(strbuf_t *sb) {
    sb->data = NULL;
    sb->len = 0;
    sb->cap = 0;
}

void sb_free(strbuf_t *sb) {
    free(sb->data);
    sb->data = NULL;
    sb->len = 0;
    sb->cap = 0;
}

static bool sb_reserve(strbuf_t *sb, size_t extra) {
    if (sb->len + extra + 1 <= sb->cap) return true;
    size_t ncap = sb->cap ? sb->cap : 256;
    while (ncap < sb->len + extra + 1) ncap *= 2;
    char *nd = (char *)realloc(sb->data, ncap);
    if (!nd) return false;
    sb->data = nd;
    sb->cap = ncap;
    return true;
}

bool sb_append(strbuf_t *sb, const char *s, size_t n) {
    if (!s || n == 0) {
        if (!sb->data) {
            if (!sb_reserve(sb, 1)) return false;
            sb->data[0] = '\0';
        }
        return true;
    }
    if (!sb_reserve(sb, n)) return false;
    memcpy(sb->data + sb->len, s, n);
    sb->len += n;
    sb->data[sb->len] = '\0';
    return true;
}

bool sb_puts(strbuf_t *sb, const char *s) {
    return s ? sb_append(sb, s, strlen(s)) : true;
}

bool sb_printf(strbuf_t *sb, const char *fmt, ...) {
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int need = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (need < 0) { va_end(ap2); return false; }
    if (!sb_reserve(sb, (size_t)need)) { va_end(ap2); return false; }
    vsnprintf(sb->data + sb->len, (size_t)need + 1, fmt, ap2);
    va_end(ap2);
    sb->len += (size_t)need;
    return true;
}

bool sb_append_json_str(strbuf_t *sb, const char *s) {
    if (!sb_puts(sb, "\"")) return false;
    if (s) {
        for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
            switch (*p) {
                case '"':  if (!sb_puts(sb, "\\\"")) return false; break;
                case '\\': if (!sb_puts(sb, "\\\\")) return false; break;
                case '\b': if (!sb_puts(sb, "\\b")) return false; break;
                case '\f': if (!sb_puts(sb, "\\f")) return false; break;
                case '\n': if (!sb_puts(sb, "\\n")) return false; break;
                case '\r': if (!sb_puts(sb, "\\r")) return false; break;
                case '\t': if (!sb_puts(sb, "\\t")) return false; break;
                default:
                    if (*p < 0x20) {
                        if (!sb_printf(sb, "\\u%04x", (unsigned)*p)) return false;
                    } else {
                        char c = (char)*p;
                        if (!sb_append(sb, &c, 1)) return false;
                    }
                    break;
            }
        }
    }
    return sb_puts(sb, "\"");
}

int mkdir_p(const char *path) {
    if (!path || !*path) return -1;
    char tmp[600];
    size_t len = strlen(path);
    if (len >= sizeof(tmp)) return -1;
    memcpy(tmp, path, len + 1);
    if (len > 1 && tmp[len - 1] == '/') tmp[len - 1] = '\0';

    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, 0777) != 0 && errno != EEXIST) return -1;
            *p = '/';
        }
    }
    if (mkdir(tmp, 0777) != 0 && errno != EEXIST) return -1;
    return 0;
}

void iso_now(char *out, size_t out_sz) {
    time_t t = time(NULL);
    struct tm tmv;
    gmtime_r(&t, &tmv);
    strftime(out, out_sz, "%Y-%m-%dT%H:%M:%SZ", &tmv);
}

void log_init(const char *data_dir, char *out_log_path, size_t out_sz) {
    pthread_mutex_lock(&g_log_mu);
    mkdir_p(data_dir);
    char cur[600], prev[600];
    snprintf(cur, sizeof(cur), "%s/log.txt", data_dir);
    snprintf(prev, sizeof(prev), "%s/log.prev.txt", data_dir);
    struct stat st;
    if (stat(cur, &st) == 0) {
        rename(cur, prev);
    }
    g_log_fp = fopen(cur, "a");
    if (g_log_fp) setvbuf(g_log_fp, NULL, _IONBF, 0);
    if (out_log_path && out_sz > 0) {
        snprintf(out_log_path, out_sz, "%s", cur);
    }
    pthread_mutex_unlock(&g_log_mu);
}

void log_msg(const char *level, const char *fmt, ...) {
    char ts[32];
    iso_now(ts, sizeof(ts));
    char msg[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    pthread_mutex_lock(&g_log_mu);
#ifndef __PROSPERO__
    fprintf(stderr, "[%s] [%s] %s\n", ts, level, msg);
#endif
    if (g_log_fp) {
        fprintf(g_log_fp, "[%s] [%s] %s\n", ts, level, msg);
        fflush(g_log_fp);
    }
    pthread_mutex_unlock(&g_log_mu);
}

void log_close(void) {
    pthread_mutex_lock(&g_log_mu);
    if (g_log_fp) {
        fclose(g_log_fp);
        g_log_fp = NULL;
    }
    pthread_mutex_unlock(&g_log_mu);
}

void ps5_notify(const app_ctx_t *ctx, const char *fmt, ...) {
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    log_msg("NOTIFY", "%s", msg);
    if (ctx && !ctx->settings.notifications) return;

#ifdef __PROSPERO__
    notify_request_t *req = (notify_request_t *)calloc(1, sizeof(*req));
    if (!req) return;
    snprintf(req->message, sizeof(req->message), "%s", msg);
    int rc = sceKernelSendNotificationRequest(0, req, sizeof(*req), 0);
    free(req);
    if (rc != 0) log_msg("WARN", "PS5 notification failed: %d", rc);
#endif
}

void detect_lan_ip(char *out, size_t out_sz) {
    snprintf(out, out_sz, "PS5-IP");

    struct ifaddrs *ifaddr = NULL;
    if (getifaddrs(&ifaddr) == 0) {
        char fallback[64] = {0};
        for (struct ifaddrs *ifa = ifaddr; ifa != NULL; ifa = ifa->ifa_next) {
            if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET) continue;
            if (!(ifa->ifa_flags & IFF_UP)) continue;
            if (ifa->ifa_flags & IFF_LOOPBACK) continue;
            struct sockaddr_in *sin = (struct sockaddr_in *)ifa->ifa_addr;
            char ip[64];
            if (!inet_ntop(AF_INET, &sin->sin_addr, ip, sizeof(ip))) continue;
            if (strncmp(ip, "127.", 4) == 0) continue;
            if (strncmp(ip, "169.254.", 8) == 0) {
                if (!fallback[0]) snprintf(fallback, sizeof(fallback), "%s", ip);
                continue;
            }
            snprintf(out, out_sz, "%s", ip);
            freeifaddrs(ifaddr);
            return;
        }
        freeifaddrs(ifaddr);
        if (fallback[0]) {
            snprintf(out, out_sz, "%s", fallback);
            return;
        }
    }

    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd >= 0) {
        struct sockaddr_in dst;
        memset(&dst, 0, sizeof(dst));
        dst.sin_family = AF_INET;
        dst.sin_port = htons(53);
        inet_pton(AF_INET, "1.1.1.1", &dst.sin_addr);
        if (connect(fd, (struct sockaddr *)&dst, sizeof(dst)) == 0) {
            struct sockaddr_in local;
            socklen_t len = sizeof(local);
            if (getsockname(fd, (struct sockaddr *)&local, &len) == 0) {
                char ip[64];
                if (inet_ntop(AF_INET, &local.sin_addr, ip, sizeof(ip)) && strncmp(ip, "127.", 4) != 0) {
                    snprintf(out, out_sz, "%s", ip);
                }
            }
        }
        close(fd);
    }
}

bool str_ends_with_ci(const char *s, const char *suffix) {
    if (!s || !suffix) return false;
    size_t sl = strlen(s), sufl = strlen(suffix);
    if (sl < sufl) return false;
    const char *p = s + (sl - sufl);
    for (size_t i = 0; i < sufl; i++) {
        if (tolower((unsigned char)p[i]) != tolower((unsigned char)suffix[i])) return false;
    }
    return true;
}

bool sanitize_elf_filename(const char *in, char *out, size_t out_sz) {
    if (!in || !*in || out_sz < 6) return false;
    const char *base = strrchr(in, '/');
    const char *base2 = strrchr(in, '\\');
    if (base2 && (!base || base2 > base)) base = base2;
    const char *p = base ? base + 1 : in;
    while (*p == ' ' || *p == '.') p++;
    if (!*p) return false;

    size_t j = 0;
    for (; *p && j + 5 < out_sz; p++) {
        unsigned char c = (unsigned char)*p;
        if (isalnum(c) || c == '.' || c == '-' || c == '_') {
            out[j++] = (char)c;
        } else if (c == ' ') {
            out[j++] = '_';
        }
    }
    out[j] = '\0';
    if (j == 0) return false;
    if (strstr(out, "..") != NULL) return false;
    if (!str_ends_with_ci(out, ".elf")) {
        if (j + 4 >= out_sz) return false;
        memcpy(out + j, ".elf", 5);
    }
    return true;
}

static int hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

void url_decode(const char *src, char *dst, size_t dst_sz) {
    if (!src || !dst || dst_sz == 0) return;
    size_t j = 0;
    for (size_t i = 0; src[i] && j + 1 < dst_sz; i++) {
        if (src[i] == '%' && src[i + 1] && src[i + 2]) {
            int hi = hex_nibble(src[i + 1]);
            int lo = hex_nibble(src[i + 2]);
            if (hi >= 0 && lo >= 0) {
                dst[j++] = (char)((hi << 4) | lo);
                i += 2;
                continue;
            }
        } else if (src[i] == '+') {
            dst[j++] = ' ';
            continue;
        }
        dst[j++] = src[i];
    }
    dst[j] = '\0';
}
