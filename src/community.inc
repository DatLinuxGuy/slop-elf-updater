/* Community list: included by server.c. */

#define MAX_COMMUNITY_ENTRIES 200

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

/* Appends validated entries. Returns the number appended, or -1 if the document is invalid. */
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

    int added = 0;
    for (size_t i = 0; i < arr->u.arr.len && *count < MAX_COMMUNITY_ENTRIES; i++) {
        const json_val_t *item = arr->u.arr.items[i];
        if (!item || item->type != JSON_OBJECT) continue;
        const char *repo_in = json_get_str(item, "repo", "");
        if (!repo_in[0]) repo_in = json_get_str(item, "url", "");
        char owner[128], repo[128], full[260];
        if (!parse_github_repo(repo_in, owner, sizeof(owner), repo, sizeof(repo))) continue;
        snprintf(full, sizeof(full), "%s/%s", owner, repo);

        char name[128], author[128], description[512], category[64];
        copy_community_field(name, sizeof(name), json_get_str(item, "name", ""));
        copy_community_field(author, sizeof(author), json_get_str(item, "author", owner));
        copy_community_field(description, sizeof(description), json_get_str(item, "description", ""));
        copy_community_field(category, sizeof(category), json_get_str(item, "category", ""));
        if (!name[0]) snprintf(name, sizeof(name), "%s", repo);
        if (!author[0]) snprintf(author, sizeof(author), "%s", owner);

        bool saved = false;
        state_lock();
        for (int r = 0; r < ctx->repo_count; r++)
            if (strcasecmp(ctx->repos[r].full_name, full) == 0) saved = true;
        state_unlock();

        if ((*count)++) sb_puts(sb, ",");
        sb_puts(sb, "{\"repo\":");
        sb_append_json_str(sb, full);
        kv(sb, "name", name);
        kv(sb, "author", author);
        kv(sb, "description", description);
        kv(sb, "category", category);
        sb_printf(sb, ",\"saved\":%s}", saved ? "true" : "false");
        added++;
    }
    json_free(root);
    return added;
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
