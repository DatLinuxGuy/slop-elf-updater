/* Community list & zero-quota version cache: included by server.c. */

#define MAX_COMMUNITY_ENTRIES 200
#define VER_CACHE_TTL_SEC 600

typedef struct {
    char repo[260];
    char name[128];
    char author[128];
    char description[512];
    char category[64];
    char firmware[64];
} community_entry_t;

typedef struct {
    char repo[260];
    char tag[128];
    time_t fetched_at;
} ver_cache_entry_t;

static pthread_mutex_t g_ver_cache_mu = PTHREAD_MUTEX_INITIALIZER;
static ver_cache_entry_t g_ver_cache[MAX_COMMUNITY_ENTRIES];
static int g_ver_cache_count = 0;

static bool ver_cache_get(const char *repo, char *out_tag, size_t out_sz, bool allow_expired) {
    time_t now = time(NULL);
    bool found = false;
    pthread_mutex_lock(&g_ver_cache_mu);
    for (int i = 0; i < g_ver_cache_count; i++) {
        if (strcasecmp(g_ver_cache[i].repo, repo) == 0) {
            if (allow_expired || (now - g_ver_cache[i].fetched_at) < VER_CACHE_TTL_SEC) {
                snprintf(out_tag, out_sz, "%s", g_ver_cache[i].tag);
                found = true;
            }
            break;
        }
    }
    pthread_mutex_unlock(&g_ver_cache_mu);
    return found;
}

static void ver_cache_put(const char *repo, const char *tag) {
    time_t now = time(NULL);
    pthread_mutex_lock(&g_ver_cache_mu);
    for (int i = 0; i < g_ver_cache_count; i++) {
        if (strcasecmp(g_ver_cache[i].repo, repo) == 0) {
            snprintf(g_ver_cache[i].tag, sizeof(g_ver_cache[i].tag), "%s", tag ? tag : "");
            g_ver_cache[i].fetched_at = now;
            pthread_mutex_unlock(&g_ver_cache_mu);
            return;
        }
    }
    int idx = g_ver_cache_count < MAX_COMMUNITY_ENTRIES ? g_ver_cache_count++ : (MAX_COMMUNITY_ENTRIES - 1);
    snprintf(g_ver_cache[idx].repo, sizeof(g_ver_cache[idx].repo), "%s", repo);
    snprintf(g_ver_cache[idx].tag, sizeof(g_ver_cache[idx].tag), "%s", tag ? tag : "");
    g_ver_cache[idx].fetched_at = now;
    pthread_mutex_unlock(&g_ver_cache_mu);
}

static const char *community_url_locked(const app_ctx_t *ctx) {
    return ctx->settings.community_url[0] ? ctx->settings.community_url : DEFAULT_COMMUNITY_URL;
}

static bool community_url_valid(const char *url) {
    if (!url || strlen(url) >= 512) return false;
    if (strncasecmp(url, "https://", 8) != 0 && strncasecmp(url, "http://", 7) != 0) return false;
    for (const char *p = url; *p; p++)
        if ((unsigned char)*p <= ' ' || *p == '"' || *p == '<' || *p == '>') return false;
    return true;
}

static void copy_community_field(char *out, size_t sz, const char *value) {
    snprintf(out, sz, "%s", value ? value : "");
    for (char *p = out; *p; p++)
        if ((unsigned char)*p < ' ') *p = ' ';
}

static int cmp_community_entry(const void *a, const void *b) {
    const community_entry_t *ea = (const community_entry_t *)a;
    const community_entry_t *eb = (const community_entry_t *)b;
    int c = strcasecmp(ea->name, eb->name);
    if (c != 0) return c;
    return strcasecmp(ea->repo, eb->repo);
}

/* Parses, sorts alphabetically by name, and appends validated entries.
 * Returns the number appended, or -1 if the document is invalid. */
static int append_community_entries(strbuf_t *sb, const char *json, app_ctx_t *ctx, int *count) {
    json_val_t *root = json_parse(json);
    if (!root) return -1;
    const json_val_t *arr = NULL;
    if (root->type == JSON_ARRAY) arr = root;
    else if (root->type == JSON_OBJECT) {
        arr = json_obj_get(root, "repos");
        if (!arr) arr = json_obj_get(root, "community");
    }
    if (!arr || arr->type != JSON_ARRAY) {
        json_free(root);
        return -1;
    }

    community_entry_t *items = (community_entry_t *)calloc(MAX_COMMUNITY_ENTRIES, sizeof(*items));
    if (!items) {
        json_free(root);
        return -1;
    }

    int n = 0;
    for (size_t i = 0; i < arr->u.arr.len && n < MAX_COMMUNITY_ENTRIES; i++) {
        const json_val_t *item = arr->u.arr.items[i];
        if (!item || item->type != JSON_OBJECT) continue;
        const char *repo_in = json_get_str(item, "repo", "");
        if (!repo_in[0]) repo_in = json_get_str(item, "url", "");
        char owner[128], repo[128];
        if (!parse_github_repo(repo_in, owner, sizeof(owner), repo, sizeof(repo))) continue;

        community_entry_t *dst = &items[n++];
        snprintf(dst->repo, sizeof(dst->repo), "%s/%s", owner, repo);
        copy_community_field(dst->name, sizeof(dst->name), json_get_str(item, "name", ""));
        copy_community_field(dst->author, sizeof(dst->author), json_get_str(item, "author", owner));
        copy_community_field(dst->description, sizeof(dst->description), json_get_str(item, "description", ""));
        copy_community_field(dst->category, sizeof(dst->category), json_get_str(item, "category", ""));
        copy_community_field(dst->firmware, sizeof(dst->firmware), json_get_str(item, "firmware", ""));
        if (!dst->name[0]) snprintf(dst->name, sizeof(dst->name), "%s", repo);
        if (!dst->author[0]) snprintf(dst->author, sizeof(dst->author), "%s", owner);
    }
    json_free(root);

    if (n > 1) qsort(items, (size_t)n, sizeof(*items), cmp_community_entry);

    for (int i = 0; i < n; i++) {
        bool saved = false;
        bool favorite = false;
        state_lock();
        for (int r = 0; r < ctx->repo_count; r++)
            if (strcasecmp(ctx->repos[r].full_name, items[i].repo) == 0) saved = true;
        favorite = state_is_favorite_locked(ctx, items[i].repo);
        state_unlock();

        char cached_ver[128] = {0};
        ver_cache_get(items[i].repo, cached_ver, sizeof(cached_ver), false);

        if ((*count)++) sb_puts(sb, ",");
        sb_puts(sb, "{\"repo\":");
        sb_append_json_str(sb, items[i].repo);
        kv(sb, "name", items[i].name);
        kv(sb, "author", items[i].author);
        kv(sb, "description", items[i].description);
        kv(sb, "category", items[i].category);
        kv(sb, "firmware", items[i].firmware);
        kv(sb, "latest_version", cached_ver);
        sb_printf(sb, ",\"saved\":%s,\"favorite\":%s}",
                  saved ? "true" : "false", favorite ? "true" : "false");
    }
    free(items);
    return n;
}

static void handle_api_community(int fd, app_ctx_t *ctx) {
    app_settings_t settings;
    char url[512];
    state_lock();
    settings = ctx->settings;
    snprintf(url, sizeof(url), "%s", community_url_locked(ctx));
    state_unlock();

    const char *test = getenv("PAYLOAD_UPDATER_TEST_COMMUNITY");
    if (test && *test && !settings.community_url[0]) snprintf(url, sizeof(url), "%s", test);

    char *body = NULL;
    char err[256] = {0};
    char warning[512] = {0};
    long code = 0;
    bool remote_ok = false;
    strbuf_t entries;
    sb_init(&entries);
    int count = 0;

    if (gh_fetch_text_fresh(&settings, url, &code, &body, err, sizeof(err)) == 0 && code == 200 && body) {
        if (append_community_entries(&entries, body, ctx, &count) >= 0) remote_ok = true;
        else snprintf(warning, sizeof(warning), "The Community list at the configured URL is not valid JSON. Showing the built-in list.");
    } else if (code == 404) {
        snprintf(warning, sizeof(warning), "The Community list is not published yet (HTTP 404). Showing the built-in list.");
    } else if (code > 0) {
        snprintf(warning, sizeof(warning), "Could not load the Community list (HTTP %ld). Showing the built-in list.", code);
    } else {
        snprintf(warning, sizeof(warning), "Could not load the Community list%s%s. Showing the built-in list.",
                 err[0] ? ": " : "", err);
    }
    free(body);

    const char *source = "remote";
    if (!remote_ok) {
        source = "bundled";
        count = 0;
        sb_free(&entries);
        sb_init(&entries);
        append_community_entries(&entries, (const char *)EMBEDDED_COMMUNITY_JSON, ctx, &count);
    }

    strbuf_t sb;
    sb_init(&sb);
    sb_puts(&sb, "{\"ok\":true");
    kv(&sb, "source", source);
    kv(&sb, "url", url);
    kv(&sb, "default_url", DEFAULT_COMMUNITY_URL);
    kv(&sb, "warning", warning);
    sb_printf(&sb, ",\"custom_url\":%s", settings.community_url[0] ? "true" : "false");
    sb_puts(&sb, ",\"repos\":[");
    if (entries.data) sb_append(&sb, entries.data, entries.len);
    sb_puts(&sb, "]}");
    send_json(fd, 200, "OK", &sb);
    sb_free(&sb);
    sb_free(&entries);
}

static void handle_api_community_versions(int fd, app_ctx_t *ctx, const char *query) {
    char repos_param[4096] = {0};
    char refresh_param[16] = {0};
    bool refresh = get_query_param(query, "refresh", refresh_param, sizeof(refresh_param)) &&
                   strcmp(refresh_param, "1") == 0;
    get_query_param(query, "repos", repos_param, sizeof(repos_param));

    app_settings_t settings;
    state_lock();
    settings = ctx->settings;
    state_unlock();

    char (*targets)[260] = (char (*)[260])calloc(64, sizeof(*targets));
    if (!targets) {
        send_json_error(fd, 500, "Internal Server Error", "Out of memory");
        return;
    }
    int tcount = 0;

    if (repos_param[0]) {
        char *p = repos_param;
        while (*p && tcount < 64) {
            char *comma = strchr(p, ',');
            if (comma) *comma = '\0';
            char owner[128], repo[128];
            if (parse_github_repo(p, owner, sizeof(owner), repo, sizeof(repo))) {
                snprintf(targets[tcount++], 260, "%s/%s", owner, repo);
            }
            if (!comma) break;
            p = comma + 1;
        }
    } else {
        /* Default to bundled community list if no repos query param was given */
        json_val_t *root = json_parse((const char *)EMBEDDED_COMMUNITY_JSON);
        const json_val_t *arr = root && root->type == JSON_OBJECT ? json_obj_get(root, "repos") : NULL;
        if (arr && arr->type == JSON_ARRAY) {
            for (size_t i = 0; i < arr->u.arr.len && tcount < 64; i++) {
                const char *r = json_get_str(arr->u.arr.items[i], "repo", "");
                char owner[128], repo[128];
                if (parse_github_repo(r, owner, sizeof(owner), repo, sizeof(repo))) {
                    snprintf(targets[tcount++], 260, "%s/%s", owner, repo);
                }
            }
        }
        json_free(root);
    }

    strbuf_t sb;
    sb_init(&sb);
    sb_puts(&sb, "{\"ok\":true,\"versions\":{");
    int emitted = 0, resolved = 0, cached = 0;

    for (int i = 0; i < tcount; i++) {
        char tag[128] = {0};
        bool hit = !refresh && ver_cache_get(targets[i], tag, sizeof(tag), false);
        if (hit) {
            cached++;
        } else {
            char owner[128], repo[128], err[128] = {0};
            if (parse_github_repo(targets[i], owner, sizeof(owner), repo, sizeof(repo))) {
                if (gh_fetch_latest_tag_lightweight(&settings, owner, repo, tag, sizeof(tag), err, sizeof(err)) == 0 && tag[0]) {
                    ver_cache_put(targets[i], tag);
                    resolved++;
                } else {
                    /* Cache empty result briefly? Still store "" so we don't hammer repos with no releases */
                    ver_cache_put(targets[i], "");
                }
            }
        }
        if (emitted++) sb_puts(&sb, ",");
        sb_append_json_str(&sb, targets[i]);
        sb_puts(&sb, ":");
        sb_append_json_str(&sb, tag);
    }

    sb_printf(&sb, "},\"resolved\":%d,\"cached\":%d}", resolved, cached);
    free(targets);
    send_json(fd, 200, "OK", &sb);
    sb_free(&sb);
}
