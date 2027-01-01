/* Custom & repo-downloadable themes: included by server.c. */

#define MAX_CUSTOM_THEMES 64
#define MAX_THEME_JSON_BYTES 16384
#define MAX_THEME_VARS 16

typedef struct {
    char key[32];
    char val[64];
} theme_var_t;

typedef struct {
    char id[52];
    char name[68];
    char author[68];
    char description[164];
    char mode[12];
    char font[12];
    theme_var_t vars[MAX_THEME_VARS];
    int var_count;
} parsed_theme_t;

static bool theme_id_valid(const char *id) {
    if (!id || !id[0]) return false;
    size_t len = strlen(id);
    if (len < 1 || len > 48) return false;
    for (size_t i = 0; i < len; i++) {
        char c = id[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) return false;
    }
    if (id[0] == '-' || id[len - 1] == '-') return false;
    return true;
}

static bool theme_is_builtin(const char *id) {
    if (!id) return false;
    return strcmp(id, "crimson") == 0 ||
           strcmp(id, "midnight") == 0 ||
           strcmp(id, "industrial") == 0 ||
           strcmp(id, "gold") == 0 ||
           strcmp(id, "phosphor") == 0 ||
           strcmp(id, "ceramic") == 0;
}

static bool theme_var_allowed(const char *key) {
    static const char *const allowed[] = {
        "--bg", "--surface", "--surface2", "--border",
        "--text", "--muted", "--accent", "--accent-hover",
        "--accent-h", "--accent-glow", "--ok", "--warn",
        "--danger", "--radius"
    };
    if (!key) return false;
    for (size_t i = 0; i < sizeof(allowed) / sizeof(allowed[0]); i++) {
        if (strcmp(key, allowed[i]) == 0) return true;
    }
    return false;
}

static bool theme_is_hex_color(const char *v) {
    if (!v || v[0] != '#') return false;
    size_t len = strlen(v);
    if (len != 4 && len != 7 && len != 9) return false;
    for (size_t i = 1; i < len; i++) {
        if (!isxdigit((unsigned char)v[i])) return false;
    }
    return true;
}

static bool theme_is_rgb_color(const char *v) {
    if (!v) return false;
    bool has_a = false;
    const char *p = NULL;
    if (strncmp(v, "rgba(", 5) == 0) { has_a = true; p = v + 5; }
    else if (strncmp(v, "rgb(", 4) == 0) { p = v + 4; }
    else return false;

    int parts = 0;
    while (*p) {
        while (*p == ' ') p++;
        if (!isdigit((unsigned char)*p) && *p != '.') return false;
        int dots = 0, digits = 0;
        while (isdigit((unsigned char)*p) || *p == '.') {
            if (*p == '.') dots++;
            else digits++;
            p++;
        }
        if (dots > 1 || digits == 0) return false;
        parts++;
        while (*p == ' ') p++;
        if (*p == ',') { p++; continue; }
        if (*p == ')') { p++; break; }
        return false;
    }
    if (*p != '\0') return false;
    return has_a ? (parts == 4) : (parts == 3);
}

static bool theme_is_px_radius(const char *v) {
    if (!v) return false;
    size_t len = strlen(v);
    if (len < 3 || len > 4) return false;
    if (v[len - 2] != 'p' || v[len - 1] != 'x') return false;
    int val = 0;
    for (size_t i = 0; i < len - 2; i++) {
        if (!isdigit((unsigned char)v[i])) return false;
        val = val * 10 + (v[i] - '0');
    }
    return val >= 0 && val <= 32;
}

static bool theme_value_safe(const char *key, const char *val) {
    if (!key || !val || !val[0]) return false;
    size_t len = strlen(val);
    if (len > 60) return false;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)val[i];
        if (c < 0x20 || c == ';' || c == '{' || c == '}' || c == '<' || c == '>' ||
            c == '"' || c == '\'' || c == '\\') return false;
    }
    if (strcmp(key, "--radius") == 0) return theme_is_px_radius(val);
    return theme_is_hex_color(val) || theme_is_rgb_color(val);
}

static void theme_copy_text(char *dst, size_t dst_sz, const char *src, size_t max_len) {
    size_t out = 0;
    if (!src) { dst[0] = '\0'; return; }
    for (size_t i = 0; src[i] && out + 1 < dst_sz && out < max_len; i++) {
        unsigned char c = (unsigned char)src[i];
        if (c < 0x20) continue;
        dst[out++] = (char)c;
    }
    dst[out] = '\0';
}

static bool theme_parse_obj(const json_val_t *obj, parsed_theme_t *out,
                            bool allow_builtin_id, char *err, size_t err_sz) {
    memset(out, 0, sizeof(*out));
    if (!obj || obj->type != JSON_OBJECT) {
        snprintf(err, err_sz, "Theme must be a JSON object");
        return false;
    }
    const char *id = json_get_str(obj, "id", "");
    if (!theme_id_valid(id)) {
        snprintf(err, err_sz, "Invalid theme id (use 1-48 lowercase letters, numbers, and hyphens)");
        return false;
    }
    if (!allow_builtin_id && theme_is_builtin(id)) {
        snprintf(err, err_sz, "Cannot overwrite built-in theme '%s'", id);
        return false;
    }
    snprintf(out->id, sizeof(out->id), "%s", id);

    const char *name = json_get_str(obj, "name", "");
    theme_copy_text(out->name, sizeof(out->name), name, 64);
    if (!out->name[0]) {
        snprintf(err, err_sz, "Theme 'name' is required (1-64 chars)");
        return false;
    }
    theme_copy_text(out->author, sizeof(out->author), json_get_str(obj, "author", ""), 64);
    theme_copy_text(out->description, sizeof(out->description), json_get_str(obj, "description", ""), 160);

    const char *mode = json_get_str(obj, "mode", "dark");
    if (strcmp(mode, "dark") != 0 && strcmp(mode, "light") != 0) {
        snprintf(err, err_sz, "Invalid theme mode (must be 'dark' or 'light')");
        return false;
    }
    snprintf(out->mode, sizeof(out->mode), "%s", mode);

    const char *font = json_get_str(obj, "font", "sans");
    if (strcmp(font, "sans") != 0 && strcmp(font, "mono") != 0) {
        snprintf(err, err_sz, "Invalid theme font (must be 'sans' or 'mono')");
        return false;
    }
    snprintf(out->font, sizeof(out->font), "%s", font);

    const json_val_t *vars = json_obj_get(obj, "vars");
    if (!vars || vars->type != JSON_OBJECT || vars->u.obj.len == 0) {
        snprintf(err, err_sz, "Theme 'vars' object is required");
        return false;
    }
    for (size_t i = 0; i < vars->u.obj.len; i++) {
        const char *k = vars->u.obj.kvs[i].key;
        const json_val_t *v = vars->u.obj.kvs[i].val;
        if (!theme_var_allowed(k)) {
            snprintf(err, err_sz, "Disallowed CSS variable '%s'", k ? k : "");
            return false;
        }
        if (!v || v->type != JSON_STRING || !theme_value_safe(k, v->u.str)) {
            snprintf(err, err_sz, "Invalid or unsafe value for '%s'", k);
            return false;
        }
        if (out->var_count >= MAX_THEME_VARS) break;
        snprintf(out->vars[out->var_count].key, sizeof(out->vars[out->var_count].key), "%s", k);
        snprintf(out->vars[out->var_count].val, sizeof(out->vars[out->var_count].val), "%s", v->u.str);
        out->var_count++;
    }
    if (out->var_count == 0) {
        snprintf(err, err_sz, "Theme must define at least one valid CSS variable");
        return false;
    }
    return true;
}

static void theme_append_json(strbuf_t *sb, const parsed_theme_t *t) {
    sb_puts(sb, "{\"id\":"); sb_append_json_str(sb, t->id);
    kv(sb, "name", t->name);
    kv(sb, "author", t->author);
    kv(sb, "description", t->description);
    kv(sb, "mode", t->mode);
    kv(sb, "font", t->font);
    sb_puts(sb, ",\"vars\":{");
    for (int i = 0; i < t->var_count; i++) {
        if (i > 0) sb_puts(sb, ",");
        sb_append_json_str(sb, t->vars[i].key);
        sb_puts(sb, ":");
        sb_append_json_str(sb, t->vars[i].val);
    }
    sb_puts(sb, "}}");
}

static void themes_dir_path(const app_ctx_t *ctx, char *out, size_t out_sz) {
    snprintf(out, out_sz, "%s/themes", ctx->data_dir);
}

static bool theme_file_exists(const app_ctx_t *ctx, const char *id) {
    if (!theme_id_valid(id)) return false;
    char path[700];
    snprintf(path, sizeof(path), "%s/themes/%s.json", ctx->data_dir, id);
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

static bool theme_read_file(const char *path, parsed_theme_t *out) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0 || sz > MAX_THEME_JSON_BYTES) { fclose(f); return false; }
    char *buf = (char *)malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return false; }
    size_t n = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[n] = '\0';
    json_val_t *root = json_parse(buf);
    free(buf);
    if (!root) return false;
    char err[128] = {0};
    bool ok = theme_parse_obj(root, out, false, err, sizeof(err));
    json_free(root);
    return ok;
}

static int cmp_parsed_theme(const void *a, const void *b) {
    const parsed_theme_t *ta = (const parsed_theme_t *)a;
    const parsed_theme_t *tb = (const parsed_theme_t *)b;
    return strcasecmp(ta->name, tb->name);
}

static void handle_api_themes_get(int fd, app_ctx_t *ctx) {
    char dir_path[640];
    char active[64];
    state_lock();
    themes_dir_path(ctx, dir_path, sizeof(dir_path));
    snprintf(active, sizeof(active), "%s", ctx->settings.active_theme[0] ? ctx->settings.active_theme : "crimson");
    state_unlock();

    parsed_theme_t *list = (parsed_theme_t *)calloc(MAX_CUSTOM_THEMES, sizeof(*list));
    int count = 0;
    if (list) {
        DIR *d = opendir(dir_path);
        if (d) {
            struct dirent *ent;
            while ((ent = readdir(d)) != NULL && count < MAX_CUSTOM_THEMES) {
                if (ent->d_name[0] == '.') continue;
                if (!str_ends_with_ci(ent->d_name, ".json")) continue;
                char full[960];
                snprintf(full, sizeof(full), "%s/%s", dir_path, ent->d_name);
                parsed_theme_t tmp;
                if (theme_read_file(full, &tmp)) {
                    list[count++] = tmp;
                }
            }
            closedir(d);
        }
        if (count > 1) qsort(list, (size_t)count, sizeof(*list), cmp_parsed_theme);
    }

    strbuf_t sb;
    sb_init(&sb);
    sb_puts(&sb, "{\"ok\":true");
    kv(&sb, "active_theme", active);
    sb_puts(&sb, ",\"themes\":[");
    for (int i = 0; i < count; i++) {
        if (i > 0) sb_puts(&sb, ",");
        theme_append_json(&sb, &list[i]);
    }
    sb_puts(&sb, "]}");
    send_json(fd, 200, "OK", &sb);
    sb_free(&sb);
    free(list);
}

static void handle_api_themes_repo(int fd, app_ctx_t *ctx) {
    app_settings_t settings;
    state_lock();
    settings = ctx->settings;
    state_unlock();

    char url[512];
    snprintf(url, sizeof(url), "%s", DEFAULT_THEMES_URL);
    const char *override = getenv("PAYLOAD_UPDATER_THEMES_URL");
    if (override && *override) snprintf(url, sizeof(url), "%s", override);

    char *body = NULL;
    char err[256] = {0};
    long code = 0;
    if (gh_fetch_text_fresh(&settings, url, &code, &body, err, sizeof(err)) != 0 || code != 200 || !body) {
        free(body);
        char msg[320];
        if (code > 0) snprintf(msg, sizeof(msg), "Could not fetch repo themes (HTTP %ld)", code);
        else snprintf(msg, sizeof(msg), "Could not fetch repo themes%s%s", err[0] ? ": " : "", err);
        send_json_error(fd, 502, "Bad Gateway", msg);
        return;
    }

    json_val_t *root = json_parse(body);
    free(body);
    if (!root) {
        send_json_error(fd, 502, "Bad Gateway", "Repo themes.json is not valid JSON");
        return;
    }
    const json_val_t *arr = (root->type == JSON_ARRAY) ? root :
                            (root->type == JSON_OBJECT ? json_obj_get(root, "themes") : NULL);
    if (!arr || arr->type != JSON_ARRAY) {
        json_free(root);
        send_json_error(fd, 502, "Bad Gateway", "Repo themes.json missing 'themes' array");
        return;
    }

    strbuf_t sb;
    sb_init(&sb);
    sb_puts(&sb, "{\"ok\":true");
    kv(&sb, "url", url);
    sb_puts(&sb, ",\"themes\":[");
    int emitted = 0;
    for (size_t i = 0; i < arr->u.arr.len && emitted < MAX_CUSTOM_THEMES; i++) {
        parsed_theme_t tmp;
        char perr[128] = {0};
        if (theme_parse_obj(arr->u.arr.items[i], &tmp, false, perr, sizeof(perr))) {
            if (emitted++) sb_puts(&sb, ",");
            theme_append_json(&sb, &tmp);
        }
    }
    sb_puts(&sb, "]}");
    json_free(root);
    send_json(fd, 200, "OK", &sb);
    sb_free(&sb);
}

static void handle_api_themes_post(int fd, app_ctx_t *ctx, const char *body) {
    if (!body || !body[0]) {
        send_json_error(fd, 400, "Bad Request", "Empty theme payload");
        return;
    }
    if (strlen(body) > MAX_THEME_JSON_BYTES) {
        send_json_error(fd, 413, "Payload Too Large", "Theme JSON exceeds 16 KB limit");
        return;
    }
    json_val_t *root = json_parse(body);
    if (!root || root->type != JSON_OBJECT) {
        json_free(root);
        send_json_error(fd, 400, "Bad Request", "Invalid JSON body");
        return;
    }

    const json_val_t *theme_obj = json_obj_get(root, "theme");
    if (!theme_obj || theme_obj->type != JSON_OBJECT) theme_obj = root;
    bool activate = json_get_bool(root, "activate", false);

    parsed_theme_t parsed;
    char err[256] = {0};
    if (!theme_parse_obj(theme_obj, &parsed, false, err, sizeof(err))) {
        json_free(root);
        send_json_error(fd, 400, "Bad Request", err);
        return;
    }
    json_free(root);

    char dir_path[640], dest_path[720], tmp_path[740];
    state_lock();
    themes_dir_path(ctx, dir_path, sizeof(dir_path));
    state_unlock();

    if (mkdir_p(dir_path) != 0) {
        send_json_error(fd, 500, "Internal Server Error", "Could not create themes directory");
        return;
    }
    snprintf(dest_path, sizeof(dest_path), "%s/%s.json", dir_path, parsed.id);
    snprintf(tmp_path, sizeof(tmp_path), "%s/%s.json.tmp", dir_path, parsed.id);

    strbuf_t canonical;
    sb_init(&canonical);
    theme_append_json(&canonical, &parsed);
    sb_puts(&canonical, "\n");

    FILE *f = fopen(tmp_path, "wb");
    if (!f) {
        sb_free(&canonical);
        send_json_error(fd, 500, "Internal Server Error", "Could not write theme file");
        return;
    }
    size_t written = fwrite(canonical.data, 1, canonical.len, f);
    fclose(f);
    if (written != canonical.len || rename(tmp_path, dest_path) != 0) {
        unlink(tmp_path);
        sb_free(&canonical);
        send_json_error(fd, 500, "Internal Server Error", "Could not save theme file");
        return;
    }
    sb_free(&canonical);

    if (activate) {
        state_lock();
        snprintf(ctx->settings.active_theme, sizeof(ctx->settings.active_theme), "%s", parsed.id);
        state_save_locked(ctx);
        state_unlock();
    }

    log_msg("INFO", "Saved custom theme '%s' (%s)", parsed.id, parsed.name);

    strbuf_t sb;
    sb_init(&sb);
    sb_puts(&sb, "{\"ok\":true,\"theme\":");
    theme_append_json(&sb, &parsed);
    sb_puts(&sb, "}");
    send_json(fd, 200, "OK", &sb);
    sb_free(&sb);
}

static void handle_api_themes_active_post(int fd, app_ctx_t *ctx, const char *body) {
    json_val_t *root = body && body[0] ? json_parse(body) : NULL;
    if (!root || root->type != JSON_OBJECT) {
        json_free(root);
        send_json_error(fd, 400, "Bad Request", "Invalid JSON body");
        return;
    }
    const char *id = json_get_str(root, "id", "");
    if (!theme_id_valid(id)) {
        json_free(root);
        send_json_error(fd, 400, "Bad Request", "Invalid theme id");
        return;
    }
    if (!theme_is_builtin(id) && !theme_file_exists(ctx, id)) {
        json_free(root);
        send_json_error(fd, 404, "Not Found", "Theme not found");
        return;
    }
    char saved_id[64];
    snprintf(saved_id, sizeof(saved_id), "%s", id);
    json_free(root);

    state_lock();
    snprintf(ctx->settings.active_theme, sizeof(ctx->settings.active_theme), "%s", saved_id);
    state_save_locked(ctx);
    state_unlock();

    strbuf_t sb;
    sb_init(&sb);
    sb_puts(&sb, "{\"ok\":true");
    kv(&sb, "active_theme", saved_id);
    sb_puts(&sb, "}");
    send_json(fd, 200, "OK", &sb);
    sb_free(&sb);
}

static void handle_api_themes_delete(int fd, app_ctx_t *ctx, const char *id_param) {
    if (!theme_id_valid(id_param)) {
        send_json_error(fd, 400, "Bad Request", "Invalid theme id");
        return;
    }
    if (theme_is_builtin(id_param)) {
        send_json_error(fd, 400, "Bad Request", "Built-in themes cannot be deleted");
        return;
    }

    char path[720];
    state_lock();
    snprintf(path, sizeof(path), "%s/themes/%s.json", ctx->data_dir, id_param);
    state_unlock();

    if (unlink(path) != 0) {
        send_json_error(fd, 404, "Not Found", "Theme not found");
        return;
    }

    char active[64];
    state_lock();
    if (strcmp(ctx->settings.active_theme, id_param) == 0) {
        snprintf(ctx->settings.active_theme, sizeof(ctx->settings.active_theme), "crimson");
        state_save_locked(ctx);
    }
    snprintf(active, sizeof(active), "%s", ctx->settings.active_theme);
    state_unlock();

    log_msg("INFO", "Deleted custom theme '%s'", id_param);

    strbuf_t sb;
    sb_init(&sb);
    sb_puts(&sb, "{\"ok\":true");
    kv(&sb, "deleted", id_param);
    kv(&sb, "active_theme", active);
    sb_puts(&sb, "}");
    send_json(fd, 200, "OK", &sb);
    sb_free(&sb);
}
