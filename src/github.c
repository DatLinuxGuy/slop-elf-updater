#include "app.h"
#include "ca_bundle.h"
#include "json.h"

#include <ctype.h>
#include <curl/curl.h>
#include <curl/curlver.h>
#include <pthread.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static _Thread_local bool g_no_cache_headers = false;

static bool is_valid_gh_segment(const char *s, size_t n) {
    if (n == 0 || n > 100) return false;
    if (n == 1 && s[0] == '.') return false;
    if (n == 2 && s[0] == '.' && s[1] == '.') return false;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (!(isalnum(c) || c == '-' || c == '_' || c == '.')) return false;
    }
    return true;
}

bool parse_github_repo(const char *input, char *owner, size_t owner_sz,
                       char *repo, size_t repo_sz) {
    if (!input) return false;
    while (*input && isspace((unsigned char)*input)) input++;
    if (!*input) return false;

    const char *p = input;
    if (strncasecmp(p, "https://", 8) == 0) p += 8;
    else if (strncasecmp(p, "http://", 7) == 0) p += 7;

    if (strncasecmp(p, "www.", 4) == 0) p += 4;
    if (strncasecmp(p, "github.com/", 11) == 0) {
        p += 11;
    } else if (strstr(p, "://") != NULL || strchr(p, '.') != NULL) {
        /* If there's a host before '/', only allow github.com unless it's owner/repo with a dot in repo name */
        const char *slash = strchr(p, '/');
        if (!slash) return false;
        /* Check if first segment looks like another domain (contains a dot AND is not owner/repo? Wait: GitHub usernames cannot contain dots!) */
        for (const char *q = p; q < slash; q++) {
            if (*q == '.') return false;
        }
    }

    while (*p == '/') p++;
    const char *slash = strchr(p, '/');
    if (!slash) return false;
    size_t olen = (size_t)(slash - p);
    if (!is_valid_gh_segment(p, olen) || olen >= owner_sz) return false;

    const char *rstart = slash + 1;
    while (*rstart == '/') rstart++;
    const char *rend = rstart;
    while (*rend && *rend != '/' && *rend != '?' && *rend != '#' && !isspace((unsigned char)*rend)) {
        rend++;
    }
    size_t rlen = (size_t)(rend - rstart);
    if (rlen > 4 && strncasecmp(rstart + rlen - 4, ".git", 4) == 0) {
        rlen -= 4;
    }
    if (!is_valid_gh_segment(rstart, rlen) || rlen >= repo_sz) return false;

    memcpy(owner, p, olen);
    owner[olen] = '\0';
    memcpy(repo, rstart, rlen);
    repo[rlen] = '\0';
    return true;
}

#if LIBCURL_VERSION_NUM < 0x074D00
#error "libcurl 7.77.0 or newer is required for CURLOPT_CAINFO_BLOB"
#endif

static pthread_mutex_t g_ca_mu = PTHREAD_MUTEX_INITIALIZER;
static char g_ca_file[640];

/* CURLOPT_CAINFO_BLOB is an enum value, so never test it with #ifdef. */
int gh_prepare_ca(const char *data_dir) {
    pthread_mutex_lock(&g_ca_mu);
    char path[640];
    snprintf(path, sizeof(path), "%s/ca-bundle.pem", data_dir);
    FILE *fp = fopen(path, "wb");
    int rc = -1;
    if (fp) {
        size_t n = fwrite(EMBEDDED_CA_BUNDLE, 1, EMBEDDED_CA_BUNDLE_LEN, fp);
        int closed = fclose(fp);
        if (n == EMBEDDED_CA_BUNDLE_LEN && closed == 0) {
            snprintf(g_ca_file, sizeof(g_ca_file), "%s", path);
            rc = 0;
        } else {
            remove(path);
        }
    }
    pthread_mutex_unlock(&g_ca_mu);
    if (rc == 0) log_msg("INFO", "TLS: embedded CA bundle ready (%zu bytes); file fallback %s",
                         EMBEDDED_CA_BUNDLE_LEN, path);
    else log_msg("WARN", "TLS: embedded CA bundle ready; could not write file fallback %s", path);
    return rc;
}

static CURLcode configure_curl_tls(CURL *curl, const app_settings_t *settings) {
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_IPRESOLVE, (long)CURL_IPRESOLVE_V4);
    curl_easy_setopt(curl, CURLOPT_HTTP_VERSION, (long)CURL_HTTP_VERSION_1_1);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 10L);
    curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "https,http");
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 30L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "ps5-payload-updater/" APP_VERSION);

    if (settings && settings->insecure_tls) {
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 0L);
        return CURLE_OK;
    }

    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
    struct curl_blob blob;
    blob.data = (void *)EMBEDDED_CA_BUNDLE;
    blob.len = EMBEDDED_CA_BUNDLE_LEN;
    blob.flags = CURL_BLOB_COPY;
    curl_easy_setopt(curl, CURLOPT_CAPATH, (char *)NULL);
    CURLcode rc = curl_easy_setopt(curl, CURLOPT_CAINFO_BLOB, &blob);
    if (rc != CURLE_OK) {
        char path[640];
        pthread_mutex_lock(&g_ca_mu);
        snprintf(path, sizeof(path), "%s", g_ca_file);
        pthread_mutex_unlock(&g_ca_mu);
        log_msg("WARN", "TLS: CAINFO_BLOB failed (%s); trying CA file", curl_easy_strerror(rc));
        if (path[0]) rc = curl_easy_setopt(curl, CURLOPT_CAINFO, path);
    }
    /* Fail closed rather than silently using an unrelated or missing certificate store. */
    return rc;
}

/* Log only scheme, host and path: release download redirects contain signed query strings. */
static void log_url(const char *prefix, const char *url) {
    char clean[512];
    snprintf(clean, sizeof(clean), "%s", url ? url : "");
    char *q = strpbrk(clean, "?#");
    if (q) *q = '\0';
    log_msg("INFO", "%s %s", prefix, clean);
}

static size_t write_strbuf_cb(char *ptr, size_t size, size_t nmemb, void *userdata) {
    size_t total = size * nmemb;
    strbuf_t *sb = (strbuf_t *)userdata;
    if (sb->len + total > 4 * 1024 * 1024) return 0; /* 4 MiB safety cap for API/HTML responses */
    if (!sb_append(sb, ptr, total)) return 0;
    return total;
}

static int http_get_text(const app_settings_t *settings, const char *url,
                         bool is_api, long *out_http_code,
                         char *out_effective_url, size_t eff_sz,
                         strbuf_t *out_body, char *err, size_t err_sz);

static int http_get_text_auth(const app_settings_t *settings, const char *url,
                         bool is_api, bool send_token, long *out_http_code,
                         char *out_effective_url, size_t eff_sz,
                         strbuf_t *out_body, char *err, size_t err_sz) {
    CURL *curl = curl_easy_init();
    if (!curl) {
        snprintf(err, err_sz, "curl_easy_init failed");
        return -1;
    }

    struct curl_slist *hdrs = NULL;
    if (is_api) {
        bool raw_readme = strstr(url, "/readme") != NULL;
        hdrs = curl_slist_append(hdrs, raw_readme ? "Accept: application/vnd.github.html+json"
                                                  : "Accept: application/vnd.github+json");
        hdrs = curl_slist_append(hdrs, "X-GitHub-Api-Version: 2022-11-28");
    } else {
        hdrs = curl_slist_append(hdrs, "Accept: text/html,application/xhtml+xml");
    }
    if (g_no_cache_headers) {
        hdrs = curl_slist_append(hdrs, "Cache-Control: no-cache");
        hdrs = curl_slist_append(hdrs, "Pragma: no-cache");
    }
    if ((is_api || send_token) && settings && settings->github_token[0]) {
        char auth[320];
            snprintf(auth, sizeof(auth), "Authorization: Bearer %s", settings->github_token);
        hdrs = curl_slist_append(hdrs, auth);
    }

    char *detail = (char *)calloc(1, CURL_ERROR_SIZE);
    CURLcode setup = configure_curl_tls(curl, settings);
    if (setup != CURLE_OK) {
        snprintf(err, err_sz, "TLS configuration failed: %s", curl_easy_strerror(setup));
        log_msg("ERROR", "%s", err);
        free(detail);
        curl_slist_free_all(hdrs);
        curl_easy_cleanup(curl);
        return -1;
    }
    if (detail) curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, detail);
    log_url("GitHub GET:", url);
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hdrs);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_strbuf_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, out_body);

    CURLcode rc = curl_easy_perform(curl);
    long code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
    log_msg(rc == CURLE_OK ? "INFO" : "WARN", "GitHub GET result: HTTP %ld, curl %d%s%s",
            code, (int)rc, rc == CURLE_OK ? "" : " - ",
            rc == CURLE_OK ? "" : ((detail && detail[0]) ? detail : curl_easy_strerror(rc)));
    if (out_http_code) *out_http_code = code;

    if (out_effective_url && eff_sz > 0) {
        char *eff = NULL;
        curl_easy_getinfo(curl, CURLINFO_EFFECTIVE_URL, &eff);
        snprintf(out_effective_url, eff_sz, "%s", eff ? eff : "");
    }

    if (rc != CURLE_OK) {
        snprintf(err, err_sz, "HTTPS request failed: %s",
                 (detail && detail[0]) ? detail : curl_easy_strerror(rc));
        curl_easy_cleanup(curl);
        free(detail);
        curl_slist_free_all(hdrs);
        return -1;
    }
    curl_easy_cleanup(curl);
    free(detail);
    curl_slist_free_all(hdrs);
    return 0;
}

/* Add an installable asset. ELF assets are always added; RAR assets are kept in a
 * separate list and only offered when the release has no standalone .elf. */
static void release_add_asset(gh_release_t *out, gh_asset_t *rars, int *rar_count,
                              const char *name, const char *url, int64_t size,
                              const char *updated_at) {
    bool rar = asset_is_rar(name);
    if (!rar && !str_ends_with_ci(name, ".elf")) return;
    gh_asset_t *list = rar ? rars : out->elves;
    int *count = rar ? rar_count : &out->elf_count;
    if (*count >= MAX_ASSETS) return;
    for (int k = 0; k < *count; k++)
        if (strcmp(list[k].name, name) == 0) return;
    gh_asset_t *dst = &list[(*count)++];
    memset(dst, 0, sizeof(*dst));
    snprintf(dst->name, sizeof(dst->name), "%s", name);
    snprintf(dst->download_url, sizeof(dst->download_url), "%s", url);
    dst->size = size;
    if (updated_at) snprintf(dst->updated_at, sizeof(dst->updated_at), "%s", updated_at);
    dst->is_rar = rar;
}

static void release_finish_assets(gh_release_t *out, const gh_asset_t *rars, int rar_count) {
    if (out->elf_count == 0 && rar_count > 0) {
        for (int i = 0; i < rar_count && out->elf_count < MAX_ASSETS; i++)
            out->elves[out->elf_count++] = rars[i];
    }
}

static int parse_release_json_obj(const json_val_t *rel, const char *owner, const char *repo,
                                  gh_release_t *out) {
    if (!rel || rel->type != JSON_OBJECT) return -1;
    memset(out, 0, sizeof(*out));
    snprintf(out->owner, sizeof(out->owner), "%s", owner);
    snprintf(out->repo, sizeof(out->repo), "%s", repo);
    snprintf(out->full_name, sizeof(out->full_name), "%s/%s", owner, repo);
    snprintf(out->tag_name, sizeof(out->tag_name), "%s", json_get_str(rel, "tag_name", ""));
    snprintf(out->release_name, sizeof(out->release_name), "%s", json_get_str(rel, "name", out->tag_name));
    snprintf(out->published_at, sizeof(out->published_at), "%s", json_get_str(rel, "published_at", ""));
    snprintf(out->html_url, sizeof(out->html_url), "%s", json_get_str(rel, "html_url", ""));
    snprintf(out->body, sizeof(out->body), "%.1400s", json_get_str(rel, "body", ""));
    out->prerelease = json_get_bool(rel, "prerelease", false);

    gh_asset_t rars[MAX_ASSETS];
    int rar_count = 0;
    const json_val_t *assets = json_obj_get(rel, "assets");
    if (assets && assets->type == JSON_ARRAY) {
        out->total_assets = (int)assets->u.arr.len;
        for (size_t i = 0; i < assets->u.arr.len; i++) {
            const json_val_t *a = assets->u.arr.items[i];
            if (!a || a->type != JSON_OBJECT) continue;
            const char *name = json_get_str(a, "name", "");
            const char *durl = json_get_str(a, "browser_download_url", "");
            if (!*name || !*durl) continue;
            release_add_asset(out, rars, &rar_count, name, durl, json_get_i64(a, "size", 0),
                              json_get_str(a, "updated_at", ""));
        }
    }
    release_finish_assets(out, rars, rar_count);
    return 0;
}

/* HTML fallback when api.github.com is rate-limited (403/429 without token) */
static int gh_fetch_release_html_fallback(const app_settings_t *settings,
                                          const char *owner, const char *repo,
                                          gh_release_t *out, char *err, size_t err_sz) {
    char url[512];
    snprintf(url, sizeof(url), "https://github.com/%s/%s/releases/latest", owner, repo);

    strbuf_t body;
    sb_init(&body);
    long code = 0;
    char eff[512] = {0};
    if (http_get_text(settings, url, false, &code, eff, sizeof(eff), &body, err, err_sz) != 0) {
        sb_free(&body);
        return -1;
    }

    char tag[128] = {0};
    const char *tag_marker = strstr(eff, "/releases/tag/");
    if (code == 200 && tag_marker) {
        tag_marker += strlen("/releases/tag/");
        size_t i = 0;
        while (tag_marker[i] && tag_marker[i] != '?' && tag_marker[i] != '#' && i + 1 < sizeof(tag)) {
            tag[i] = tag_marker[i];
            i++;
        }
        tag[i] = '\0';
    } else if (code == 200 && body.data) {
        /* Fallback: scan /releases page HTML for first /releases/tag/ link */
        char needle[320];
        snprintf(needle, sizeof(needle), "/%s/%s/releases/tag/", owner, repo);
        const char *hit = strstr(body.data, needle);
        if (hit) {
            hit += strlen(needle);
            size_t i = 0;
            while (hit[i] && hit[i] != '"' && hit[i] != '?' && hit[i] != '<' && i + 1 < sizeof(tag)) {
                tag[i] = hit[i];
                i++;
            }
            tag[i] = '\0';
        }
    }
    sb_free(&body);

    if (!tag[0]) {
        snprintf(err, err_sz, "GitHub API rate-limited and no release tag found via web fallback (HTTP %ld)", code);
        return -1;
    }

    char decoded_tag[128];
    url_decode(tag, decoded_tag, sizeof(decoded_tag));

    snprintf(url, sizeof(url), "https://github.com/%s/%s/releases/expanded_assets/%s", owner, repo, tag);
    strbuf_t abody;
    sb_init(&abody);
    code = 0;
    if (http_get_text(settings, url, false, &code, NULL, 0, &abody, err, err_sz) != 0 || code != 200) {
        if (!*err) snprintf(err, err_sz, "Failed to fetch release assets page (HTTP %ld)", code);
        sb_free(&abody);
        return -1;
    }

    memset(out, 0, sizeof(*out));
    snprintf(out->owner, sizeof(out->owner), "%s", owner);
    snprintf(out->repo, sizeof(out->repo), "%s", repo);
    snprintf(out->full_name, sizeof(out->full_name), "%s/%s", owner, repo);
    snprintf(out->tag_name, sizeof(out->tag_name), "%s", decoded_tag);
    snprintf(out->release_name, sizeof(out->release_name), "%s", decoded_tag);
    snprintf(out->html_url, sizeof(out->html_url), "https://github.com/%s/%s/releases/tag/%s", owner, repo, tag);
    snprintf(out->body, sizeof(out->body), "Loaded via GitHub web fallback (API rate-limited; add a GitHub token in Settings for full API metadata).");
    out->from_html_fallback = true;

    gh_asset_t rars[MAX_ASSETS];
    int rar_count = 0;
    char prefix[384];
    snprintf(prefix, sizeof(prefix), "href=\"/" "%s/%s/releases/download/", owner, repo);
    const char *p = abody.data ? abody.data : "";
    while ((p = strstr(p, prefix)) != NULL) {
        p += 6; /* skip href=" */
        const char *end = strchr(p, '"');
        if (!end) break;
        size_t plen = (size_t)(end - p);
        if (plen > 0 && plen < 900) {
            char relpath[920];
            memcpy(relpath, p, plen);
            relpath[plen] = '\0';
            out->total_assets++;

            const char *slash = strrchr(relpath, '/');
            const char *raw_name = slash ? slash + 1 : relpath;
            char fname[256];
            url_decode(raw_name, fname, sizeof(fname));

            char aurl[1024];
            snprintf(aurl, sizeof(aurl), "https://github.com%s", relpath);
            release_add_asset(out, rars, &rar_count, fname, aurl, 0, NULL);
        }
        p = end + 1;
    }

    sb_free(&abody);
    release_finish_assets(out, rars, rar_count);
    log_msg("INFO", "Fetched %s/%s (%s) via HTML fallback: %d .elf asset(s)", owner, repo, out->tag_name, out->elf_count);
    return 0;
}

int gh_fetch_latest_release(const app_settings_t *settings,
                            const char *owner, const char *repo,
                            gh_release_t *out, char *err, size_t err_sz) {
    err[0] = '\0';
    char url[512];
    snprintf(url, sizeof(url), "https://api.github.com/repos/%s/%s/releases/latest", owner, repo);
#ifndef __PROSPERO__
    const char *mock = getenv("PAYLOAD_UPDATER_TEST_GITHUB");
    if (mock && strncmp(mock, "http://127.0.0.1:", 17) == 0) {
        snprintf(url, sizeof(url), "%.200s/repos/%s/%s/releases/latest", mock, owner, repo);
    }
#endif

    strbuf_t body;
    sb_init(&body);
    long code = 0;
    if (http_get_text(settings, url, true, &code, NULL, 0, &body, err, err_sz) != 0) {
        sb_free(&body);
        return -1;
    }

    if (code == 200 && body.data) {
        json_val_t *root = json_parse(body.data);
        sb_free(&body);
        if (!root || parse_release_json_obj(root, owner, repo, out) != 0) {
            json_free(root);
            snprintf(err, err_sz, "Failed to parse GitHub release JSON");
            return -1;
        }
        json_free(root);
        log_msg("INFO", "Fetched %s/%s (%s) via API: %d .elf asset(s)", owner, repo, out->tag_name, out->elf_count);
        return 0;
    }

    sb_free(&body);

    /* If 404, try /releases?per_page=1 (repos with only prereleases) */
    if (code == 404) {
        snprintf(url, sizeof(url), "https://api.github.com/repos/%s/%s/releases?per_page=3", owner, repo);
        strbuf_t body2;
        sb_init(&body2);
        long code2 = 0;
        if (http_get_text(settings, url, true, &code2, NULL, 0, &body2, err, err_sz) != 0) {
            sb_free(&body2);
            return -1;
        }
        if (code2 == 200 && body2.data) {
            json_val_t *arr = json_parse(body2.data);
            sb_free(&body2);
            if (arr && arr->type == JSON_ARRAY && arr->u.arr.len > 0) {
                const json_val_t *picked = NULL;
                for (size_t i = 0; i < arr->u.arr.len; i++) {
                    if (!json_get_bool(arr->u.arr.items[i], "draft", false)) {
                        picked = arr->u.arr.items[i];
                        break;
                    }
                }
                if (picked && parse_release_json_obj(picked, owner, repo, out) == 0) {
                    json_free(arr);
                    log_msg("INFO", "Fetched %s/%s (%s, prerelease) via API: %d .elf asset(s)",
                            owner, repo, out->tag_name, out->elf_count);
                    return 0;
                }
            }
            json_free(arr);
            snprintf(err, err_sz, "Repository %s/%s has no published releases", owner, repo);
            return -1;
        }
        sb_free(&body2);
        if (code2 == 403 || code2 == 429) {
            return gh_fetch_release_html_fallback(settings, owner, repo, out, err, err_sz);
        }
        snprintf(err, err_sz, "Repository %s/%s not found or has no releases (HTTP %ld)", owner, repo, code2);
        return -1;
    }

    if (code == 403 || code == 429) {
        log_msg("WARN", "GitHub API returned HTTP %ld for %s/%s, falling back to web release page", code, owner, repo);
        return gh_fetch_release_html_fallback(settings, owner, repo, out, err, err_sz);
    }

    snprintf(err, err_sz, "GitHub API error (HTTP %ld) for %s/%s", code, owner, repo);
    return -1;
}

typedef struct {
    FILE *fp;
    app_ctx_t *ctx;
    int64_t written;
} dl_sink_t;

static size_t write_file_cb(void *ptr, size_t size, size_t nmemb, void *userdata) {
    dl_sink_t *sink = (dl_sink_t *)userdata;
    size_t n = fwrite(ptr, size, nmemb, sink->fp);
    sink->written += (int64_t)(n * size);
    if (sink->ctx) {
        sink->ctx->progress.downloaded = sink->written;
    }
    return n;
}

static int progress_cb(void *clientp, curl_off_t dltotal, curl_off_t dlnow,
                       curl_off_t ultotal, curl_off_t ulnow) {
    (void)ultotal; (void)ulnow;
    app_ctx_t *ctx = (app_ctx_t *)clientp;
    if (ctx) {
        ctx->progress.total = (int64_t)dltotal;
        ctx->progress.downloaded = (int64_t)dlnow;
    }
    return 0;
}

int gh_download_elf(app_ctx_t *ctx, const char *download_url,
                    const char *payload_dir, const char *target_filename,
                    int64_t *out_bytes, char *err, size_t err_sz) {
    err[0] = '\0';
    if (!download_url || (strncmp(download_url, "https://", 8) != 0 && strncmp(download_url, "http://", 7) != 0)) {
        snprintf(err, err_sz, "Invalid download URL");
        return -1;
    }

    if (mkdir_p(payload_dir) != 0) {
        snprintf(err, err_sz, "Cannot create payload directory %s: %s", payload_dir, strerror(errno));
        return -1;
    }

    char tmp_path[800], final_path[800];
    snprintf(tmp_path, sizeof(tmp_path), "%s/.%s.tmp", payload_dir, target_filename);
    snprintf(final_path, sizeof(final_path), "%s/%s", payload_dir, target_filename);

    FILE *fp = fopen(tmp_path, "wb");
    if (!fp) {
        snprintf(err, err_sz, "Cannot open %s for writing: %s", tmp_path, strerror(errno));
        return -1;
    }

    if (ctx) {
        ctx->progress.active = true;
        snprintf(ctx->progress.filename, sizeof(ctx->progress.filename), "%s", target_filename);
        ctx->progress.downloaded = 0;
        ctx->progress.total = 0;
        snprintf(ctx->progress.status, sizeof(ctx->progress.status), "Downloading...");
    }

    CURL *curl = curl_easy_init();
    if (!curl) {
        fclose(fp);
        remove(tmp_path);
        if (ctx) ctx->progress.active = false;
        snprintf(err, err_sz, "curl_easy_init failed");
        return -1;
    }

    dl_sink_t sink = { fp, ctx, 0 };
    app_settings_t settings;
    memset(&settings, 0, sizeof(settings));
    if (ctx) {
        state_lock();
        settings = ctx->settings;
        state_unlock();
    }
    CURLcode setup = configure_curl_tls(curl, ctx ? &settings : NULL);
    if (setup != CURLE_OK) {
        snprintf(err, err_sz, "TLS configuration failed: %s", curl_easy_strerror(setup));
        log_msg("ERROR", "%s", err);
        curl_easy_cleanup(curl);
        fclose(fp);
        remove(tmp_path);
        if (ctx) ctx->progress.active = false;
        return -1;
    }
    char *detail = (char *)calloc(1, CURL_ERROR_SIZE);
    if (detail) curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, detail);
    log_url("GitHub download:", download_url);
    curl_easy_setopt(curl, CURLOPT_URL, download_url);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 180L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_file_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &sink);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, progress_cb);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, ctx);

    CURLcode rc = curl_easy_perform(curl);
    long code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
    char curl_detail[CURL_ERROR_SIZE];
    snprintf(curl_detail, sizeof(curl_detail), "%s",
             rc == CURLE_OK ? "" : ((detail && detail[0]) ? detail : curl_easy_strerror(rc)));
    curl_easy_cleanup(curl);
    free(detail);
    int flush_rc = fflush(fp);
    int close_rc = fclose(fp);
    log_msg(rc == CURLE_OK && code == 200 ? "INFO" : "WARN",
            "GitHub download result: HTTP %ld, curl %d, %lld bytes%s%s",
            code, (int)rc, (long long)sink.written, rc == CURLE_OK ? "" : " - ", curl_detail);
    if (rc == CURLE_OK && code == 200 && (flush_rc != 0 || close_rc != 0)) {
        remove(tmp_path);
        if (ctx) ctx->progress.active = false;
        snprintf(err, err_sz, "Failed to save downloaded file to disk");
        return -1;
    }

    if (rc != CURLE_OK || code != 200) {
        remove(tmp_path);
        if (ctx) {
            ctx->progress.active = false;
            snprintf(ctx->progress.status, sizeof(ctx->progress.status), "Failed");
        }
        if (rc != CURLE_OK) {
            snprintf(err, err_sz, "Download failed: %s", curl_detail);
        } else {
            snprintf(err, err_sz, "Download returned HTTP %ld", code);
        }
        return -1;
    }

    /* Validate ELF magic header (ELF) and minimum size */
    struct stat st;
    if (stat(tmp_path, &st) != 0 || st.st_size < 64) {
        remove(tmp_path);
        if (ctx) ctx->progress.active = false;
        snprintf(err, err_sz, "Downloaded file is empty or too small to be an ELF");
        return -1;
    }

    unsigned char magic[4] = {0};
    FILE *chk = fopen(tmp_path, "rb");
    size_t mr = chk ? fread(magic, 1, 4, chk) : 0;
    if (chk) fclose(chk);
    if (mr != 4 || magic[0] != 0x7f || magic[1] != 'E' || magic[2] != 'L' || magic[3] != 'F') {
        remove(tmp_path);
        if (ctx) ctx->progress.active = false;
        snprintf(err, err_sz, "Downloaded file is not a valid ELF binary (bad magic bytes)");
        return -1;
    }

    if (rename(tmp_path, final_path) != 0) {
        snprintf(err, err_sz, "Failed to move %s to %s: %s", tmp_path, final_path, strerror(errno));
        remove(tmp_path);
        if (ctx) ctx->progress.active = false;
        return -1;
    }

    if (out_bytes) *out_bytes = (int64_t)st.st_size;
    if (ctx) {
        ctx->progress.active = false;
        ctx->progress.downloaded = (int64_t)st.st_size;
        ctx->progress.total = (int64_t)st.st_size;
        snprintf(ctx->progress.status, sizeof(ctx->progress.status), "Installed %s", target_filename);
    }
    log_msg("INFO", "Installed ELF %s (%lld bytes)", final_path, (long long)st.st_size);
    return 0;
}

/* Download a file (e.g. a .rar release asset) to an exact path without checking
 * for ELF magic. The caller validates the contents. Partial files are removed. */
int gh_download_file(app_ctx_t *ctx, const char *download_url, const char *dest_path,
                    int64_t max_bytes, int64_t *out_bytes, char *err, size_t err_sz) {
    err[0] = '\0';
    if (!download_url || (strncmp(download_url, "https://", 8) != 0 && strncmp(download_url, "http://", 7) != 0)) {
        snprintf(err, err_sz, "Invalid download URL");
        return -1;
    }
    FILE *fp = fopen(dest_path, "wb");
    if (!fp) {
        snprintf(err, err_sz, "Cannot open %s for writing: %s", dest_path, strerror(errno));
        return -1;
    }
    if (ctx) {
        ctx->progress.active = true;
        ctx->progress.downloaded = 0;
        ctx->progress.total = 0;
        snprintf(ctx->progress.status, sizeof(ctx->progress.status), "Downloading...");
    }
    CURL *curl = curl_easy_init();
    if (!curl) {
        fclose(fp);
        remove(dest_path);
        if (ctx) ctx->progress.active = false;
        snprintf(err, err_sz, "curl_easy_init failed");
        return -1;
    }
    dl_sink_t sink = { fp, ctx, 0 };
    app_settings_t settings;
    memset(&settings, 0, sizeof(settings));
    if (ctx) {
        state_lock();
        settings = ctx->settings;
        state_unlock();
    }
    CURLcode setup = configure_curl_tls(curl, ctx ? &settings : NULL);
    if (setup != CURLE_OK) {
        snprintf(err, err_sz, "TLS configuration failed: %s", curl_easy_strerror(setup));
        curl_easy_cleanup(curl);
        fclose(fp);
        remove(dest_path);
        if (ctx) ctx->progress.active = false;
        return -1;
    }
    char *detail = (char *)calloc(1, CURL_ERROR_SIZE);
    if (detail) curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, detail);
    log_url("GitHub download:", download_url);
    curl_easy_setopt(curl, CURLOPT_URL, download_url);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 600L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_file_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &sink);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, progress_cb);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, ctx);
    if (max_bytes > 0) curl_easy_setopt(curl, CURLOPT_MAXFILESIZE_LARGE, (curl_off_t)max_bytes);

    CURLcode rc = curl_easy_perform(curl);
    long code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
    char curl_detail[CURL_ERROR_SIZE];
    snprintf(curl_detail, sizeof(curl_detail), "%s",
             rc == CURLE_OK ? "" : ((detail && detail[0]) ? detail : curl_easy_strerror(rc)));
    curl_easy_cleanup(curl);
    free(detail);
    int flush_rc = fflush(fp);
    int close_rc = fclose(fp);
    log_msg(rc == CURLE_OK && code == 200 ? "INFO" : "WARN",
            "GitHub download result: HTTP %ld, curl %d, %lld bytes%s%s",
            code, (int)rc, (long long)sink.written, rc == CURLE_OK ? "" : " - ", curl_detail);
    if (rc != CURLE_OK || code != 200 || flush_rc != 0 || close_rc != 0 ||
        (max_bytes > 0 && sink.written > max_bytes)) {
        remove(dest_path);
        if (ctx) {
            ctx->progress.active = false;
            snprintf(ctx->progress.status, sizeof(ctx->progress.status), "Failed");
        }
        if (rc == CURLE_FILESIZE_EXCEEDED || (max_bytes > 0 && sink.written > max_bytes))
            snprintf(err, err_sz, "Download is larger than the %lld MiB limit", (long long)(max_bytes / (1024 * 1024)));
        else if (rc != CURLE_OK)
            snprintf(err, err_sz, "Download failed: %s", curl_detail);
        else if (code != 200)
            snprintf(err, err_sz, "Download returned HTTP %ld", code);
        else
            snprintf(err, err_sz, "Failed to save downloaded file to disk");
        return -1;
    }
    if (out_bytes) *out_bytes = sink.written;
    return 0;
}

/* Fetch an arbitrary http(s) text resource (used for the Community list). */
static int gh_fetch_text_mode(const app_settings_t *settings, const char *url, bool fresh, long *out_http_code,
                             char **out_body, char *err, size_t err_sz);
int gh_fetch_text(const app_settings_t *settings, const char *url, long *out_http_code,
                  char **out_body, char *err, size_t err_sz) {
    return gh_fetch_text_mode(settings, url, false, out_http_code, out_body, err, err_sz);
}

int gh_fetch_text_fresh(const app_settings_t *settings, const char *url, long *out_http_code,
                        char **out_body, char *err, size_t err_sz) {
    return gh_fetch_text_mode(settings, url, true, out_http_code, out_body, err, err_sz);
}

static int gh_fetch_text_mode(const app_settings_t *settings, const char *url, bool fresh, long *out_http_code,
                             char **out_body, char *err, size_t err_sz) {
    strbuf_t body;
    sb_init(&body);
    long code = 0;
    /* Send the saved token only to GitHub hosts, so a custom Community URL never receives it. */
    bool github_host = false;
    const char *scheme = strstr(url, "://");
    if (scheme) {
        const char *host = scheme + 3;
        size_t n = strcspn(host, "/:");
        const char *hosts[] = {"raw.githubusercontent.com", "github.com", "api.github.com"};
        for (size_t i = 0; i < sizeof(hosts) / sizeof(hosts[0]); i++)
            if (strlen(hosts[i]) == n && strncasecmp(host, hosts[i], n) == 0) github_host = true;
    }
    char fresh_url[700];
    snprintf(fresh_url, sizeof(fresh_url), "%s", url);
    if (fresh) {
        size_t n = strlen(fresh_url);
        snprintf(fresh_url + n, sizeof(fresh_url) - n, "%ct=%lld", strchr(url, '?') ? '&' : '?', (long long)time(NULL));
    }
    g_no_cache_headers = fresh;
    int rc = http_get_text_auth(settings, fresh_url, false, github_host, &code, NULL, 0, &body, err, err_sz);
    g_no_cache_headers = false;
    if (out_http_code) *out_http_code = code;
    *out_body = NULL;
    if (rc == 0) {
        *out_body = strdup(body.data ? body.data : "");
        if (!*out_body) {
            snprintf(err, err_sz, "Out of memory");
            rc = -1;
        }
    }
    sb_free(&body);
    return rc;
}

static int http_get_text(const app_settings_t *settings, const char *url,
                         bool is_api, long *out_http_code,
                         char *out_effective_url, size_t eff_sz,
                         strbuf_t *out_body, char *err, size_t err_sz) {
    return http_get_text_auth(settings, url, is_api, false, out_http_code,
                              out_effective_url, eff_sz, out_body, err, err_sz);
}

#define README_MAX_BYTES (128 * 1024)

static void mock_github_base(char *out, size_t sz) {
    (void)sz;
    out[0] = '\0';
#ifndef __PROSPERO__
    const char *mock = getenv("PAYLOAD_UPDATER_TEST_GITHUB");
    if (mock && strncmp(mock, "http://127.0.0.1:", 17) == 0)
        snprintf(out, sz, "%s", mock);
#endif
}

int gh_fetch_readme(const app_settings_t *settings, const char *owner, const char *repo,
                    char **out_body, bool *out_truncated, bool *out_html, long *out_http_code, char *err, size_t err_sz) {
    char base[256];
    mock_github_base(base, sizeof(base));
    char urls[4][600];
    bool api[4] = {true, false, false, false};
    if (base[0]) {
        snprintf(urls[0], sizeof(urls[0]), "%s/repos/%s/%s/readme", base, owner, repo);
        snprintf(urls[1], sizeof(urls[1]), "%s/raw/%s/%s/HEAD/README.md", base, owner, repo);
        snprintf(urls[2], sizeof(urls[2]), "%s/raw/%s/%s/main/README.md", base, owner, repo);
        snprintf(urls[3], sizeof(urls[3]), "%s/raw/%s/%s/master/README.md", base, owner, repo);
    } else {
        snprintf(urls[0], sizeof(urls[0]), "https://api.github.com/repos/%s/%s/readme", owner, repo);
        snprintf(urls[1], sizeof(urls[1]), "https://raw.githubusercontent.com/%s/%s/HEAD/README.md", owner, repo);
        snprintf(urls[2], sizeof(urls[2]), "https://raw.githubusercontent.com/%s/%s/main/README.md", owner, repo);
        snprintf(urls[3], sizeof(urls[3]), "https://raw.githubusercontent.com/%s/%s/master/README.md", owner, repo);
    }

    *out_body = NULL;
    if (out_truncated) *out_truncated = false;
    if (out_html) *out_html = false;
    long last_code = 0;
    for (int i = 0; i < 4; i++) {
        strbuf_t body;
        sb_init(&body);
        long code = 0;
        char local_err[256] = {0};
        /* API request sends the saved token and asks for GitHub-rendered HTML. */
        int rc = http_get_text_auth(settings, urls[i], api[i], false, &code, NULL, 0, &body, local_err, sizeof(local_err));
        if (rc == 0 && code == 200) {
            size_t len = body.len;
            if (len > README_MAX_BYTES) {
                len = README_MAX_BYTES;
                while (len > 0 && ((unsigned char)body.data[len] & 0xc0) == 0x80) len--;
                if (api[i]) {
                    size_t cut = len;
                    while (cut > 0 && body.data[cut - 1] != '>') cut--;
                    if (cut > 0) len = cut;
                }
                if (out_truncated) *out_truncated = true;
            }
            *out_body = (char *)calloc(1, len + 1);
            if (!*out_body) {
                sb_free(&body);
                snprintf(err, err_sz, "Out of memory");
                return -1;
            }
            if (body.data) memcpy(*out_body, body.data, len);
            sb_free(&body);
            if (out_html) *out_html = api[i];
            if (out_http_code) *out_http_code = 200;
            return 0;
        }
        sb_free(&body);
        if (rc != 0) {
            snprintf(err, err_sz, "%s", local_err[0] ? local_err : "Could not reach GitHub");
            if (out_http_code) *out_http_code = code;
            return -1;
        }
        last_code = code;
        /* 404 continues to the next location. Rate limits also fall back to raw URLs. */
    }
    if (out_http_code) *out_http_code = last_code;
    snprintf(err, err_sz, "No README found for %s/%s (HTTP %ld)", owner, repo, last_code);
    return 1;
}

static bool is_valid_tag(const char *tag) {
    if (!tag || !*tag || strlen(tag) >= 120) return false;
    if (strstr(tag, "..") != NULL) return false;
    for (const char *c = tag; *c; c++) {
        unsigned char u = (unsigned char)*c;
        if (u <= ' ' || u >= 0x7f || *c == '?' || *c == '#' || *c == '/' || *c == '\\' || *c == '"' || *c == '\'')
            return false;
    }
    return true;
}

typedef struct {
    char location[512];
} loc_hdr_t;

static size_t capture_location_hdr(char *buffer, size_t size, size_t nitems, void *userdata) {
    size_t total = size * nitems;
    loc_hdr_t *lh = (loc_hdr_t *)userdata;
    if (!lh || lh->location[0]) return total;
    if (total > 9 && strncasecmp(buffer, "Location:", 9) == 0) {
        size_t i = 9;
        while (i < total && (buffer[i] == ' ' || buffer[i] == '\t')) i++;
        size_t out = 0;
        while (i < total && buffer[i] != '\r' && buffer[i] != '\n' && out + 1 < sizeof(lh->location)) {
            lh->location[out++] = buffer[i++];
        }
        lh->location[out] = '\0';
    }
    return total;
}

static bool extract_tag_from_url(const char *url, char *out_tag, size_t out_sz) {
    const char *m = strstr(url, "/releases/tag/");
    if (!m) return false;
    m += strlen("/releases/tag/");
    char raw[128];
    size_t i = 0;
    while (m[i] && m[i] != '?' && m[i] != '#' && m[i] != '/' && m[i] != '"' && m[i] != '\'' &&
           m[i] != '<' && (unsigned char)m[i] > ' ' && i + 1 < sizeof(raw)) {
        raw[i] = m[i];
        i++;
    }
    raw[i] = '\0';
    if (!raw[0]) return false;
    url_decode(raw, out_tag, out_sz);
    return out_tag[0] != '\0';
}

/* Zero-API-quota latest tag resolver using HEAD /releases/latest redirect (with /releases HTML fallback). */
int gh_fetch_latest_tag_lightweight(const app_settings_t *settings,
                                    const char *owner, const char *repo,
                                    char *out_tag, size_t out_sz,
                                    char *err, size_t err_sz) {
    if (out_tag && out_sz) out_tag[0] = '\0';
    if (err && err_sz) err[0] = '\0';

    char base[256];
    mock_github_base(base, sizeof(base));
    char url[600];
    if (base[0]) snprintf(url, sizeof(url), "%s/web/%s/%s/releases/latest", base, owner, repo);
    else snprintf(url, sizeof(url), "https://github.com/%s/%s/releases/latest", owner, repo);

    CURL *curl = curl_easy_init();
    if (!curl) {
        if (err && err_sz) snprintf(err, err_sz, "curl_easy_init failed");
        return -1;
    }

    loc_hdr_t lh;
    memset(&lh, 0, sizeof(lh));
    struct curl_slist *hdrs = curl_slist_append(NULL, "Accept: text/html,application/xhtml+xml");

    configure_curl_tls(curl, settings);
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_NOBODY, 1L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hdrs);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "slop-elf-updater/" APP_VERSION);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 6L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, capture_location_hdr);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &lh);

    CURLcode res = curl_easy_perform(curl);
    long code = 0;
    if (res == CURLE_OK) curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
    curl_slist_free_all(hdrs);
    curl_easy_cleanup(curl);

    if (res == CURLE_OK && (code == 301 || code == 302 || code == 303 || code == 307 || code == 308) &&
        lh.location[0] && extract_tag_from_url(lh.location, out_tag, out_sz)) {
        return 0;
    }

    /* Fallback: GET /releases HTML page (still zero api.github.com quota) for prerelease-only repos */
    if (base[0]) snprintf(url, sizeof(url), "%s/web/%s/%s/releases", base, owner, repo);
    else snprintf(url, sizeof(url), "https://github.com/%s/%s/releases", owner, repo);

    strbuf_t body;
    sb_init(&body);
    long code2 = 0;
    char lerr[256] = {0};
    int rc = http_get_text(settings, url, false, &code2, NULL, 0, &body, lerr, sizeof(lerr));
    if (rc == 0 && code2 == 200 && body.data) {
        char needle[320];
        snprintf(needle, sizeof(needle), "/%s/%s/releases/tag/", owner, repo);
        const char *hit = strstr(body.data, needle);
        if (hit && extract_tag_from_url(hit, out_tag, out_sz)) {
            sb_free(&body);
            return 0;
        }
    }
    sb_free(&body);
    if (err && err_sz) snprintf(err, err_sz, "%s", lerr[0] ? lerr : "No release tag found");
    return -1;
}

int gh_fetch_releases_list(const app_settings_t *settings,
                           const char *owner, const char *repo, int limit,
                           gh_release_summary_t *out, int *out_count,
                           char *err, size_t err_sz) {
    if (out_count) *out_count = 0;
    if (err && err_sz) err[0] = '\0';
    if (limit < 1) limit = 5;
    if (limit > MAX_RELEASES_LIST) limit = MAX_RELEASES_LIST;

    char base[256];
    mock_github_base(base, sizeof(base));
    char url[600];
    if (base[0]) snprintf(url, sizeof(url), "%s/repos/%s/%s/releases?per_page=%d", base, owner, repo, limit);
    else snprintf(url, sizeof(url), "https://api.github.com/repos/%s/%s/releases?per_page=%d", owner, repo, limit);

    strbuf_t body;
    sb_init(&body);
    long code = 0;
    if (http_get_text(settings, url, true, &code, NULL, 0, &body, err, err_sz) != 0) {
        sb_free(&body);
        return -1;
    }

    if (code == 200 && body.data) {
        json_val_t *arr = json_parse(body.data);
        sb_free(&body);
        if (!arr || arr->type != JSON_ARRAY) {
            json_free(arr);
            if (err && err_sz) snprintf(err, err_sz, "Invalid releases JSON");
            return -1;
        }
        int n = 0;
        for (size_t i = 0; i < arr->u.arr.len && n < limit; i++) {
            const json_val_t *item = arr->u.arr.items[i];
            if (!item || item->type != JSON_OBJECT) continue;
            if (json_get_bool(item, "draft", false)) continue;
            const char *tag = json_get_str(item, "tag_name", "");
            if (!tag[0]) continue;
            gh_release_summary_t *dst = &out[n++];
            memset(dst, 0, sizeof(*dst));
            snprintf(dst->tag_name, sizeof(dst->tag_name), "%s", tag);
            const char *rname = json_get_str(item, "name", "");
            snprintf(dst->name, sizeof(dst->name), "%s", rname[0] ? rname : tag);
            snprintf(dst->published_at, sizeof(dst->published_at), "%s", json_get_str(item, "published_at", ""));
            snprintf(dst->html_url, sizeof(dst->html_url), "%s", json_get_str(item, "html_url", ""));
            dst->prerelease = json_get_bool(item, "prerelease", false);
        }
        json_free(arr);
        if (out_count) *out_count = n;
        return 0;
    }
    sb_free(&body);

    /* Fallback to /releases HTML if rate-limited */
    if (code == 403 || code == 429) {
        if (base[0]) snprintf(url, sizeof(url), "%s/web/%s/%s/releases", base, owner, repo);
        else snprintf(url, sizeof(url), "https://github.com/%s/%s/releases", owner, repo);
        strbuf_t hbody;
        sb_init(&hbody);
        long code2 = 0;
        if (http_get_text(settings, url, false, &code2, NULL, 0, &hbody, err, err_sz) == 0 && code2 == 200 && hbody.data) {
            char needle[320];
            snprintf(needle, sizeof(needle), "/%s/%s/releases/tag/", owner, repo);
            const char *p = hbody.data;
            int n = 0;
            while ((p = strstr(p, needle)) != NULL && n < limit) {
                char tag[128] = {0};
                if (extract_tag_from_url(p, tag, sizeof(tag))) {
                    bool dup = false;
                    for (int k = 0; k < n; k++) {
                        if (strcmp(out[k].tag_name, tag) == 0) { dup = true; break; }
                    }
                    if (!dup) {
                        gh_release_summary_t *dst = &out[n++];
                        memset(dst, 0, sizeof(*dst));
                        snprintf(dst->tag_name, sizeof(dst->tag_name), "%s", tag);
                        snprintf(dst->name, sizeof(dst->name), "%s", tag);
                        snprintf(dst->html_url, sizeof(dst->html_url), "https://github.com/%s/%s/releases/tag/%s", owner, repo, tag);
                    }
                }
                p += strlen(needle);
            }
            sb_free(&hbody);
            if (out_count) *out_count = n;
            return 0;
        }
        sb_free(&hbody);
    }

    if (err && err_sz && !err[0]) snprintf(err, err_sz, "GitHub API error (HTTP %ld) listing releases", code);
    return -1;
}

int gh_fetch_release_by_tag(const app_settings_t *settings,
                            const char *owner, const char *repo,
                            const char *tag,
                            gh_release_t *out, char *err, size_t err_sz) {
    if (err && err_sz) err[0] = '\0';
    if (!is_valid_tag(tag)) {
        if (err && err_sz) snprintf(err, err_sz, "Invalid release tag");
        return -1;
    }

    char base[256];
    mock_github_base(base, sizeof(base));
    char url[600];
    if (base[0]) snprintf(url, sizeof(url), "%s/repos/%s/%s/releases/tags/%s", base, owner, repo, tag);
    else snprintf(url, sizeof(url), "https://api.github.com/repos/%s/%s/releases/tags/%s", owner, repo, tag);

    strbuf_t body;
    sb_init(&body);
    long code = 0;
    if (http_get_text(settings, url, true, &code, NULL, 0, &body, err, err_sz) != 0) {
        sb_free(&body);
        return -1;
    }
    if (code == 200 && body.data) {
        json_val_t *root = json_parse(body.data);
        sb_free(&body);
        if (!root || parse_release_json_obj(root, owner, repo, out) != 0) {
            json_free(root);
            if (err && err_sz) snprintf(err, err_sz, "Failed to parse GitHub release JSON");
            return -1;
        }
        json_free(root);
        log_msg("INFO", "Fetched %s/%s tag %s via API: %d .elf asset(s)", owner, repo, out->tag_name, out->elf_count);
        return 0;
    }
    sb_free(&body);

    if (code == 403 || code == 429) {
        if (base[0]) snprintf(url, sizeof(url), "%s/web/%s/%s/releases/expanded_assets/%s", base, owner, repo, tag);
        else snprintf(url, sizeof(url), "https://github.com/%s/%s/releases/expanded_assets/%s", owner, repo, tag);
        strbuf_t abody;
        sb_init(&abody);
        long code2 = 0;
        if (http_get_text(settings, url, false, &code2, NULL, 0, &abody, err, err_sz) == 0 && code2 == 200) {
            memset(out, 0, sizeof(*out));
            snprintf(out->owner, sizeof(out->owner), "%s", owner);
            snprintf(out->repo, sizeof(out->repo), "%s", repo);
            snprintf(out->full_name, sizeof(out->full_name), "%s/%s", owner, repo);
            snprintf(out->tag_name, sizeof(out->tag_name), "%s", tag);
            snprintf(out->release_name, sizeof(out->release_name), "%s", tag);
            snprintf(out->html_url, sizeof(out->html_url), "https://github.com/%s/%s/releases/tag/%s", owner, repo, tag);
            snprintf(out->body, sizeof(out->body), "Loaded via GitHub web fallback (API rate-limited).");
            out->from_html_fallback = true;
            gh_asset_t rars[MAX_ASSETS];
            int rar_count = 0;
            char prefix[384];
            snprintf(prefix, sizeof(prefix), "href=\"/%s/%s/releases/download/", owner, repo);
            const char *p = abody.data ? abody.data : "";
            while ((p = strstr(p, prefix)) != NULL) {
                p += 6;
                const char *end = strchr(p, '"');
                if (!end) break;
                size_t plen = (size_t)(end - p);
                if (plen > 0 && plen < 900) {
                    char relpath[920];
                    memcpy(relpath, p, plen);
                    relpath[plen] = '\0';
                    out->total_assets++;
                    const char *slash = strrchr(relpath, '/');
                    char fname[256];
                    url_decode(slash ? slash + 1 : relpath, fname, sizeof(fname));
                    char aurl[1024];
                    snprintf(aurl, sizeof(aurl), "https://github.com%s", relpath);
                    release_add_asset(out, rars, &rar_count, fname, aurl, 0, NULL);
                }
                p = end + 1;
            }
            sb_free(&abody);
            release_finish_assets(out, rars, rar_count);
            return 0;
        }
        sb_free(&abody);
    }

    if (err && err_sz && !err[0]) snprintf(err, err_sz, "Release '%s' not found for %s/%s (HTTP %ld)", tag, owner, repo, code);
    return -1;
}
