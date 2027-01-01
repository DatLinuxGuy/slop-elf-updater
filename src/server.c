#include "app.h"
#include "json.h"
#include "disk.h"
#include <strings.h>
#include "web_ui.h"
#include "community_json.h"

static bool kv(strbuf_t *sb, const char *key, const char *value);
static bool community_url_valid(const char *url);

#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#define MAX_REQ_SIZE (256 * 1024)
#define CLIENT_STACK_SIZE (2 * 1024 * 1024)
#define MAX_CLIENTS 16

typedef struct {
    int fd;
    app_ctx_t *ctx;
} conn_arg_t;

static pthread_mutex_t g_req_mu = PTHREAD_MUTEX_INITIALIZER;
static struct {
    bool used;
    int fd;
    char method[16];
    char path[512];
} g_requests[MAX_CLIENTS];
static int g_active_clients = 0;
static pthread_mutex_t g_files_mu = PTHREAD_MUTEX_INITIALIZER;

static bool send_all(int fd, const void *buf, size_t len);

static void clean_log_text(const char *in, char *out, size_t sz) {
    size_t i = 0;
    for (; in && in[i] && i + 1 < sz; i++) {
        unsigned char c = (unsigned char)in[i];
        out[i] = (c < 32 || c == 127) ? '?' : (char)c;
    }
    out[i] = '\0';
}

static void log_response(int fd, int status, bool ok) {
    char method[16] = "?", path[512] = "?";
    pthread_mutex_lock(&g_req_mu);
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (g_requests[i].used && g_requests[i].fd == fd) {
            memcpy(method, g_requests[i].method, sizeof(method));
            memcpy(path, g_requests[i].path, sizeof(path));
            break;
        }
    }
    pthread_mutex_unlock(&g_req_mu);
    log_msg(ok ? "INFO" : "WARN", "HTTP response: %s %s -> %d%s", method, path, status,
            ok ? "" : " (connection closed before response completed)");
}

static void protect_socket(int fd) {
#ifdef SO_NOSIGPIPE
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#else
    (void)fd;
#endif
}

#ifdef MSG_NOSIGNAL
#define SEND_FLAGS MSG_NOSIGNAL
#else
#define SEND_FLAGS 0
#endif

static bool send_all(int fd, const void *buf, size_t len) {
    const char *p = (const char *)buf;
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(fd, p + sent, len - sent, SEND_FLAGS);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            return false;
        }
        sent += (size_t)n;
    }
    return true;
}

static void send_response(int fd, int status, const char *status_text,
                          const char *content_type, const void *body, size_t body_len) {
    char hdr[512];
    int hlen = snprintf(
        hdr, sizeof(hdr),
        "HTTP/1.1 %d %s\r\n"
        "Content-Type: %s\r\n"
        "Content-Length: %zu\r\n"
        "Cache-Control: no-store\r\n"
        "X-Content-Type-Options: nosniff\r\n"
        "Connection: close\r\n"
        "\r\n",
        status, status_text, content_type, body_len);
    bool ok = hlen > 0 && (size_t)hlen < sizeof(hdr) && send_all(fd, hdr, (size_t)hlen);
    if (ok && body && body_len > 0) ok = send_all(fd, body, body_len);
    log_response(fd, status, ok);
}

static void send_json(int fd, int status, const char *status_text, const strbuf_t *sb) {
    send_response(fd, status, status_text, "application/json; charset=utf-8",
                  sb->data ? sb->data : "{}", sb->data ? sb->len : 2);
}

static void send_json_error(int fd, int status, const char *status_text, const char *msg) {
    strbuf_t sb;
    sb_init(&sb);
    sb_puts(&sb, "{\"ok\":false,\"error\":");
    sb_append_json_str(&sb, msg ? msg : "Unknown error");
    sb_puts(&sb, "}");
    send_json(fd, status, status_text, &sb);
    sb_free(&sb);
}

static bool get_query_param(const char *query, const char *key, char *out, size_t out_sz) {
    if (!query || !key || !out || out_sz == 0) return false;
    size_t klen = strlen(key);
    const char *p = query;
    while (*p) {
        const char *amp = strchr(p, '&');
        size_t seg_len = amp ? (size_t)(amp - p) : strlen(p);
        if (seg_len > klen && strncmp(p, key, klen) == 0 && p[klen] == '=') {
            char raw[1024];
            size_t vlen = seg_len - klen - 1;
            if (vlen >= sizeof(raw)) vlen = sizeof(raw) - 1;
            memcpy(raw, p + klen + 1, vlen);
            raw[vlen] = '\0';
            url_decode(raw, out, out_sz);
            return true;
        }
        if (!amp) break;
        p = amp + 1;
    }
    return false;
}

static void cache_release_families(tracked_repo_t *r, const gh_release_t *rel) {
    r->asset_families[0] = '\0';
    for (int i = 0; i < rel->elf_count; i++) {
        char fam[256];
        disk_family(rel->elves[i].name, fam, sizeof(fam));
        if (!fam[0]) continue;
        bool exists = false;
        const char *p = r->asset_families;
        while (*p) {
            const char *end = strchr(p, ',');
            size_t n = end ? (size_t)(end - p) : strlen(p);
            if (n == strlen(fam) && strncmp(p, fam, n) == 0) exists = true;
            if (!end) break;
            p = end + 1;
        }
        if (exists) continue;
        size_t len = strlen(r->asset_families);
        size_t need = strlen(fam) + (len ? 1 : 0);
        if (len + need + 1 > sizeof(r->asset_families)) break;
        if (len) strcat(r->asset_families, ",");
        strcat(r->asset_families, fam);
    }
}

static bool kv(strbuf_t *sb, const char *key, const char *value) {
    sb_puts(sb, ",");
    sb_append_json_str(sb, key);
    sb_puts(sb, ":");
    return sb_append_json_str(sb, value ? value : "");
}

static const disk_file_t *best_asset_match(const disk_list_t *list, const char *asset, const char *repo) {
    const disk_file_t *best = NULL;
    if (!list) return NULL;
    for (size_t i = 0; i < list->count; i++) {
        const disk_file_t *f = &list->items[i];
        if (!disk_match_asset(f, asset, repo)) continue;
        if (strcasecmp(disk_base(f->rel), disk_base(asset)) == 0) return f;
        if (!best) { best = f; continue; }
        if (f->version[0] && (!best->version[0] || disk_compare_versions(f->version, best->version) > 0))
            best = f;
    }
    return best;
}

static bool is_filename_label(const char *value, const disk_file_t *f, const tracked_repo_t *r) {
    const char *names[2] = { f->rel, r->installed_asset };
    for (int i = 0; i < 2; i++) {
        const char *base = disk_base(names[i]);
        if (!base[0]) continue;
        if (strcasecmp(value, base) == 0) return true;
        size_t n = strlen(base);
        if (n >= 4 && str_ends_with_ci(base, ".elf") &&
            strlen(value) == n - 4 && strncasecmp(value, base, n - 4) == 0) return true;
    }
    return false;
}

static const char *effective_version(const disk_file_t *f, const tracked_repo_t *r) {
    char parsed_f[128];
    disk_version(f->version, parsed_f, sizeof(parsed_f));
    bool qssr = r && strcasecmp(r->full_name, "princ3-ali/VI.QSSR") == 0;
    if (r && r->installed_file[0] &&
        (strcasecmp(r->installed_file, f->rel) == 0 ||
         (!strchr(r->installed_file, '/') && strcasecmp(r->installed_file, disk_base(f->rel)) == 0)) &&
        r->installed_tag[0]) {
        char parsed_saved[128];
        disk_version(r->installed_tag, parsed_saved, sizeof(parsed_saved));
        /* Recover releases whose recorded tag is actually the filename label. */
        if (qssr && f->build_version[0] && !parsed_saved[0] &&
            is_filename_label(r->installed_tag, f, r)) {
            return parsed_f[0] ? f->version : f->build_version;
        }
        /* Release tags and asset names can use different versioning schemes. */
        if (!parsed_f[0] || disk_compare_versions(f->version, r->installed_tag) == 0)
            return r->installed_tag;
    }
    if (!f->version[0] && qssr && f->build_version[0]) return f->build_version;
    return f->version;
}

static const disk_file_t *best_repo_match(const disk_list_t *list, const tracked_repo_t *r) {
    const disk_file_t *best = NULL;
    if (!list) return NULL;
    for (size_t i = 0; i < list->count; i++) {
        const disk_file_t *f = &list->items[i];
        if (!disk_match_repo(f, r)) continue;
        if (r->installed_file[0] && strcasecmp(r->installed_file, f->rel) == 0) return f;
        if (!best) { best = f; continue; }
        if (f->version[0] && (!best->version[0] || disk_compare_versions(f->version, best->version) > 0))
            best = f;
    }
    return best;
}

static bool repo_update_available(const disk_list_t *list, const tracked_repo_t *r) {
    if (!list || !r->latest_tag[0]) return false;
    for (size_t i = 0; i < list->count; i++) {
        const disk_file_t *f = &list->items[i];
        if (!disk_match_repo(f, r)) continue;
        const char *v = effective_version(f, r);
        if (!v[0] || strcmp(v, r->latest_tag) == 0) continue;
        char a[128], b[128];
        disk_version(v, a, sizeof(a));
        disk_version(r->latest_tag, b, sizeof(b));
        if (a[0] && b[0]) {
            if (disk_compare_versions(a, b) < 0) return true;
        } else return true;
    }
    return false;
}

static int count_disk_updates(const app_ctx_t *ctx) {
    disk_list_t *list = disk_scan(ctx->settings.payload_dir);
    int n = 0;
    for (int i = 0; i < ctx->repo_count; i++) {
        if (repo_update_available(list, &ctx->repos[i])) n++;
    }
    disk_free(list);
    return n;
}

static void copy_release_notes(char *dst, size_t dst_sz, const char *src) {
    if (!dst || !dst_sz) return;
    dst[0] = '\0';
    if (!src || !*src) return;
    while (*src == ' ' || *src == '\t' || *src == '\r' || *src == '\n') src++;
    size_t len = strlen(src);
    if (len < dst_sz) {
        memcpy(dst, src, len + 1);
        return;
    }
    size_t cut = dst_sz > 4 ? dst_sz - 4 : dst_sz - 1;
    while (cut > 0 && ((unsigned char)src[cut] & 0xc0) == 0x80) cut--;
    memcpy(dst, src, cut);
    if (dst_sz > 4) memcpy(dst + cut, "...", 4);
    else dst[cut] = '\0';
}

static void append_repo_from_disk(strbuf_t *sb, const tracked_repo_t *r, const disk_list_t *list) {
    const disk_file_t *f = best_repo_match(list, r);
    sb_puts(sb, "{");
    sb_puts(sb, "\"full_name\":"); sb_append_json_str(sb, r->full_name);
    kv(sb, "url", r->url);
    kv(sb, "label", r->label);
    kv(sb, "installed_tag", f ? effective_version(f, r) : "");
    kv(sb, "installed_file", f ? f->rel : "");
    kv(sb, "installed_asset", r->installed_asset);
    kv(sb, "installed_at", r->installed_at);
    kv(sb, "latest_tag", r->latest_tag);
    sb_printf(sb, ",\"latest_checked_at\":%lld", (long long)r->latest_checked_at);
    sb_printf(sb, ",\"installed\":%s", f ? "true" : "false");
    sb_printf(sb, ",\"has_update\":%s", repo_update_available(list, r) ? "true" : "false");
    sb_printf(sb, ",\"favorite\":%s", r->favorite ? "true" : "false");
    sb_printf(sb, ",\"locked\":%s", r->locked ? "true" : "false");
    kv(sb, "latest_notes", r->latest_notes);
    kv(sb, "latest_url", r->latest_url);
    sb_puts(sb, ",\"disk_files\":[");
    bool first = true;
    if (list) {
        for (size_t i = 0; i < list->count; i++) {
            if (!disk_match_repo(&list->items[i], r)) continue;
            if (!first) sb_puts(sb, ",");
            first = false;
            sb_append_json_str(sb, list->items[i].rel);
        }
    }
    sb_puts(sb, "]}");
}


static void append_asset_status(strbuf_t *sb, const app_ctx_t *ctx, const disk_list_t *list,
                                const char *name, int64_t size, const char *updated_at,
                                const char *repo, const char *tag) {
    const disk_file_t *f = best_asset_match(list, name, repo);
    const tracked_repo_t *tr = NULL;
    for (int i = 0; i < ctx->repo_count; i++) {
        if (strcasecmp(ctx->repos[i].full_name, repo) == 0) { tr = &ctx->repos[i]; break; }
    }

    /* A previously installed custom filename is also an installed copy. */
    if (!f && tr && list && tr->installed_file[0] && tr->installed_asset[0]) {
        char x[256], y[256];
        disk_family(name, x, sizeof(x));
        disk_family(tr->installed_asset, y, sizeof(y));
        if (x[0] && strcmp(x, y) == 0) {
            for (size_t i = 0; i < list->count; i++) {
                if (strcasecmp(list->items[i].rel, tr->installed_file) == 0) {
                    f = &list->items[i];
                    break;
                }
            }
        }
    }

    sb_puts(sb, "{");
    sb_puts(sb, "\"name\":"); sb_append_json_str(sb, name);
    sb_printf(sb, ",\"size\":%lld", (long long)size);
    kv(sb, "updated_at", updated_at);
    sb_printf(sb, ",\"installed\":%s", f ? "true" : "false");
    const char *state = "none";
    const char *v = "";
    if (f) {
        v = effective_version(f, tr);
        char target[128], current[128];
        disk_version(name, target, sizeof(target));
        if (!target[0] && tag) disk_version(tag, target, sizeof(target));
        disk_version(v, current, sizeof(current));
        state = "exact";
        if (current[0] && target[0]) {
            int cmp = disk_compare_versions(current, target);
            if (cmp < 0) state = "older";
            else if (cmp > 0) state = "newer";
        } else if (strcasecmp(disk_base(f->rel), name) != 0) {
            state = "family";
        }
    }
    kv(sb, "install_status", state);
    kv(sb, "disk_file", f ? f->rel : "");
    kv(sb, "disk_version", v);
}

static void append_release_json(strbuf_t *sb, const app_ctx_t *ctx, const gh_release_t *rel) {
    disk_list_t *list = disk_scan(ctx->settings.payload_dir);
    bool saved = false;
    for (int i = 0; i < ctx->repo_count; i++) {
        if (strcasecmp(ctx->repos[i].full_name, rel->full_name) == 0) saved = true;
    }
    sb_puts(sb, "{\"ok\":true");
    kv(sb, "owner", rel->owner);
    kv(sb, "repo", rel->repo);
    kv(sb, "full_name", rel->full_name);
    kv(sb, "tag_name", rel->tag_name);
    kv(sb, "release_name", rel->release_name);
    kv(sb, "published_at", rel->published_at);
    kv(sb, "html_url", rel->html_url);
    kv(sb, "body", rel->body);
    sb_printf(sb, ",\"prerelease\":%s", rel->prerelease ? "true" : "false");
    sb_printf(sb, ",\"from_html_fallback\":%s", rel->from_html_fallback ? "true" : "false");
    sb_printf(sb, ",\"saved\":%s", saved ? "true" : "false");
    sb_printf(sb, ",\"total_assets\":%d", rel->total_assets);
    sb_puts(sb, ",\"elves\":[");
    for (int i = 0; i < rel->elf_count; i++) {
        if (i > 0) sb_puts(sb, ",");
        append_asset_status(sb, ctx, list, rel->elves[i].name, rel->elves[i].size,
                            rel->elves[i].updated_at, rel->full_name, rel->tag_name);
        kv(sb, "download_url", rel->elves[i].download_url);
        sb_printf(sb, ",\"is_rar\":%s", rel->elves[i].is_rar ? "true" : "false");
        sb_puts(sb, "}");
    }
    sb_puts(sb, "]}");
    disk_free(list);
}

static void handle_api_release_disk(int fd, app_ctx_t *ctx, const char *body) {
    json_val_t *req = json_parse(body);
    if (!req || req->type != JSON_OBJECT) {
        json_free(req);
        send_json_error(fd, 400, "Bad Request", "Invalid JSON body");
        return;
    }
    const char *repo = json_get_str(req, "repo", "");
    const char *tag = json_get_str(req, "tag", "");
    const json_val_t *assets = json_obj_get(req, "assets");
    if (!assets || assets->type != JSON_ARRAY) {
        json_free(req);
        send_json_error(fd, 400, "Bad Request", "Missing assets");
        return;
    }
    strbuf_t sb;
    sb_init(&sb);
    state_lock();
    disk_list_t *list = disk_scan(ctx->settings.payload_dir);
    sb_puts(&sb, "{\"ok\":true,\"elves\":[");
    for (size_t i = 0; i < assets->u.arr.len && i < MAX_ASSETS; i++) {
        json_val_t *v = assets->u.arr.items[i];
        const char *name = v && v->type == JSON_STRING ? v->u.str : "";
        if (i) sb_puts(&sb, ",");
        append_asset_status(&sb, ctx, list, name, 0, "", repo, tag);
        sb_puts(&sb, "}");
    }
    sb_puts(&sb, "]}");
    disk_free(list);
    state_unlock();
    send_json(fd, 200, "OK", &sb);
    sb_free(&sb);
    json_free(req);
}

int send_elf_to_elfldr(const char *filepath, int port, char *err, size_t err_sz) {
    err[0] = '\0';
    FILE *fp = fopen(filepath, "rb");
    if (!fp) {
        snprintf(err, err_sz, "Cannot open %s: %s", filepath, strerror(errno));
        return -1;
    }

    unsigned char magic[4] = {0};
    if (fread(magic, 1, 4, fp) != 4 || magic[0] != 0x7f || magic[1] != 'E' || magic[2] != 'L' || magic[3] != 'F') {
        fclose(fp);
        snprintf(err, err_sz, "File is not a valid ELF binary");
        return -1;
    }
    rewind(fp);

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        fclose(fp);
        snprintf(err, err_sz, "socket() failed: %s", strerror(errno));
        return -1;
    }

    protect_socket(fd);
    struct timeval tv = { 10, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);

    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        snprintf(err, err_sz, "Could not connect to elfldr on 127.0.0.1:%d (%s)", port, strerror(errno));
        close(fd);
        fclose(fp);
        return -1;
    }

    const size_t buf_sz = 16384;
    char *buf = (char *)malloc(buf_sz);
    if (!buf) {
        snprintf(err, err_sz, "Out of memory sending payload");
        close(fd);
        fclose(fp);
        return -1;
    }
    size_t n;
    bool ok = true;
    while ((n = fread(buf, 1, buf_sz, fp)) > 0) {
        if (!send_all(fd, buf, n)) {
            snprintf(err, err_sz, "Failed sending payload to elfldr: %s", strerror(errno));
            ok = false;
            break;
        }
    }
    if (ok && ferror(fp)) {
        snprintf(err, err_sz, "Failed reading payload file");
        ok = false;
    }
    free(buf);
    if (!ok) {
        close(fd);
        fclose(fp);
        return -1;
    }
    shutdown(fd, SHUT_WR);

    close(fd);
    fclose(fp);
    log_msg("INFO", "Sent %s to elfldr on 127.0.0.1:%d", filepath, port);
    return 0;
}

static void handle_api_status(int fd, app_ctx_t *ctx) {
    strbuf_t sb;
    sb_init(&sb);

    state_lock();
    int upd = count_disk_updates(ctx);
    char url[128];
    snprintf(url, sizeof(url), "http://%s:%d", ctx->ip_addr, ctx->port);

    sb_puts(&sb, "{\"ok\":true");
    sb_puts(&sb, ",\"version\":"); sb_append_json_str(&sb, APP_VERSION);
    sb_puts(&sb, ",\"ip\":"); sb_append_json_str(&sb, ctx->ip_addr);
    sb_printf(&sb, ",\"port\":%d", ctx->port);
    sb_puts(&sb, ",\"url\":"); sb_append_json_str(&sb, url);
    sb_puts(&sb, ",\"payload_dir\":"); sb_append_json_str(&sb, ctx->settings.payload_dir);
    sb_puts(&sb, ",\"payload_manager_dir\":"); sb_append_json_str(&sb, disk_pm_root());
    sb_puts(&sb, ",\"data_dir\":"); sb_append_json_str(&sb, ctx->data_dir);
    sb_printf(&sb, ",\"updates_available\":%d", upd);
    sb_printf(&sb, ",\"repo_count\":%d", ctx->repo_count);
    sb_puts(&sb, ",\"settings\":{");
    sb_puts(&sb, "\"payload_dir\":"); sb_append_json_str(&sb, ctx->settings.payload_dir);
    sb_printf(&sb, ",\"has_token\":%s", ctx->settings.github_token[0] ? "true" : "false");
    sb_printf(&sb, ",\"notifications\":%s", ctx->settings.notifications ? "true" : "false");
    sb_printf(&sb, ",\"insecure_tls\":%s", ctx->settings.insecure_tls ? "true" : "false");
    sb_printf(&sb, ",\"elfldr_port\":%d", ctx->settings.elfldr_port);
    kv(&sb, "community_url", ctx->settings.community_url);
    kv(&sb, "community_default_url", DEFAULT_COMMUNITY_URL);
    kv(&sb, "active_theme", ctx->settings.active_theme[0] ? ctx->settings.active_theme : "crimson");
    sb_puts(&sb, "},\"progress\":{");
    sb_printf(&sb, "\"active\":%s", ctx->progress.active ? "true" : "false");
    sb_puts(&sb, ",\"filename\":"); sb_append_json_str(&sb, ctx->progress.filename);
    sb_printf(&sb, ",\"downloaded\":%lld", (long long)ctx->progress.downloaded);
    sb_printf(&sb, ",\"total\":%lld", (long long)ctx->progress.total);
    sb_puts(&sb, ",\"status\":"); sb_append_json_str(&sb, ctx->progress.status);
    sb_puts(&sb, "}}");
    state_unlock();

    send_json(fd, 200, "OK", &sb);
    sb_free(&sb);
}

static void handle_api_github_release(int fd, app_ctx_t *ctx, const char *query) {
    char url_param[512] = {0};
    if (!get_query_param(query, "url", url_param, sizeof(url_param)) || !url_param[0]) {
        send_json_error(fd, 400, "Bad Request", "Missing 'url' query parameter");
        return;
    }

    char owner[128], repo[128];
    if (!parse_github_repo(url_param, owner, sizeof(owner), repo, sizeof(repo))) {
        send_json_error(fd, 400, "Bad Request", "Invalid GitHub repository URL. Example: https://github.com/Swordpdf/ps5-fgng");
        return;
    }

    state_lock();
    app_settings_t settings_copy = ctx->settings;
    state_unlock();

    gh_release_t *rel = (gh_release_t *)calloc(1, sizeof(*rel));
    if (!rel) {
        send_json_error(fd, 500, "Internal Server Error", "Out of memory");
        return;
    }
    char tag_param[128] = {0};
    get_query_param(query, "tag", tag_param, sizeof(tag_param));

    char err[512] = {0};
    int rc = tag_param[0]
        ? gh_fetch_release_by_tag(&settings_copy, owner, repo, tag_param, rel, err, sizeof(err))
        : gh_fetch_latest_release(&settings_copy, owner, repo, rel, err, sizeof(err));
    if (rc != 0) {
        send_json_error(fd, 502, "Bad Gateway", err[0] ? err : "Failed to fetch GitHub release");
        free(rel);
        return;
    }

    /* Update cached latest_tag/notes if fetching latest for a tracked repo */
    state_lock();
    if (!tag_param[0]) {
        for (int i = 0; i < ctx->repo_count; i++) {
            if (strcasecmp(ctx->repos[i].full_name, rel->full_name) == 0) {
                snprintf(ctx->repos[i].latest_tag, sizeof(ctx->repos[i].latest_tag), "%s", rel->tag_name);
                copy_release_notes(ctx->repos[i].latest_notes, sizeof(ctx->repos[i].latest_notes), rel->body);
                snprintf(ctx->repos[i].latest_url, sizeof(ctx->repos[i].latest_url), "%s", rel->html_url);
                cache_release_families(&ctx->repos[i], rel);
                ctx->repos[i].latest_checked_at = time(NULL);
                ctx->repos[i].has_update = (ctx->repos[i].installed_tag[0] != '\0' &&
                                            rel->tag_name[0] != '\0' &&
                                            strcmp(ctx->repos[i].installed_tag, rel->tag_name) != 0);
                state_save_locked(ctx);
                break;
            }
        }
    }

    strbuf_t sb;
    sb_init(&sb);
    append_release_json(&sb, ctx, rel);
    state_unlock();
    send_json(fd, 200, "OK", &sb);
    sb_free(&sb);
    free(rel);
}


static void handle_api_github_releases(int fd, app_ctx_t *ctx, const char *query) {
    char url_param[512] = {0};
    if (!get_query_param(query, "url", url_param, sizeof(url_param)) || !url_param[0]) {
        send_json_error(fd, 400, "Bad Request", "Missing 'url' query parameter");
        return;
    }
    char owner[128], repo[128];
    if (!parse_github_repo(url_param, owner, sizeof(owner), repo, sizeof(repo))) {
        send_json_error(fd, 400, "Bad Request", "Invalid GitHub repository URL");
        return;
    }
    char lim_param[16] = {0};
    int limit = 5;
    if (get_query_param(query, "limit", lim_param, sizeof(lim_param)) && lim_param[0]) {
        int v = atoi(lim_param);
        if (v >= 1 && v <= MAX_RELEASES_LIST) limit = v;
    }

    state_lock();
    app_settings_t settings_copy = ctx->settings;
    state_unlock();

    gh_release_summary_t *list = (gh_release_summary_t *)calloc(MAX_RELEASES_LIST, sizeof(*list));
    if (!list) {
        send_json_error(fd, 500, "Internal Server Error", "Out of memory");
        return;
    }
    int count = 0;
    char err[512] = {0};
    if (gh_fetch_releases_list(&settings_copy, owner, repo, limit, list, &count, err, sizeof(err)) != 0) {
        send_json_error(fd, 502, "Bad Gateway", err[0] ? err : "Failed to fetch releases list");
        free(list);
        return;
    }

    char full[260];
    snprintf(full, sizeof(full), "%s/%s", owner, repo);
    strbuf_t sb;
    sb_init(&sb);
    sb_puts(&sb, "{\"ok\":true");
    kv(&sb, "repo", full);
    sb_puts(&sb, ",\"releases\":[");
    for (int i = 0; i < count; i++) {
        if (i > 0) sb_puts(&sb, ",");
        sb_puts(&sb, "{\"tag_name\":");
        sb_append_json_str(&sb, list[i].tag_name);
        kv(&sb, "name", list[i].name);
        kv(&sb, "published_at", list[i].published_at);
        kv(&sb, "html_url", list[i].html_url);
        sb_printf(&sb, ",\"prerelease\":%s,\"is_latest\":%s}",
                  list[i].prerelease ? "true" : "false", i == 0 ? "true" : "false");
    }
    sb_puts(&sb, "]}");
    free(list);
    send_json(fd, 200, "OK", &sb);
    sb_free(&sb);
}

static void handle_api_favorites_post(int fd, app_ctx_t *ctx, const char *body) {
    json_val_t *req = json_parse(body);
    if (!req || req->type != JSON_OBJECT) {
        json_free(req);
        send_json_error(fd, 400, "Bad Request", "Invalid JSON body");
        return;
    }
    const char *repo_in = json_get_str(req, "repo", "");
    if (!repo_in[0]) repo_in = json_get_str(req, "url", "");
    char owner[128], repo[128], full[260];
    if (!parse_github_repo(repo_in, owner, sizeof(owner), repo, sizeof(repo))) {
        json_free(req);
        send_json_error(fd, 400, "Bad Request", "Invalid GitHub repository");
        return;
    }
    snprintf(full, sizeof(full), "%s/%s", owner, repo);

    const json_val_t *fv = json_obj_get(req, "favorite");
    state_lock();
    bool target = (fv && fv->type == JSON_BOOL) ? fv->u.b : !state_is_favorite_locked(ctx, full);
    bool ok = state_set_favorite_locked(ctx, full, target);
    int saved = ok ? state_save_locked(ctx) : -1;
    state_unlock();
    json_free(req);

    if (!ok || saved != 0) {
        send_json_error(fd, 500, "Internal Server Error", "Could not save favourite state");
        return;
    }
    strbuf_t sb;
    sb_init(&sb);
    sb_puts(&sb, "{\"ok\":true");
    kv(&sb, "repo", full);
    sb_printf(&sb, ",\"favorite\":%s}", target ? "true" : "false");
    send_json(fd, 200, "OK", &sb);
    sb_free(&sb);
}

static void handle_api_repos_lock_post(int fd, app_ctx_t *ctx, const char *body) {
    json_val_t *req = json_parse(body);
    if (!req || req->type != JSON_OBJECT) {
        json_free(req);
        send_json_error(fd, 400, "Bad Request", "Invalid JSON body");
        return;
    }
    const char *repo_in = json_get_str(req, "repo", "");
    if (!repo_in[0]) repo_in = json_get_str(req, "url", "");
    char owner[128], repo[128], full[260];
    if (!parse_github_repo(repo_in, owner, sizeof(owner), repo, sizeof(repo))) {
        json_free(req);
        send_json_error(fd, 400, "Bad Request", "Invalid GitHub repository");
        return;
    }
    snprintf(full, sizeof(full), "%s/%s", owner, repo);

    const json_val_t *lv = json_obj_get(req, "locked");
    state_lock();
    tracked_repo_t *tr = NULL;
    for (int i = 0; i < ctx->repo_count; i++) {
        if (strcasecmp(ctx->repos[i].full_name, full) == 0) { tr = &ctx->repos[i]; break; }
    }
    if (!tr) {
        state_unlock();
        json_free(req);
        send_json_error(fd, 404, "Not Found", "Repository is not in My Repos");
        return;
    }
    bool target = (lv && lv->type == JSON_BOOL) ? lv->u.b : !tr->locked;
    tr->locked = target;
    int saved = state_save_locked(ctx);
    state_unlock();
    json_free(req);

    if (saved != 0) {
        send_json_error(fd, 500, "Internal Server Error", "Could not save lock state");
        return;
    }
    strbuf_t sb;
    sb_init(&sb);
    sb_puts(&sb, "{\"ok\":true");
    kv(&sb, "repo", full);
    sb_printf(&sb, ",\"locked\":%s}", target ? "true" : "false");
    send_json(fd, 200, "OK", &sb);
    sb_free(&sb);
}

static void handle_api_repos_export(int fd, app_ctx_t *ctx) {
    char now[64];
    iso_now(now, sizeof(now));
    strbuf_t sb;
    sb_init(&sb);
    sb_puts(&sb, "{\n  \"format\": \"slop-elf-updater-repos\",\n  \"version\": 1,\n");
    sb_puts(&sb, "  \"exported_at\": "); sb_append_json_str(&sb, now); sb_puts(&sb, ",\n");
    sb_puts(&sb, "  \"repos\": [\n");
    state_lock();
    for (int i = 0; i < ctx->repo_count; i++) {
        const tracked_repo_t *r = &ctx->repos[i];
        sb_puts(&sb, "    {\n      \"repo\": "); sb_append_json_str(&sb, r->full_name); sb_puts(&sb, ",\n");
        sb_puts(&sb, "      \"label\": "); sb_append_json_str(&sb, r->label); sb_puts(&sb, ",\n");
        sb_printf(&sb, "      \"favorite\": %s,\n", r->favorite ? "true" : "false");
        sb_printf(&sb, "      \"locked\": %s\n", r->locked ? "true" : "false");
        sb_printf(&sb, "    }%s\n", (i + 1 < ctx->repo_count) ? "," : "");
    }
    sb_puts(&sb, "  ],\n  \"favorites\": [");
    for (int i = 0; i < ctx->favorite_count; i++) {
        if (i > 0) sb_puts(&sb, ", ");
        sb_append_json_str(&sb, ctx->favorites[i]);
    }
    state_unlock();
    sb_puts(&sb, "]\n}\n");

    char hdr[512];
    int hlen = snprintf(hdr, sizeof(hdr),
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: application/json; charset=utf-8\r\n"
        "Content-Disposition: attachment; filename=\"slop-elf-updater-repos.json\"\r\n"
        "Content-Length: %zu\r\n"
        "Cache-Control: no-store\r\n"
        "Connection: close\r\n\r\n",
        sb.len);
    send_all(fd, hdr, (size_t)hlen);
    if (sb.data && sb.len) send_all(fd, sb.data, sb.len);
    sb_free(&sb);
}

static void handle_api_repos_import(int fd, app_ctx_t *ctx, const char *body) {
    json_val_t *req = json_parse(body);
    if (!req || req->type != JSON_OBJECT) {
        json_free(req);
        send_json_error(fd, 400, "Bad Request", "Invalid JSON body");
        return;
    }
    const char *mode = json_get_str(req, "mode", "merge");
    bool replace = strcasecmp(mode, "replace") == 0;
    const json_val_t *repos = json_obj_get(req, "repos");
    const json_val_t *favs = json_obj_get(req, "favorites");
    if ((!repos || repos->type != JSON_ARRAY) && (!favs || favs->type != JSON_ARRAY)) {
        json_free(req);
        send_json_error(fd, 400, "Bad Request", "Import JSON must include a 'repos' or 'favorites' array");
        return;
    }

    int imported = 0;
    state_lock();
    if (replace) {
        ctx->repo_count = 0;
        state_clear_favorites_locked(ctx);
    }
    if (repos && repos->type == JSON_ARRAY) {
        for (size_t i = 0; i < repos->u.arr.len; i++) {
            const json_val_t *item = repos->u.arr.items[i];
            const char *repo_in = NULL;
            const char *label = "";
            bool fav = false, locked = false;
            bool has_fav = false, has_locked = false;
            if (item && item->type == JSON_STRING) {
                repo_in = item->u.str;
            } else if (item && item->type == JSON_OBJECT) {
                repo_in = json_get_str(item, "repo", "");
                if (!repo_in[0]) repo_in = json_get_str(item, "full_name", "");
                if (!repo_in[0]) repo_in = json_get_str(item, "url", "");
                label = json_get_str(item, "label", "");
                const json_val_t *fv = json_obj_get(item, "favorite");
                if (fv && fv->type == JSON_BOOL) { has_fav = true; fav = fv->u.b; }
                const json_val_t *lv = json_obj_get(item, "locked");
                if (lv && lv->type == JSON_BOOL) { has_locked = true; locked = lv->u.b; }
            }
            char owner[128], rname[128], full[260];
            if (!repo_in || !parse_github_repo(repo_in, owner, sizeof(owner), rname, sizeof(rname))) continue;
            snprintf(full, sizeof(full), "%s/%s", owner, rname);
            tracked_repo_t *tr = NULL;
            if (state_upsert_repo_locked(ctx, full, *label ? label : full, &tr) == 0 && tr) {
                if (has_fav) state_set_favorite_locked(ctx, full, fav);
                if (has_locked) tr->locked = locked;
                imported++;
            }
        }
    }
    if (favs && favs->type == JSON_ARRAY) {
        for (size_t i = 0; i < favs->u.arr.len; i++) {
            const json_val_t *v = favs->u.arr.items[i];
            if (!v || v->type != JSON_STRING) continue;
            char owner[128], rname[128], full[260];
            if (!parse_github_repo(v->u.str, owner, sizeof(owner), rname, sizeof(rname))) continue;
            snprintf(full, sizeof(full), "%s/%s", owner, rname);
            state_set_favorite_locked(ctx, full, true);
        }
    }
    int total = ctx->repo_count;
    int fav_count = ctx->favorite_count;
    int saved = state_save_locked(ctx);
    state_unlock();
    json_free(req);

    if (saved != 0) {
        send_json_error(fd, 500, "Internal Server Error", "Could not save imported repositories");
        return;
    }
    strbuf_t sb;
    sb_init(&sb);
    sb_printf(&sb, "{\"ok\":true,\"imported\":%d,\"total\":%d,\"favorites\":%d,\"mode\":\"%s\"}",
              imported, total, fav_count, replace ? "replace" : "merge");
    send_json(fd, 200, "OK", &sb);
    sb_free(&sb);
}

static bool families_equal(const char *a, const char *b) {
    char x[256], y[256];
    disk_family(a, x, sizeof(x));
    disk_family(b, y, sizeof(y));
    return x[0] && strcmp(x, y) == 0;
}

static void parent_dir_of(const char *dir, const char *rel, char *out, size_t sz) {
    const char *slash = strrchr(rel, '/');
    if (!slash) {
        snprintf(out, sz, "%s", dir);
        return;
    }
    char parent[DISK_PATH_LEN];
    snprintf(parent, sizeof(parent), "%.*s", (int)(slash - rel), rel);
    disk_full(dir, parent, out, sz);
}

static void handle_api_install(int fd, app_ctx_t *ctx, const char *body) {
    json_val_t *req = json_parse(body);
    if (!req || req->type != JSON_OBJECT) {
        json_free(req);
        send_json_error(fd, 400, "Bad Request", "Invalid JSON body");
        return;
    }
    const char *repo_in = json_get_str(req, "repo", "");
    const char *asset_url = json_get_str(req, "asset_url", "");
    const char *asset_name = json_get_str(req, "asset_name", "");
    const char *target_in = json_get_str(req, "target_name", "");
    const char *tag = json_get_str(req, "tag", "");
    bool replace_old = json_get_bool(req, "replace_old", true);
    bool save_repo = json_get_bool(req, "save_repo", true);

    if (!*asset_url || !*asset_name) {
        json_free(req);
        send_json_error(fd, 400, "Bad Request", "Missing asset_url or asset_name");
        return;
    }

    char target_name[256];
    char asset_elf[256];
    asset_elf_name(asset_name, asset_elf, sizeof(asset_elf));
    bool is_rar = asset_is_rar(asset_name);
    const char *chosen = *target_in ? target_in : asset_elf;
    if (!sanitize_elf_filename(chosen, target_name, sizeof(target_name))) {
        json_free(req);
        send_json_error(fd, 400, "Bad Request", "Invalid target filename");
        return;
    }

    char owner[128], repo[128], full_name[260] = {0};
    if (*repo_in && parse_github_repo(repo_in, owner, sizeof(owner), repo, sizeof(repo)))
        snprintf(full_name, sizeof(full_name), "%s/%s", owner, repo);

    char pdir[512], previous[DISK_PATH_LEN] = {0};
    state_lock();
    snprintf(pdir, sizeof(pdir), "%s", ctx->settings.payload_dir);
    for (int i = 0; i < ctx->repo_count; i++) {
        tracked_repo_t *tr = &ctx->repos[i];
        if (full_name[0] && strcasecmp(tr->full_name, full_name) == 0 && tr->installed_file[0]) {
            if (!tr->installed_asset[0] || families_equal(tr->installed_asset, asset_name) ||
                disk_same_qssr_build(full_name, tr->installed_asset, asset_name))
                snprintf(previous, sizeof(previous), "%s", tr->installed_file);
            break;
        }
    }
    state_unlock();

    disk_list_t *list = disk_scan(pdir);
    if (!list || list->failed) {
        disk_free(list);
        json_free(req);
        send_json_error(fd, 500, "Internal Server Error", "Could not scan payload folder");
        return;
    }

    char *bufs = (char *)calloc(6, 1200);
    if (!bufs) {
        disk_free(list);
        json_free(req);
        send_json_error(fd, 500, "Internal Server Error", "Out of memory");
        return;
    }
    char *dest = bufs, *dest_dir = bufs + 1200, *removed = bufs + 2400,
         *full = bufs + 3600, *oldfull = bufs + 4800, *backup = bufs + 6000;

    /* Prefer a previous custom-named installation of this same asset. */
    int prep;
    bool created = false;
    const disk_file_t *custom = NULL;
    if (replace_old && previous[0] && !best_asset_match(list, asset_name, full_name)) {
        for (size_t i = 0; i < list->count; i++) {
            if (!strcmp(list->items[i].rel, previous)) { custom = &list->items[i]; break; }
        }
    }
    if (custom) {
        const char *slash = strrchr(custom->rel, '/');
        int n;
        if (!slash) n = snprintf(dest, 1200, "%s", target_name);
        else n = snprintf(dest, 1200, "%.*s/%s", (int)(slash - custom->rel), custom->rel, target_name);
        prep = (n < 0 || n >= DISK_PATH_LEN) ? -1 : 0;
        disk_full(pdir, dest, full, 1200);
        struct stat st;
        if (strcmp(dest, custom->rel) != 0 && lstat(full, &st) == 0) prep = -1;
    } else {
        prep = disk_prepare_destination(pdir, list, asset_name, target_name, full_name,
                                        replace_old, dest, DISK_PATH_LEN, &created);
    }

    parent_dir_of(pdir, dest, dest_dir, 1200);
    disk_full(pdir, dest, full, 1200);
    if (prep != 0 || strlen(full) + 8 >= 800 ||
        strlen(dest_dir) + strlen(disk_base(dest)) + 8 >= 800) {
        if (created) rmdir(dest_dir);
        free(bufs);
        disk_free(list);
        json_free(req);
        send_json_error(fd, 409, "Conflict", "Cannot choose a destination for this payload; check existing files and filename length");
        return;
    }

    int64_t bytes = 0;
    char err[512] = {0};
    int dl_rc = is_rar
        ? rar_download_and_install(ctx, asset_url, asset_name, dest_dir, disk_base(dest), &bytes, err, sizeof(err))
        : gh_download_elf(ctx, asset_url, dest_dir, disk_base(dest), &bytes, err, sizeof(err));
    if (dl_rc != 0) {
        if (created) rmdir(dest_dir);
        free(bufs);
        disk_free(list);
        json_free(req);
        send_json_error(fd, 502, "Bad Gateway", err[0] ? err : "Download failed");
        return;
    }

    int metadata_rc = disk_write_metadata(pdir, dest, tag, full_name);
    int removed_count = 0;
    bool cleanup_failed = false;
    if (replace_old) {
        for (size_t i = 0; i < list->count; i++) {
            disk_file_t *f = &list->items[i];
            if (strcmp(f->rel, dest) == 0) {
                if (!removed[0]) snprintf(removed, 1200, "%s", f->rel);
                continue;
            }
            bool match = disk_match_asset(f, asset_name, full_name) ||
                         (disk_same_qssr_build(full_name, f->rel, asset_name) &&
                          (!f->meta_repo[0] || strcasecmp(f->meta_repo, full_name) == 0) &&
                          !(target_in[0] && strcasecmp(target_name, asset_elf) != 0)) ||
                         (previous[0] && strcmp(f->rel, previous) == 0) ||
                         (*target_in && strcasecmp(disk_base(f->rel), target_name) == 0);
            if (!match) continue;
            disk_full(pdir, f->rel, oldfull, 1200);
            if (disk_delete_payload(pdir, f->rel) == 0) {
                removed_count++;
                if (!removed[0] || strcmp(removed, dest) == 0)
                    snprintf(removed, 1200, "%s", f->rel);
                log_msg("INFO", "Removed superseded payload %s (replaced by %s)", oldfull, full);
            } else {
                cleanup_failed = true;
                log_msg("WARN", "Could not remove superseded payload %s: %s", oldfull, strerror(errno));
            }
        }
    }
    (void)backup;

    bool state_failed = false;
    state_lock();
    if (full_name[0]) {
        tracked_repo_t *tr = NULL;
        for (int i = 0; i < ctx->repo_count; i++) {
            if (strcasecmp(ctx->repos[i].full_name, full_name) == 0) {
                tr = &ctx->repos[i];
                break;
            }
        }
        if (!tr && save_repo) state_upsert_repo_locked(ctx, full_name, full_name, &tr);
        if (tr) {
            snprintf(tr->installed_tag, sizeof(tr->installed_tag), "%s", tag);
            snprintf(tr->latest_tag, sizeof(tr->latest_tag), "%s", tag);
            snprintf(tr->installed_file, sizeof(tr->installed_file), "%s", dest);
            snprintf(tr->installed_asset, sizeof(tr->installed_asset), "%s", asset_name);
            iso_now(tr->installed_at, sizeof(tr->installed_at));
            tr->latest_checked_at = time(NULL);
            tr->has_update = false;
            state_failed = state_save_locked(ctx) != 0;
        }
    }
    state_unlock();

    if (*tag) ps5_notify(ctx, "Payload Installed: %s (%s)", disk_base(dest), tag);
    else ps5_notify(ctx, "Payload Installed: %s", disk_base(dest));

    strbuf_t sb;
    sb_init(&sb);
    sb_puts(&sb, "{\"ok\":true");
    kv(&sb, "filename", dest);
    kv(&sb, "payload_dir", pdir);
    kv(&sb, "path", full);
    sb_printf(&sb, ",\"bytes\":%lld", (long long)bytes);
    kv(&sb, "tag", tag);
    kv(&sb, "removed_old", removed);
    sb_printf(&sb, ",\"removed_count\":%d", removed_count);
    if (cleanup_failed || state_failed || metadata_rc != 0) {
        kv(&sb, "warning", cleanup_failed ? "Installed, but an older file could not be removed" :
            (state_failed ? "Installed, but settings could not be saved" :
             "Installed, but Payload Manager metadata could not be written"));
    }
    sb_puts(&sb, "}");
    send_json(fd, 200, "OK", &sb);
    sb_free(&sb);
    free(bufs);
    disk_free(list);
    json_free(req);
}

static void handle_api_repos_get(int fd, app_ctx_t *ctx) {
    strbuf_t sb;
    sb_init(&sb);
    sb_puts(&sb, "{\"ok\":true,\"repos\":[");
    state_lock();
    disk_list_t *list = disk_scan(ctx->settings.payload_dir);
    for (int i = 0; i < ctx->repo_count; i++) {
        if (i > 0) sb_puts(&sb, ",");
        append_repo_from_disk(&sb, &ctx->repos[i], list);
    }
    disk_free(list);
    state_unlock();
    sb_puts(&sb, "]}");
    send_json(fd, 200, "OK", &sb);
    sb_free(&sb);
}

static void handle_api_repos_post(int fd, app_ctx_t *ctx, const char *body) {
    json_val_t *req = json_parse(body);
    if (!req || req->type != JSON_OBJECT) {
        json_free(req);
        send_json_error(fd, 400, "Bad Request", "Invalid JSON body");
        return;
    }
    const char *url_in = json_get_str(req, "url", "");
    const char *label = json_get_str(req, "label", "");
    char owner[128], repo[128], full_name[260];
    if (!parse_github_repo(url_in, owner, sizeof(owner), repo, sizeof(repo))) {
        json_free(req);
        send_json_error(fd, 400, "Bad Request", "Invalid GitHub repo URL");
        return;
    }
    snprintf(full_name, sizeof(full_name), "%s/%s", owner, repo);

    state_lock();
    tracked_repo_t *tr = NULL;
    for (int i = 0; i < ctx->repo_count; i++) {
        if (strcasecmp(ctx->repos[i].full_name, full_name) == 0) tr = &ctx->repos[i];
    }
    bool already = tr != NULL;
    int rc = already ? 0 : state_upsert_repo_locked(ctx, full_name, *label ? label : full_name, &tr);
    int saved = 0;
    if (rc == 0 && tr && !already) {
        const json_val_t *assets = json_obj_get(req, "assets");
        if (assets && assets->type == JSON_ARRAY) {
            gh_release_t *tmp = (gh_release_t *)calloc(1, sizeof(*tmp));
            if (tmp) {
                for (size_t i = 0; i < assets->u.arr.len && tmp->elf_count < MAX_ASSETS; i++) {
                    json_val_t *v = assets->u.arr.items[i];
                    if (v && v->type == JSON_STRING)
                        snprintf(tmp->elves[tmp->elf_count++].name, sizeof(tmp->elves[0].name), "%s", v->u.str);
                }
                cache_release_families(tr, tmp);
                free(tmp);
            }
        }
        const char *latest = json_get_str(req, "tag", "");
        if (latest[0]) {
            snprintf(tr->latest_tag, sizeof(tr->latest_tag), "%s", latest);
            tr->latest_checked_at = time(NULL);
        }
        saved = state_save_locked(ctx);
    }
    strbuf_t sb;
    sb_init(&sb);
    if (rc == 0 && tr && saved == 0) {
        disk_list_t *list = disk_scan(ctx->settings.payload_dir);
        sb_puts(&sb, "{\"ok\":true,\"repo\":");
        append_repo_from_disk(&sb, tr, list);
        sb_printf(&sb, ",\"already_saved\":%s}", already ? "true" : "false");
        disk_free(list);
    } else if (saved != 0) {
        state_remove_repo_locked(ctx, full_name);
    }
    state_unlock();
    json_free(req);

    if (rc != 0 || saved != 0) {
        sb_free(&sb);
        if (saved != 0) send_json_error(fd, 500, "Internal Server Error", "Could not save repository list to the PS5");
        else send_json_error(fd, 400, "Bad Request", "Saved repository limit reached");
        return;
    }
    send_json(fd, 200, "OK", &sb);
    sb_free(&sb);
}

static void clear_repo_installation(tracked_repo_t *r) {
    r->installed_file[0] = '\0';
    r->installed_tag[0] = '\0';
    r->installed_asset[0] = '\0';
    r->installed_at[0] = '\0';
    r->has_update = false;
}

/* Remember asset families so renaming or deleting a file does not prevent future disk detection. */
static void remember_family(tracked_repo_t *r, const char *name) {
    if (!name || !*name) return;
    char fam[256];
    disk_family(name, fam, sizeof(fam));
    if (!fam[0]) return;
    const char *p = r->asset_families;
    while (*p) {
        const char *end = strchr(p, ',');
        size_t n = end ? (size_t)(end - p) : strlen(p);
        if (n == strlen(fam) && strncmp(p, fam, n) == 0) return;
        if (!end) break;
        p = end + 1;
    }
    size_t len = strlen(r->asset_families);
    if (len + strlen(fam) + 2 <= sizeof(r->asset_families)) {
        if (len) strcat(r->asset_families, ",");
        strcat(r->asset_families, fam);
    }
}

static void forget_deleted_file_locked(app_ctx_t *ctx, const disk_file_t *deleted) {
    const char *dir = ctx->settings.payload_dir;
    for (int i = 0; i < ctx->repo_count; i++) {
        tracked_repo_t *r = &ctx->repos[i];
        bool tracked = r->installed_file[0] &&
            (strcmp(r->installed_file, deleted->rel) == 0 ||
             (!strchr(r->installed_file, '/') &&
              strcasecmp(r->installed_file, disk_base(deleted->rel)) == 0));
        if (!tracked && !disk_match_repo(deleted, r)) continue;

        /* Keep another installed variant's tracking information if that file still exists. */
        if (!tracked && r->installed_file[0]) {
            char path[1200];
            struct stat st;
            disk_full(dir, r->installed_file, path, sizeof(path));
            if (lstat(path, &st) == 0 && S_ISREG(st.st_mode)) continue;
        }
        remember_family(r, r->installed_file);
        remember_family(r, r->installed_asset);
        remember_family(r, deleted->rel);
        clear_repo_installation(r);
    }
}

static void handle_api_remove_repos_and_elves(int fd, app_ctx_t *ctx, bool all, const char *repo) {
    tracked_repo_t *backup = (tracked_repo_t *)malloc(MAX_REPOS * sizeof(*backup));
    if (!backup) {
        send_json_error(fd, 500, "Internal Server Error", "Out of memory");
        return;
    }

    state_lock();
    int index = -1;
    for (int i = 0; i < ctx->repo_count; i++) {
        if (!all && strcasecmp(ctx->repos[i].full_name, repo) == 0) { index = i; break; }
    }
    if (!all && index < 0) {
        state_unlock();
        free(backup);
        send_json_error(fd, 404, "Not Found", "Repository is not in My Repos");
        return;
    }

    disk_list_t *list = disk_scan(ctx->settings.payload_dir);
    bool *selected = list && list->count ? (bool *)calloc(list->count, sizeof(bool)) : NULL;
    if (!list || list->failed || (list->count && !selected)) {
        disk_free(list);
        free(selected);
        state_unlock();
        free(backup);
        send_json_error(fd, 500, "Internal Server Error", "Could not scan payload folder; nothing was removed");
        return;
    }
    for (int i = 0; i < ctx->repo_count; i++) {
        if (!all && i != index) continue;
        for (size_t k = 0; k < list->count; k++) {
            if (disk_match_repo(&list->items[k], &ctx->repos[i])) selected[k] = true;
        }
    }

    int old_count = ctx->repo_count;
    memcpy(backup, ctx->repos, (size_t)old_count * sizeof(*backup));
    int removed = 1;
    if (all) {
        removed = old_count;
        memset(ctx->repos, 0, sizeof(ctx->repos));
        ctx->repo_count = 0;
    } else {
        state_remove_repo_locked(ctx, repo);
    }
    int saved = state_save_locked(ctx);
    if (saved != 0) {
        memcpy(ctx->repos, backup, (size_t)old_count * sizeof(*backup));
        ctx->repo_count = old_count;
        disk_free(list);
        free(selected);
        state_unlock();
        free(backup);
        send_json_error(fd, 500, "Internal Server Error", "Could not save repository list; no ELF files were deleted");
        return;
    }

    int deleted = 0, failed = 0;
    for (size_t k = 0; k < list->count; k++) {
        if (!selected[k]) continue;
        disk_file_t *f = &list->items[k];
        char full[1200];
        disk_full(ctx->settings.payload_dir, f->rel, full, sizeof(full));
        if (disk_delete_payload(ctx->settings.payload_dir, f->rel) == 0) {
            deleted++;
            forget_deleted_file_locked(ctx, f);
            log_msg("INFO", "Deleted payload %s while removing saved repositories", full);
        } else {
            failed++;
            log_msg("WARN", "Could not delete payload %s: %s", full, strerror(errno));
        }
    }
    if (deleted > 0 && state_save_locked(ctx) != 0)
        log_msg("ERROR", "Could not save state after deleting payload files");
    state_unlock();
    disk_free(list);
    free(selected);
    free(backup);

    log_msg("INFO", "Removed %d saved repositories and %d ELF files (%d deletion failures)",
            removed, deleted, failed);
    strbuf_t sb;
    sb_init(&sb);
    sb_printf(&sb, "{\"ok\":%s,\"removed\":%d,\"deleted_elves\":%d,\"failed_elves\":%d",
              failed ? "false" : "true", removed, deleted, failed);
    if (failed)
        kv(&sb, "error", "Repositories were removed, but some ELF files could not be deleted. Check the Installed tab.");
    sb_puts(&sb, "}");
    send_json(fd, failed ? 500 : 200, failed ? "Internal Server Error" : "OK", &sb);
    sb_free(&sb);
}

static void handle_api_repos_clear(int fd, app_ctx_t *ctx) {
    tracked_repo_t *backup = (tracked_repo_t *)malloc(MAX_REPOS * sizeof(*backup));
    if (!backup) {
        send_json_error(fd, 500, "Internal Server Error", "Out of memory");
        return;
    }
    state_lock();
    int count = ctx->repo_count;
    memcpy(backup, ctx->repos, (size_t)count * sizeof(*backup));
    memset(ctx->repos, 0, sizeof(ctx->repos));
    ctx->repo_count = 0;
    int rc = state_save_locked(ctx);
    if (rc != 0) {
        memcpy(ctx->repos, backup, (size_t)count * sizeof(*backup));
        ctx->repo_count = count;
    }
    state_unlock();
    free(backup);
    if (rc != 0) {
        send_json_error(fd, 500, "Internal Server Error", "Could not save the cleared repository list");
        return;
    }
    log_msg("INFO", "Cleared saved repository list (%d removed); installed payload files retained", count);
    strbuf_t sb;
    sb_init(&sb);
    sb_printf(&sb, "{\"ok\":true,\"removed\":%d}", count);
    send_json(fd, 200, "OK", &sb);
    sb_free(&sb);
}

static void handle_api_repos_delete(int fd, app_ctx_t *ctx, const char *query) {
    char delete_elf[16] = {0};
    if (get_query_param(query, "delete_elf", delete_elf, sizeof(delete_elf))) {
        if (strcmp(delete_elf, "1") == 0) {
            char all_flag[16] = {0}, name[260] = {0};
            if (get_query_param(query, "all", all_flag, sizeof(all_flag))) {
                if (strcmp(all_flag, "1") != 0) {
                    send_json_error(fd, 400, "Bad Request", "Invalid 'all' parameter");
                    return;
                }
                handle_api_remove_repos_and_elves(fd, ctx, true, "");
            } else if (get_query_param(query, "repo", name, sizeof(name)) && name[0]) {
                handle_api_remove_repos_and_elves(fd, ctx, false, name);
            } else {
                send_json_error(fd, 400, "Bad Request", "Missing 'repo' parameter");
            }
            return;
        }
        if (strcmp(delete_elf, "0") != 0) {
            send_json_error(fd, 400, "Bad Request", "Invalid 'delete_elf' parameter; use 0 or 1");
            return;
        }
    }
    char all[16] = {0};
    if (get_query_param(query, "all", all, sizeof(all))) {
        if (strcmp(all, "1") == 0) handle_api_repos_clear(fd, ctx);
        else send_json_error(fd, 400, "Bad Request", "Invalid 'all' parameter");
        return;
    }
    char repo[260] = {0};
    if (!get_query_param(query, "repo", repo, sizeof(repo)) || !repo[0]) {
        send_json_error(fd, 400, "Bad Request", "Missing 'repo' parameter");
        return;
    }
    tracked_repo_t *backup = (tracked_repo_t *)malloc(sizeof(*backup));
    if (!backup) {
        send_json_error(fd, 500, "Internal Server Error", "Out of memory");
        return;
    }
    state_lock();
    int index = -1;
    for (int i = 0; i < ctx->repo_count; i++) {
        if (strcasecmp(ctx->repos[i].full_name, repo) == 0) { index = i; break; }
    }
    bool removed = false;
    int saved = 0;
    if (index >= 0) {
        *backup = ctx->repos[index];
        removed = state_remove_repo_locked(ctx, repo);
        saved = state_save_locked(ctx);
        if (saved != 0) {
            for (int j = ctx->repo_count; j > index; j--) ctx->repos[j] = ctx->repos[j - 1];
            ctx->repos[index] = *backup;
            ctx->repo_count++;
        }
    }
    state_unlock();
    free(backup);
    if (saved != 0) {
        send_json_error(fd, 500, "Internal Server Error", "Could not save repository list to the PS5");
        return;
    }
    if (!removed) {
        send_json_error(fd, 404, "Not Found", "Repository is not in My Repos");
        return;
    }
    log_msg("INFO", "Removed saved repository %s", repo);
    strbuf_t sb;
    sb_init(&sb);
    sb_puts(&sb, "{\"ok\":true}");
    send_json(fd, 200, "OK", &sb);
    sb_free(&sb);
}

static void handle_api_check_updates(int fd, app_ctx_t *ctx, const char *body) {
    bool force = false;
    if (body && *body) {
        json_val_t *req = json_parse(body);
        if (req && req->type == JSON_OBJECT) {
            force = json_get_bool(req, "force", false);
        }
        json_free(req);
    }

    tracked_repo_t *snap = (tracked_repo_t *)calloc(MAX_REPOS, sizeof(*snap));
    gh_release_t *rel = (gh_release_t *)calloc(1, sizeof(*rel));
    if (!snap || !rel) {
        free(snap);
        free(rel);
        send_json_error(fd, 500, "Internal Server Error", "Out of memory");
        return;
    }
    state_lock();
    app_settings_t settings_copy = ctx->settings;
    int count = ctx->repo_count;
    memcpy(snap, ctx->repos, (size_t)count * sizeof(tracked_repo_t));
    state_unlock();

    int checked = 0, skipped = 0, errors = 0;
    time_t now = time(NULL);

    for (int i = 0; i < count; i++) {
        if (!force && snap[i].latest_checked_at > 0 && (now - snap[i].latest_checked_at) < 600) {
            skipped++;
            continue;
        }
        char owner[128], repo[128];
        if (!parse_github_repo(snap[i].full_name, owner, sizeof(owner), repo, sizeof(repo))) continue;
        char err[256] = {0};
        if (gh_fetch_latest_release(&settings_copy, owner, repo, rel, err, sizeof(err)) == 0) {
            checked++;
            state_lock();
            for (int k = 0; k < ctx->repo_count; k++) {
                if (strcasecmp(ctx->repos[k].full_name, snap[i].full_name) == 0) {
                    snprintf(ctx->repos[k].latest_tag, sizeof(ctx->repos[k].latest_tag), "%s", rel->tag_name);
                    copy_release_notes(ctx->repos[k].latest_notes, sizeof(ctx->repos[k].latest_notes), rel->body);
                    snprintf(ctx->repos[k].latest_url, sizeof(ctx->repos[k].latest_url), "%s", rel->html_url);
                    cache_release_families(&ctx->repos[k], rel);
                    ctx->repos[k].latest_checked_at = time(NULL);
                    ctx->repos[k].has_update = (ctx->repos[k].installed_tag[0] != '\0' &&
                                                rel->tag_name[0] != '\0' &&
                                                strcmp(ctx->repos[k].installed_tag, rel->tag_name) != 0);
                    break;
                }
            }
            state_unlock();
        } else {
            errors++;
            log_msg("WARN", "Update check failed for %s: %s", snap[i].full_name, err);
        }
    }

    state_lock();
    state_save_locked(ctx);
    int upd = count_disk_updates(ctx);
    strbuf_t sb;
    sb_init(&sb);
    sb_printf(&sb, "{\"ok\":true,\"checked\":%d,\"skipped\":%d,\"errors\":%d,\"updates_available\":%d,\"repos\":[",
              checked, skipped, errors, upd);
    disk_list_t *disk = disk_scan(ctx->settings.payload_dir);
    for (int i = 0; i < ctx->repo_count; i++) {
        if (i > 0) sb_puts(&sb, ",");
        append_repo_from_disk(&sb, &ctx->repos[i], disk);
    }
    disk_free(disk);
    sb_puts(&sb, "]}");
    state_unlock();

    if (checked > 0 && upd > 0) {
        ps5_notify(ctx, "Slop ELF Updater: %d update(s) available!", upd);
    }

    free(snap);
    free(rel);
    send_json(fd, 200, "OK", &sb);
    sb_free(&sb);
}

static void handle_api_installed_get(int fd, app_ctx_t *ctx) {
    strbuf_t sb;
    sb_init(&sb);
    state_lock();
    const char *pdir = ctx->settings.payload_dir;
    disk_list_t *list = disk_scan(pdir);
    sb_puts(&sb, "{\"ok\":true,\"payload_dir\":");
    sb_append_json_str(&sb, pdir);
    sb_puts(&sb, ",\"files\":[");
    if (list) {
        for (size_t k = 0; k < list->count; k++) {
            const disk_file_t *f = &list->items[k];
            const char *tracked = "", *tag = f->version;
            for (int i = 0; i < ctx->repo_count; i++) {
                if (disk_match_repo(f, &ctx->repos[i])) {
                    tracked = ctx->repos[i].full_name;
                    tag = effective_version(f, &ctx->repos[i]);
                    break;
                }
            }
            if (k) sb_puts(&sb, ",");
            sb_puts(&sb, "{\"name\":");
            sb_append_json_str(&sb, f->rel);
            sb_printf(&sb, ",\"size\":%lld,\"mtime\":%lld", (long long)f->size, (long long)f->mtime);
            kv(&sb, "tracked_repo", tracked);
            kv(&sb, "installed_tag", tag);
            sb_puts(&sb, "}");
        }
    }
    state_unlock();
    disk_free(list);
    sb_puts(&sb, "]}");
    send_json(fd, 200, "OK", &sb);
    sb_free(&sb);
}

static void handle_api_installed_delete(int fd, app_ctx_t *ctx, const char *query) {
    char raw_name[DISK_PATH_LEN] = {0}, full[1200], rel[DISK_PATH_LEN], pdir[512];
    if (!get_query_param(query, "name", raw_name, sizeof(raw_name)) || !raw_name[0]) {
        send_json_error(fd, 400, "Bad Request", "Invalid filename");
        return;
    }
    state_lock();
    snprintf(pdir, sizeof(pdir), "%s", ctx->settings.payload_dir);
    state_unlock();

    if (!disk_resolve_existing(pdir, raw_name, full, sizeof(full), rel, sizeof(rel))) {
        send_json_error(fd, 404, "Not Found", "Could not delete file");
        return;
    }

    state_lock();
    if (strcmp(pdir, ctx->settings.payload_dir) != 0) {
        state_unlock();
        send_json_error(fd, 409, "Conflict", "Payload folder changed; refresh and try again");
        return;
    }
    disk_list_t *list = disk_scan(pdir);
    disk_file_t *deleted = NULL;
    if (list) {
        for (size_t i = 0; i < list->count; i++) {
            if (strcmp(list->items[i].rel, rel) == 0) { deleted = &list->items[i]; break; }
        }
    }
    if (!deleted || disk_delete_payload(pdir, rel) != 0) {
        disk_free(list);
        state_unlock();
        send_json_error(fd, 404, "Not Found", "Could not delete file");
        return;
    }
    forget_deleted_file_locked(ctx, deleted);
    int saved = state_save_locked(ctx);
    disk_free(list);
    state_unlock();
    log_msg("INFO", "Deleted payload %s", full);

    strbuf_t sb;
    sb_init(&sb);
    sb_puts(&sb, "{\"ok\":true");
    kv(&sb, "filename", rel);
    if (saved != 0)
        kv(&sb, "warning", "ELF deleted, but the saved settings could not be updated");
    sb_puts(&sb, "}");
    send_json(fd, 200, "OK", &sb);
    sb_free(&sb);
}

static void handle_api_run(int fd, app_ctx_t *ctx, const char *body) {
    json_val_t *req = json_parse(body);
    if (!req || req->type != JSON_OBJECT) {
        json_free(req);
        send_json_error(fd, 400, "Bad Request", "Invalid JSON body");
        return;
    }
    const char *name = json_get_str(req, "name", "");
    char full[1200], pdir[512];
    state_lock();
    snprintf(pdir, sizeof(pdir), "%s", ctx->settings.payload_dir);
    int eport = ctx->settings.elfldr_port;
    state_unlock();

    if (!name[0] || !disk_resolve_existing(pdir, name, full, sizeof(full), NULL, 0)) {
        json_free(req);
        send_json_error(fd, 404, "Not Found", "Payload file not found");
        return;
    }

    char err[256] = {0};
    if (send_elf_to_elfldr(full, eport, err, sizeof(err)) != 0) {
        json_free(req);
        send_json_error(fd, 502, "Bad Gateway", err[0] ? err : "Failed to launch payload");
        return;
    }

    ps5_notify(ctx, "Launched payload: %s", disk_base(name));
    log_msg("INFO", "Launched payload %s", full);
    json_free(req);
    strbuf_t sb;
    sb_init(&sb);
    sb_puts(&sb, "{\"ok\":true}");
    send_json(fd, 200, "OK", &sb);
    sb_free(&sb);
}

static void handle_api_copy_legacy(int fd, app_ctx_t *ctx) {
    const char *legacy = ETAHEN_PAYLOAD_DIR;
#ifndef __PROSPERO__
    const char *test = getenv("PAYLOAD_UPDATER_TEST_LEGACY");
    if (test && *test) legacy = test;
#endif
    disk_list_t *list = disk_scan(legacy);
    if (!list) {
        send_json_error(fd, 500, "Internal Server Error", "Out of memory");
        return;
    }
    int copied = 0, skipped = 0, failed = 0;
    for (size_t i = 0; i < list->count; i++) {
        const disk_file_t *f = &list->items[i];
        char source[1200], out[DISK_PATH_LEN], repo[260] = {0}, tag[128] = {0};
        state_lock();
        for (int k = 0; k < ctx->repo_count; k++) {
            if (disk_match_repo(f, &ctx->repos[k])) {
                snprintf(repo, sizeof(repo), "%s", ctx->repos[k].full_name);
                snprintf(tag, sizeof(tag), "%s", effective_version(f, &ctx->repos[k]));
                break;
            }
        }
        state_unlock();
        disk_full(legacy, f->rel, source, sizeof(source));
        int rc = disk_copy_into(source, disk_pm_root(), f->rel, tag, repo, out, sizeof(out));
        if (rc == 0) {
            copied++;
            log_msg("INFO", "Copied %s to %s/%s", source, disk_pm_root(), out);
        } else if (rc == 1) skipped++;
        else failed++;
    }
    disk_free(list);
    strbuf_t sb;
    sb_init(&sb);
    sb_printf(&sb, "{\"ok\":true,\"copied\":%d,\"skipped\":%d,\"failed\":%d}", copied, skipped, failed);
    send_json(fd, 200, "OK", &sb);
    sb_free(&sb);
}

static void handle_api_settings(int fd, app_ctx_t *ctx, const char *body) {
    json_val_t *req = json_parse(body);
    if (!req || req->type != JSON_OBJECT) {
        json_free(req);
        send_json_error(fd, 400, "Bad Request", "Invalid JSON body");
        return;
    }

    const char *new_dir = json_get_str(req, "payload_dir", NULL);
    if (new_dir && *new_dir) {
        size_t n = strlen(new_dir);
        if (n >= sizeof(ctx->settings.payload_dir) || mkdir_p(new_dir) != 0) {
            json_free(req);
            send_json_error(fd, 400, "Bad Request", "Cannot create or access the selected payload folder");
            return;
        }
        const char *new_token = json_get_str(req, "github_token", "");
        if (strlen(new_token) >= sizeof(ctx->settings.github_token)) {
            json_free(req);
            send_json_error(fd, 400, "Bad Request", "GitHub token is too long");
            return;
        }
    }
    state_lock();
    const char *pdir = json_get_str(req, "payload_dir", NULL);
    if (pdir && *pdir) {
        snprintf(ctx->settings.payload_dir, sizeof(ctx->settings.payload_dir), "%s", pdir);
        ctx->settings.payload_dir_custom = disk_mode(pdir) == DISK_FLAT;
        disk_ensure_dirs(ctx->settings.payload_dir);
    }
    if (json_get_bool(req, "clear_token", false)) {
        ctx->settings.github_token[0] = '\0';
    } else {
        const char *tok = json_get_str(req, "github_token", NULL);
        if (tok && *tok) {
            snprintf(ctx->settings.github_token, sizeof(ctx->settings.github_token), "%s", tok);
        }
    }
    if (json_obj_get(req, "notifications")) {
        ctx->settings.notifications = json_get_bool(req, "notifications", ctx->settings.notifications);
    }
    if (json_obj_get(req, "insecure_tls")) {
        ctx->settings.insecure_tls = json_get_bool(req, "insecure_tls", ctx->settings.insecure_tls);
    }
    const char *community = json_get_str(req, "community_url", NULL);
    if (community) {
        while (*community == ' ') community++;
        if (*community && !community_url_valid(community)) {
            state_unlock();
            json_free(req);
            send_json_error(fd, 400, "Bad Request", "Community URL must start with https:// or http://");
            return;
        }
    }
    if (json_obj_get(req, "elfldr_port")) {
        int ep = (int)json_get_i64(req, "elfldr_port", ctx->settings.elfldr_port);
        if (ep > 0 && ep < 65536) ctx->settings.elfldr_port = ep;
    }
    if (community) {
        size_t n = strlen(community);
        while (n && community[n - 1] == ' ') n--;
        snprintf(ctx->settings.community_url, sizeof(ctx->settings.community_url), "%.*s", (int)n, community);
        if (strcmp(ctx->settings.community_url, DEFAULT_COMMUNITY_URL) == 0)
            ctx->settings.community_url[0] = '\0';
    }
    int saved = state_save_locked(ctx);
    char saved_dir[512];
    snprintf(saved_dir, sizeof(saved_dir), "%s", ctx->settings.payload_dir);
    state_unlock();
    json_free(req);
    if (saved != 0) {
        log_msg("ERROR", "Failed to save settings to %s", ctx->state_path);
        send_json_error(fd, 500, "Internal Server Error", "Could not save settings to the PS5");
        return;
    }

    log_msg("INFO", "Updated settings (payload_dir=%s)", saved_dir);
    handle_api_status(fd, ctx);
}

static void handle_api_logs(int fd, app_ctx_t *ctx) {
    FILE *fp = fopen(ctx->log_path, "rb");
    if (!fp) {
        send_response(fd, 200, "OK", "text/plain; charset=utf-8", "(no logs yet)\n", 14);
        return;
    }
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    if (sz < 0) {
        fclose(fp);
        send_json_error(fd, 500, "Internal Server Error", "Could not read log");
        return;
    }
    long start = (sz > 16384) ? (sz - 16384) : 0;
    fseek(fp, start, SEEK_SET);
    size_t to_read = (size_t)(sz - start);
    char *buf = (char *)malloc(to_read + 1);
    if (!buf) {
        fclose(fp);
        send_response(fd, 500, "Internal Server Error", "text/plain", "OOM", 3);
        return;
    }
    size_t n = fread(buf, 1, to_read, fp);
    fclose(fp);
    send_response(fd, 200, "OK", "text/plain; charset=utf-8", buf, n);
    free(buf);
}

/* Find the end of the header block in a byte buffer. */
static size_t find_header_end(const char *buf, size_t len) {
    for (size_t i = 0; i + 3 < len; i++) {
        if (buf[i] == '\r' && buf[i + 1] == '\n' && buf[i + 2] == '\r' && buf[i + 3] == '\n')
            return i;
    }
    return (size_t)-1;
}

static void header_value(const char *line, const char *end, char *out, size_t sz) {
    while (line < end && (*line == ' ' || *line == '\t')) line++;
    while (end > line && (end[-1] == ' ' || end[-1] == '\t')) end--;
    size_t n = (size_t)(end - line);
    if (n >= sz) n = sz - 1;
    memcpy(out, line, n);
    out[n] = '\0';
}

#include "community.inc"
#include "themes.inc"
#include "selfupdate.inc"
#include "update_all.inc"

static void handle_connection(int fd, app_ctx_t *ctx, int slot) {
    struct timeval tv = { 20, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    protect_socket(fd);

    size_t cap = 4096;
    char *req = (char *)malloc(cap + 1);
    if (!req) return;
    req[0] = '\0';

    size_t total = 0;
    size_t header_end = (size_t)-1;
    size_t content_len = 0;
    bool have_length = false;
    bool expect_continue = false;
    char host[256] = {0}, origin[320] = {0};

    for (;;) {
        if (header_end != (size_t)-1 && total - (header_end + 4) >= content_len) break;

        if (total == cap) {
            if (cap >= MAX_REQ_SIZE) {
                send_json_error(fd, 413, "Content Too Large", "Request is too large");
                goto done;
            }
            size_t ncap = cap * 2;
            if (ncap > MAX_REQ_SIZE) ncap = MAX_REQ_SIZE;
            char *nr = (char *)realloc(req, ncap + 1);
            if (!nr) {
                send_json_error(fd, 500, "Internal Server Error", "Out of memory");
                goto done;
            }
            req = nr;
            cap = ncap;
        }
        size_t want = cap - total;
        if (header_end != (size_t)-1) {
            size_t remaining = (header_end + 4 + content_len) - total;
            if (remaining < want) want = remaining;
        }
        ssize_t n = recv(fd, req + total, want, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            if (total > 0) {
                log_msg("WARN", "HTTP request ended or timed out before completion (%zu bytes received)", total);
                send_json_error(fd, 400, "Bad Request", "Incomplete HTTP request");
            }
            goto done;
        }
        total += (size_t)n;
        req[total] = '\0';

        if (header_end == (size_t)-1) {
            header_end = find_header_end(req, total);
            if (header_end == (size_t)-1) {
                if (total >= 32768) {
                    send_json_error(fd, 431, "Request Header Fields Too Large", "HTTP headers are too large");
                    goto done;
                }
                continue;
            }
            if (memchr(req, '\0', header_end)) {
                send_json_error(fd, 400, "Bad Request", "Invalid HTTP headers");
                goto done;
            }

            /* Identify the request before parsing the remaining headers, so errors are logged. */
            char m[16] = {0}, t[1024] = {0};
            const char *first_end = strstr(req, "\r\n");
            * (char *)first_end = '\0';
            int parsed = sscanf(req, "%15s %1023s", m, t);
            *(char *)first_end = '\r';
            if (parsed != 2) {
                send_json_error(fd, 400, "Bad Request", "Malformed HTTP request");
                goto done;
            }
            char *q = strchr(t, '?');
            if (q) *q = '\0';
            char lm[16], lp[512];
            clean_log_text(m, lm, sizeof(lm));
            clean_log_text(t, lp, sizeof(lp));
            pthread_mutex_lock(&g_req_mu);
            memcpy(g_requests[slot].method, lm, sizeof(lm));
            memcpy(g_requests[slot].path, lp, sizeof(lp));
            pthread_mutex_unlock(&g_req_mu);
            log_msg("INFO", "HTTP request: %s %s", lm, lp);

            const char *p = first_end + 2;
            const char *limit = req + header_end;
            while (p < limit) {
                const char *line_end = p;
                while (line_end < limit && !(line_end[0] == '\r' && line_end[1] == '\n')) line_end++;
                const char *colon = memchr(p, ':', (size_t)(line_end - p));
                if (!colon) {
                    send_json_error(fd, 400, "Bad Request", "Malformed HTTP header");
                    goto done;
                }
                size_t name_len = (size_t)(colon - p);
                const char *v = colon + 1;
                if (name_len == 14 && strncasecmp(p, "Content-Length", 14) == 0) {
                    while (v < line_end && (*v == ' ' || *v == '\t')) v++;
                    const char *ve = line_end;
                    while (ve > v && (ve[-1] == ' ' || ve[-1] == '\t')) ve--;
                    if (v == ve) {
                        send_json_error(fd, 400, "Bad Request", "Invalid Content-Length");
                        goto done;
                    }
                    size_t value = 0;
                    for (const char *c = v; c < ve; c++) {
                        if (*c < '0' || *c > '9') {
                            send_json_error(fd, 400, "Bad Request", "Invalid Content-Length");
                            goto done;
                        }
                        value = value * 10 + (size_t)(*c - '0');
                        if (value > MAX_REQ_SIZE) {
                            send_json_error(fd, 413, "Content Too Large", "Request body is too large");
                            goto done;
                        }
                    }
                    if (have_length && value != content_len) {
                        send_json_error(fd, 400, "Bad Request", "Conflicting Content-Length headers");
                        goto done;
                    }
                    content_len = value;
                    have_length = true;
                } else if (name_len == 17 && strncasecmp(p, "Transfer-Encoding", 17) == 0) {
                    char encoding[64];
                    header_value(v, line_end, encoding, sizeof(encoding));
                    if (strcasecmp(encoding, "identity") != 0) {
                        send_json_error(fd, 501, "Not Implemented", "Unsupported request Transfer-Encoding");
                        goto done;
                    }
                } else if (name_len == 4 && strncasecmp(p, "Host", 4) == 0) {
                    header_value(v, line_end, host, sizeof(host));
                } else if (name_len == 6 && strncasecmp(p, "Origin", 6) == 0) {
                    header_value(v, line_end, origin, sizeof(origin));
                } else if (name_len == 6 && strncasecmp(p, "Expect", 6) == 0) {
                    char expect[64];
                    header_value(v, line_end, expect, sizeof(expect));
                    expect_continue = strcasecmp(expect, "100-continue") == 0;
                }
                p = line_end + 2;
            }
            if (header_end + 4 + content_len > MAX_REQ_SIZE) {
                send_json_error(fd, 413, "Content Too Large", "Request is too large");
                goto done;
            }
            if (expect_continue && total - (header_end + 4) < content_len) {
                const char *cont = "HTTP/1.1 100 Continue\r\n\r\n";
                if (!send_all(fd, cont, strlen(cont))) goto done;
            }
        }
    }

    {
        char method[16] = {0}, target[1024] = {0};
        if (sscanf(req, "%15s %1023s", method, target) != 2) {
            send_json_error(fd, 400, "Bad Request", "Malformed HTTP request");
            goto done;
        }
        char *qmark = strchr(target, '?');
        const char *path = target;
        const char *query = "";
        if (qmark) {
            *qmark = '\0';
            query = qmark + 1;
        }
        /* Use an offset because the request buffer may have moved during realloc. */
        char *body = req + header_end + 4;
        body[content_len] = '\0';

        /* The UI is served by this server, so only same-origin browser writes are allowed. */
        if ((strcmp(method, "POST") == 0 || strcmp(method, "DELETE") == 0) && origin[0]) {
            char expected[272];
            snprintf(expected, sizeof(expected), "http://%s", host);
            if (!host[0] || strcasecmp(origin, expected) != 0) {
                send_json_error(fd, 403, "Forbidden", "Cross-origin request rejected");
                goto done;
            }
        }

        if (strcmp(method, "OPTIONS") == 0) {
            send_response(fd, 204, "No Content", "text/plain; charset=utf-8", NULL, 0);
        } else if (strcmp(method, "GET") == 0 && (strcmp(path, "/") == 0 || strcmp(path, "/index.html") == 0)) {
            send_response(fd, 200, "OK", "text/html; charset=utf-8", WEB_UI_HTML, WEB_UI_HTML_LEN);
        } else if (strcmp(method, "GET") == 0 && strcmp(path, "/api/status") == 0) {
            handle_api_status(fd, ctx);
        } else if (strcmp(method, "GET") == 0 && strcmp(path, "/api/github/release") == 0) {
            handle_api_github_release(fd, ctx, query);
        } else if (strcmp(method, "GET") == 0 && strcmp(path, "/api/github/releases") == 0) {
            handle_api_github_releases(fd, ctx, query);
        } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/favorites") == 0) {
            handle_api_favorites_post(fd, ctx, body);
        } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/repos/lock") == 0) {
            handle_api_repos_lock_post(fd, ctx, body);
        } else if (strcmp(method, "GET") == 0 && strcmp(path, "/api/repos/export") == 0) {
            handle_api_repos_export(fd, ctx);
        } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/repos/import") == 0) {
            handle_api_repos_import(fd, ctx, body);
        } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/install") == 0) {
            pthread_mutex_lock(&g_files_mu);
            handle_api_install(fd, ctx, body);
            pthread_mutex_unlock(&g_files_mu);
        } else if (strcmp(method, "GET") == 0 && strcmp(path, "/api/repos") == 0) {
            handle_api_repos_get(fd, ctx);
        } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/repos") == 0) {
            handle_api_repos_post(fd, ctx, body);
        } else if (strcmp(method, "DELETE") == 0 && strcmp(path, "/api/repos") == 0) {
            pthread_mutex_lock(&g_files_mu);
            handle_api_repos_delete(fd, ctx, query);
            pthread_mutex_unlock(&g_files_mu);
        } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/repos/clear") == 0) {
            pthread_mutex_lock(&g_files_mu);
            char clear_flag[16] = {0};
            if (get_query_param(query, "delete_elf", clear_flag, sizeof(clear_flag)) && strcmp(clear_flag, "1") == 0)
                handle_api_remove_repos_and_elves(fd, ctx, true, "");
            else if (clear_flag[0] && strcmp(clear_flag, "0") != 0)
                send_json_error(fd, 400, "Bad Request", "Invalid 'delete_elf' parameter; use 0 or 1");
            else
                handle_api_repos_clear(fd, ctx);
            pthread_mutex_unlock(&g_files_mu);
        } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/release-disk") == 0) {
            handle_api_release_disk(fd, ctx, body);
        } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/copy-legacy") == 0) {
            pthread_mutex_lock(&g_files_mu);
            handle_api_copy_legacy(fd, ctx);
            pthread_mutex_unlock(&g_files_mu);
        } else if (strcmp(method, "GET") == 0 && strcmp(path, "/api/self-update/check") == 0) {
            handle_api_self_update_check(fd, ctx);
        } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/self-update/apply") == 0) {
            handle_api_self_update_apply(fd, ctx, body);
        } else if (strcmp(method, "GET") == 0 && strcmp(path, "/api/github/readme") == 0) {
            handle_api_github_readme(fd, ctx, query);
        } else if (strcmp(method, "GET") == 0 && strcmp(path, "/api/community") == 0) {
            handle_api_community(fd, ctx);
        } else if (strcmp(method, "GET") == 0 && strcmp(path, "/api/community/versions") == 0) {
            handle_api_community_versions(fd, ctx, query);
        } else if (strcmp(method, "GET") == 0 && strcmp(path, "/api/themes") == 0) {
            handle_api_themes_get(fd, ctx);
        } else if (strcmp(method, "GET") == 0 && strcmp(path, "/api/themes/repo") == 0) {
            handle_api_themes_repo(fd, ctx);
        } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/themes") == 0) {
            pthread_mutex_lock(&g_files_mu);
            handle_api_themes_post(fd, ctx, body);
            pthread_mutex_unlock(&g_files_mu);
        } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/themes/active") == 0) {
            handle_api_themes_active_post(fd, ctx, body);
        } else if (strcmp(method, "DELETE") == 0 && strncmp(path, "/api/themes/", 12) == 0) {
            pthread_mutex_lock(&g_files_mu);
            char dec_id[128] = {0};
            url_decode(path + 12, dec_id, sizeof(dec_id));
            handle_api_themes_delete(fd, ctx, dec_id);
            pthread_mutex_unlock(&g_files_mu);
        } else if (strcmp(method, "DELETE") == 0 && strcmp(path, "/api/themes") == 0) {
            pthread_mutex_lock(&g_files_mu);
            char qid[128] = {0};
            get_query_param(query, "id", qid, sizeof(qid));
            handle_api_themes_delete(fd, ctx, qid);
            pthread_mutex_unlock(&g_files_mu);
        } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/update-all") == 0) {
            {
                json_val_t *ureq = body[0] ? json_parse(body) : NULL;
                bool preview = ureq && ureq->type == JSON_OBJECT && json_get_bool(ureq, "preview", false);
                json_free(ureq);
                handle_api_update_all(fd, ctx, preview);
            }
        } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/check-updates") == 0) {
            handle_api_check_updates(fd, ctx, body);
        } else if (strcmp(method, "GET") == 0 && strcmp(path, "/api/installed") == 0) {
            handle_api_installed_get(fd, ctx);
        } else if (strcmp(method, "DELETE") == 0 && strcmp(path, "/api/installed") == 0) {
            pthread_mutex_lock(&g_files_mu);
            handle_api_installed_delete(fd, ctx, query);
            pthread_mutex_unlock(&g_files_mu);
        } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/run") == 0) {
            pthread_mutex_lock(&g_files_mu);
            handle_api_run(fd, ctx, body);
            pthread_mutex_unlock(&g_files_mu);
        } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/settings") == 0) {
            handle_api_settings(fd, ctx, body);
        } else if (strcmp(method, "GET") == 0 && strcmp(path, "/api/logs") == 0) {
            handle_api_logs(fd, ctx);
        } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/shutdown") == 0) {
            strbuf_t sb;
            sb_init(&sb);
            sb_puts(&sb, "{\"ok\":true,\"message\":\"Shutting down Slop ELF Updater\"}");
            send_json(fd, 200, "OK", &sb);
            sb_free(&sb);
            log_msg("INFO", "Shutdown requested via web UI");
            ps5_notify(ctx, "Slop ELF Updater stopped");
            server_stop(ctx);
        } else {
            send_json_error(fd, 404, "Not Found", "Endpoint not found");
        }

    }

done:
    free(req);
}

static void *handle_client(void *arg) {
    conn_arg_t *ca = (conn_arg_t *)arg;
    int fd = ca->fd;
    int slot = -1;
    pthread_mutex_lock(&g_req_mu);
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (g_requests[i].used && g_requests[i].fd == fd) { slot = i; break; }
    }
    pthread_mutex_unlock(&g_req_mu);

    if (slot >= 0) handle_connection(fd, ca->ctx, slot);
    free(ca);

    /* Finish sending before closing, and discard any unread request bytes without blocking. */
    shutdown(fd, SHUT_WR);
    for (int i = 0; i < 4; i++) {
        struct pollfd pfd = { fd, POLLIN, 0 };
        if (poll(&pfd, 1, 0) <= 0 || !(pfd.revents & POLLIN)) break;
        char drain[1024];
        if (recv(fd, drain, sizeof(drain), 0) <= 0) break;
    }
    pthread_mutex_lock(&g_req_mu);
    close(fd);
    if (slot >= 0) memset(&g_requests[slot], 0, sizeof(g_requests[slot]));
    g_active_clients--;
    pthread_mutex_unlock(&g_req_mu);
    return NULL;
}

void server_stop(app_ctx_t *ctx) {
    /* The accept loop owns the listening socket and closes it itself. */
    ctx->running = 0;
}

#ifdef __PROSPERO__
/* libcurl's asynchronous DNS resolver creates threads with default attributes. */
int __real_pthread_create(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *);
int __wrap_pthread_create(pthread_t *thread, const pthread_attr_t *attr,
                          void *(*start)(void *), void *arg) {
    if (attr) return __real_pthread_create(thread, attr, start, arg);
    pthread_attr_t custom;
    if (pthread_attr_init(&custom) != 0)
        return __real_pthread_create(thread, attr, start, arg);
    int rc;
    if (pthread_attr_setstacksize(&custom, CLIENT_STACK_SIZE) == 0)
        rc = __real_pthread_create(thread, &custom, start, arg);
    else
        rc = __real_pthread_create(thread, attr, start, arg);
    pthread_attr_destroy(&custom);
    return rc;
}
#endif

int server_start(app_ctx_t *ctx) {
    int sfd = socket(AF_INET, SOCK_STREAM, 0);
    if (sfd < 0) {
        log_msg("ERROR", "socket() failed: %s", strerror(errno));
        return -1;
    }

    int opt = 1;
    setsockopt(sfd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons((uint16_t)ctx->port);

    if (bind(sfd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        log_msg("ERROR", "bind(0.0.0.0:%d) failed: %s", ctx->port, strerror(errno));
        close(sfd);
        return -1;
    }

    if (listen(sfd, 16) != 0) {
        log_msg("ERROR", "listen() failed: %s", strerror(errno));
        close(sfd);
        return -1;
    }

    ctx->listen_fd = sfd;
    ctx->running = 1;
    log_msg("INFO", "HTTP server listening on http://%s:%d (payload_dir=%s)",
            ctx->ip_addr, ctx->port, ctx->settings.payload_dir);
    ps5_notify(ctx, "Slop ELF Updater v%s\nOpen http://%s:%d on your phone",
               APP_VERSION, ctx->ip_addr, ctx->port);

    while (ctx->running) {
        struct pollfd pfd = { sfd, POLLIN, 0 };
        int ready = poll(&pfd, 1, 250);
        if (!ctx->running) break;
        if (ready == 0) continue;
        if (ready < 0) {
            if (errno == EINTR) continue;
            log_msg("WARN", "poll() failed: %s", strerror(errno));
            usleep(50000);
            continue;
        }

        struct sockaddr_in caddr;
        socklen_t clen = sizeof(caddr);
        int cfd = accept(sfd, (struct sockaddr *)&caddr, &clen);
        if (cfd < 0) {
            if (!ctx->running) break;
            if (errno == EINTR) continue;
            usleep(50000);
            continue;
        }

        conn_arg_t *ca = (conn_arg_t *)malloc(sizeof(conn_arg_t));
        int slot = -1;
        pthread_mutex_lock(&g_req_mu);
        if (ca) {
            for (int k = 0; k < MAX_CLIENTS; k++) {
                if (!g_requests[k].used) {
                    slot = k;
                    memset(&g_requests[k], 0, sizeof(g_requests[k]));
                    g_requests[k].used = true;
                    g_requests[k].fd = cfd;
                    memcpy(g_requests[k].method, "?", 2);
                    memcpy(g_requests[k].path, "?", 2);
                    g_active_clients++;
                    break;
                }
            }
        }
        pthread_mutex_unlock(&g_req_mu);
        if (slot < 0) {
            free(ca);
            const char *busy = "Server busy";
            const char response[] =
                "HTTP/1.1 503 Service Unavailable\r\n"
                "Content-Type: text/plain\r\n"
                "Content-Length: 11\r\n"
                "Connection: close\r\n\r\n";
            protect_socket(cfd);
            struct timeval short_tv = { 1, 0 };
            setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &short_tv, sizeof(short_tv));
            if (send_all(cfd, response, sizeof(response) - 1)) send_all(cfd, busy, strlen(busy));
            close(cfd);
            log_msg("WARN", "HTTP response: ? ? -> 503 (too many concurrent connections)");
            continue;
        }
        ca->fd = cfd;
        ca->ctx = ctx;

        pthread_t th;
        pthread_attr_t attr;
        int rc = pthread_attr_init(&attr);
        if (rc == 0) {
            rc = pthread_attr_setstacksize(&attr, CLIENT_STACK_SIZE);
            if (rc == 0) rc = pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
            if (rc == 0) rc = pthread_create(&th, &attr, handle_client, ca);
            pthread_attr_destroy(&attr);
        }
        if (rc != 0) {
            log_msg("ERROR", "Could not start HTTP worker thread: %s", strerror(rc));
            const char response[] =
                "HTTP/1.1 503 Service Unavailable\r\n"
                "Content-Length: 0\r\n"
                "Connection: close\r\n\r\n";
            protect_socket(cfd);
            send_all(cfd, response, sizeof(response) - 1);
            pthread_mutex_lock(&g_req_mu);
            close(cfd);
            memset(&g_requests[slot], 0, sizeof(g_requests[slot]));
            g_active_clients--;
            pthread_mutex_unlock(&g_req_mu);
            free(ca);
        }
    }

    close(sfd);
    ctx->listen_fd = -1;

    /* A self-update restart sends the new ELF after this socket is closed.
     * Keep the process alive until that worker finishes and exits. */
    while (g_restart_pending) usleep(100000);

    /* Let in-flight requests finish before the process cleans up libcurl. */
    for (int i = 0; i < 50; i++) {
        pthread_mutex_lock(&g_req_mu);
        int active = g_active_clients;
        pthread_mutex_unlock(&g_req_mu);
        if (active == 0) return 0;
        usleep(100000);
    }
    pthread_mutex_lock(&g_req_mu);
    int active = g_active_clients;
    pthread_mutex_unlock(&g_req_mu);
    if (active) {
        log_msg("WARN", "Stopping with %d active HTTP connection(s)", active);
        return 2;
    }
    return 0;
}
