/* Self-update and README viewer. Included by server.c. */

#define SELF_UPDATE_REPO "DatLinuxGuy/slop-elf-updater"
#define SELF_UPDATE_ASSET "slop-elf-updater.elf"

static volatile int g_restart_pending = 0;
static char g_restart_path[1200];
static int g_restart_port = 9021;

static const gh_asset_t *self_update_asset(const gh_release_t *rel) {
    for (int i = 0; i < rel->elf_count; i++)
        if (strcasecmp(rel->elves[i].name, SELF_UPDATE_ASSET) == 0) return &rel->elves[i];
    return NULL;
}

static bool version_is_newer(const char *latest, const char *current) {
    char a[128], b[128];
    disk_version(latest, a, sizeof(a));
    disk_version(current, b, sizeof(b));
    if (!a[0] || !b[0]) return false;
    return disk_compare_versions(a, b) > 0;
}

static void handle_api_self_update_check(int fd, app_ctx_t *ctx) {
    app_settings_t settings;
    state_lock();
    settings = ctx->settings;
    state_unlock();

    gh_release_t *rel = (gh_release_t *)calloc(1, sizeof(*rel));
    if (!rel) {
        send_json_error(fd, 500, "Internal Server Error", "Out of memory");
        return;
    }
    char err[512] = {0};
    if (gh_fetch_latest_release(&settings, "DatLinuxGuy", "slop-elf-updater", rel, err, sizeof(err)) != 0) {
        free(rel);
        send_json_error(fd, 502, "Bad Gateway", err[0] ? err : "Could not check for a Slop ELF Updater release");
        return;
    }
    const gh_asset_t *asset = self_update_asset(rel);
    bool newer = version_is_newer(rel->tag_name, APP_VERSION);

    strbuf_t sb;
    sb_init(&sb);
    sb_puts(&sb, "{\"ok\":true");
    kv(&sb, "current_version", APP_VERSION);
    kv(&sb, "latest_version", rel->tag_name);
    sb_printf(&sb, ",\"update_available\":%s", newer && asset ? "true" : "false");
    kv(&sb, "asset_name", asset ? asset->name : "");
    kv(&sb, "download_url", asset ? asset->download_url : "");
    sb_printf(&sb, ",\"size\":%lld", (long long)(asset ? asset->size : 0));
    char release_url[800];
    if (rel->html_url[0]) snprintf(release_url, sizeof(release_url), "%s", rel->html_url);
    else snprintf(release_url, sizeof(release_url), "https://github.com/%s/releases/tag/%s", SELF_UPDATE_REPO, rel->tag_name);
    kv(&sb, "release_url", release_url);
    kv(&sb, "notes", rel->body);
    kv(&sb, "repo", SELF_UPDATE_REPO);
    if (newer && !asset)
        kv(&sb, "warning", "The latest release does not include slop-elf-updater.elf");
    sb_puts(&sb, "}");
    send_json(fd, 200, "OK", &sb);
    sb_free(&sb);
    free(rel);
}

static bool elfldr_reachable(int port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return false;
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    struct timeval tv = {2, 0};
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    bool ok = connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0;
    close(fd);
    return ok;
}

static void *self_update_restart_thread(void *arg) {
    usleep(700000);
    log_msg("INFO", "Self-update: stopping the web server to free the web port");
    server_stop(arg);
    app_ctx_t *ctx = (app_ctx_t *)arg;
    for (int i = 0; i < 100 && ctx->listen_fd >= 0; i++) usleep(50000);
    char err[512] = {0};
    if (send_elf_to_elfldr(g_restart_path, g_restart_port, err, sizeof(err)) != 0) {
        log_msg("ERROR", "Self-update: could not start the new version: %s", err);
        g_restart_pending = 0;
        return NULL;
    }
    log_msg("INFO", "Self-update: sent %s to elfldr; exiting", g_restart_path);
    usleep(300000);
    _exit(0);
    return NULL;
}

static void handle_api_self_update_apply(int fd, app_ctx_t *ctx, const char *body) {
    bool restart = false;
    if (body && *body) {
        json_val_t *req = json_parse(body);
        if (req) restart = json_get_bool(req, "restart", false);
        json_free(req);
    }

    app_settings_t settings;
    state_lock();
    settings = ctx->settings;
    state_unlock();

    gh_release_t *rel = (gh_release_t *)calloc(1, sizeof(*rel));
    if (!rel) {
        send_json_error(fd, 500, "Internal Server Error", "Out of memory");
        return;
    }
    char err[512] = {0};
    if (gh_fetch_latest_release(&settings, "DatLinuxGuy", "slop-elf-updater", rel, err, sizeof(err)) != 0) {
        free(rel);
        send_json_error(fd, 502, "Bad Gateway", err[0] ? err : "Could not check for a Slop ELF Updater release");
        return;
    }
    const gh_asset_t *asset = self_update_asset(rel);
    if (!asset) {
        free(rel);
        send_json_error(fd, 404, "Not Found", "The latest release does not include slop-elf-updater.elf");
        return;
    }
    if (!version_is_newer(rel->tag_name, APP_VERSION)) {
        free(rel);
        send_json_error(fd, 409, "Conflict", "Slop ELF Updater is already up to date");
        return;
    }

    if (restart && !elfldr_reachable(settings.elfldr_port)) {
        free(rel);
        send_json_error(fd, 503, "Service Unavailable",
                        "elfldr is not reachable, so the new version cannot be started automatically. Use Download Only.");
        return;
    }

    pthread_mutex_lock(&g_files_mu);
    char dir[512];
    snprintf(dir, sizeof(dir), "%s", settings.payload_dir);
    disk_list_t *list = disk_scan(dir);
    char relpath[DISK_PATH_LEN] = {0};
    bool created = false;
    int prep = disk_prepare_destination(dir, list, SELF_UPDATE_ASSET, SELF_UPDATE_ASSET,
                                        SELF_UPDATE_REPO, true, relpath, sizeof(relpath), &created);
    disk_free(list);
    if (prep != 0) {
        pthread_mutex_unlock(&g_files_mu);
        free(rel);
        send_json_error(fd, 500, "Internal Server Error", "Could not choose a folder for the new version");
        return;
    }

    char parent[1400], full[1400];
    disk_full(dir, relpath, full, sizeof(full));
    const char *slash = strrchr(full, '/');
    if (slash) snprintf(parent, sizeof(parent), "%.*s", (int)(slash - full), full);
    else snprintf(parent, sizeof(parent), "%s", dir);

    int64_t bytes = 0;
    int dl = gh_download_elf(ctx, asset->download_url, parent, disk_base(relpath), &bytes, err, sizeof(err));
    if (dl == 0) disk_write_metadata(dir, relpath, rel->tag_name, SELF_UPDATE_REPO);
    pthread_mutex_unlock(&g_files_mu);

    if (dl != 0) {
        free(rel);
        send_json_error(fd, 502, "Bad Gateway", err[0] ? err : "Download failed");
        return;
    }

    strbuf_t sb;
    sb_init(&sb);
    sb_puts(&sb, "{\"ok\":true");
    kv(&sb, "version", rel->tag_name);
    kv(&sb, "file", relpath);
    kv(&sb, "path", full);
    sb_printf(&sb, ",\"bytes\":%lld", (long long)bytes);
    sb_printf(&sb, ",\"restart\":%s", restart ? "true" : "false");
    sb_puts(&sb, "}");
    send_json(fd, 200, "OK", &sb);
    sb_free(&sb);
    log_msg("INFO", "Self-update: saved %s (%s)", full, rel->tag_name);
    free(rel);

    if (restart) {
        snprintf(g_restart_path, sizeof(g_restart_path), "%.*s", (int)sizeof(g_restart_path) - 1, full);
        g_restart_port = settings.elfldr_port;
        g_restart_pending = 1;
        pthread_t th;
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        if (pthread_create(&th, &attr, self_update_restart_thread, ctx) != 0) {
            g_restart_pending = 0;
            log_msg("ERROR", "Self-update: could not start restart thread");
        }
        pthread_attr_destroy(&attr);
    }
}

static void handle_api_github_readme(int fd, app_ctx_t *ctx, const char *query) {
    char input[512] = {0};
    if (!get_query_param(query, "url", input, sizeof(input)) &&
        !get_query_param(query, "repo", input, sizeof(input))) {
        send_json_error(fd, 400, "Bad Request", "Missing url parameter");
        return;
    }
    char owner[128], repo[128];
    if (!parse_github_repo(input, owner, sizeof(owner), repo, sizeof(repo))) {
        send_json_error(fd, 400, "Bad Request", "Invalid GitHub repo URL");
        return;
    }
    app_settings_t settings;
    state_lock();
    settings = ctx->settings;
    state_unlock();

    char *text = NULL;
    bool truncated = false;
    long code = 0;
    char err[256] = {0};
    bool html = false;
    int rc = gh_fetch_readme(&settings, owner, repo, &text, &truncated, &html, &code, err, sizeof(err));
    strbuf_t sb;
    sb_init(&sb);
    if (rc != 0) {
        sb_puts(&sb, "{\"ok\":true,\"found\":false");
        kv(&sb, "repo", input);
        kv(&sb, "error", err);
        sb_puts(&sb, "}");
        /* Still 200 so the UI can show a friendly empty state. */
        send_json(fd, 200, "OK", &sb);
        sb_free(&sb);
        free(text);
        return;
    }
    char full[260];
    snprintf(full, sizeof(full), "%s/%s", owner, repo);
    sb_puts(&sb, "{\"ok\":true,\"found\":true");
    kv(&sb, "repo", full);
    sb_printf(&sb, ",\"truncated\":%s", truncated ? "true" : "false");
    kv(&sb, "format", html ? "html" : "markdown");
    kv(&sb, html ? "html" : "markdown", text ? text : "");
    if (html) kv(&sb, "markdown", "");
    kv(&sb, "default_branch", "HEAD");
    char base_raw[400], base_blob[400];
    snprintf(base_raw, sizeof(base_raw), "https://raw.githubusercontent.com/%s/HEAD/", full);
    snprintf(base_blob, sizeof(base_blob), "https://github.com/%s/blob/HEAD/", full);
    kv(&sb, "base_raw_url", base_raw);
    kv(&sb, "base_blob_url", base_blob);
    char link[400];
    snprintf(link, sizeof(link), "https://github.com/%s", full);
    kv(&sb, "github_url", link);
    sb_puts(&sb, "}");
    send_json(fd, 200, "OK", &sb);
    sb_free(&sb);
    free(text);
}
