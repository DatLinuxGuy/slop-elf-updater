#include "app.h"
#include "json.h"
#include "disk.h"
#include <errno.h>
#include <strings.h>
#include <unistd.h>

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static pthread_mutex_t g_state_mu = PTHREAD_MUTEX_INITIALIZER;

void state_lock(void) { pthread_mutex_lock(&g_state_mu); }
void state_unlock(void) { pthread_mutex_unlock(&g_state_mu); }

static char *read_entire_file(const char *path) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return NULL; }
    long sz = ftell(fp);
    if (sz < 0 || sz > 4 * 1024 * 1024) { fclose(fp); return NULL; }
    rewind(fp);
    char *buf = (char *)malloc((size_t)sz + 1);
    if (!buf) { fclose(fp); return NULL; }
    size_t n = fread(buf, 1, (size_t)sz, fp);
    fclose(fp);
    buf[n] = '\0';
    return buf;
}

static void add_default_fgng(app_ctx_t *ctx) {
    tracked_repo_t *r = NULL;
    if (state_upsert_repo_locked(ctx, "Swordpdf/ps5-fgng", "FG NG (Frame Generation NG)", &r) == 0 && r) {
        log_msg("INFO", "Pre-loaded default preset repo: %s", r->full_name);
    }
}

void state_init(app_ctx_t *ctx, const char *data_dir, const char *payload_dir_override) {
    state_lock();
    snprintf(ctx->data_dir, sizeof(ctx->data_dir), "%s", data_dir);
    snprintf(ctx->state_path, sizeof(ctx->state_path), "%s/state.json", data_dir);

    snprintf(ctx->settings.payload_dir, sizeof(ctx->settings.payload_dir), "%s",
             (payload_dir_override && *payload_dir_override) ? payload_dir_override : DEFAULT_PAYLOAD_DIR);
    ctx->settings.github_token[0] = '\0';
    ctx->settings.notifications = true;
    ctx->settings.insecure_tls = false;
    ctx->settings.elfldr_port = DEFAULT_ELFLDR_PORT;
    snprintf(ctx->settings.active_theme, sizeof(ctx->settings.active_theme), "crimson");
    ctx->repo_count = 0;
    ctx->favorite_count = 0;
    ctx->settings.payload_dir_custom = (payload_dir_override && *payload_dir_override) ? true : false;
#ifndef __PROSPERO__
    if (!(payload_dir_override && *payload_dir_override)) {
        snprintf(ctx->settings.payload_dir, sizeof(ctx->settings.payload_dir), "%s", disk_default_dir());
    }
#endif
    char *raw = read_entire_file(ctx->state_path);
    if (!raw) {
        if (access(ctx->state_path, F_OK) == 0) {
            log_msg("ERROR", "Existing state file %s could not be read; leaving repository list empty", ctx->state_path);
            state_unlock();
            return;
        }
        log_msg("INFO", "Initializing new installation with default repositories");
        add_default_fgng(ctx);
        state_save_locked(ctx);
        state_unlock();
        return;
    }

    json_val_t *root = json_parse(raw);
    free(raw);
    if (!root || root->type != JSON_OBJECT) {
        json_free(root);
        log_msg("ERROR", "State file %s is invalid; preserving it and leaving repository list empty", ctx->state_path);
        state_unlock();
        return;
    }

    const json_val_t *s = json_obj_get(root, "settings");
    if (s && s->type == JSON_OBJECT) {
        const char *pdir = json_get_str(s, "payload_dir", NULL);
        if (pdir && *pdir && !(payload_dir_override && *payload_dir_override)) {
            snprintf(ctx->settings.payload_dir, sizeof(ctx->settings.payload_dir), "%s", pdir);
        }
        const char *tok = json_get_str(s, "github_token", "");
        snprintf(ctx->settings.github_token, sizeof(ctx->settings.github_token), "%s", tok);
        ctx->settings.notifications = json_get_bool(s, "notifications", true);
        ctx->settings.insecure_tls = json_get_bool(s, "insecure_tls", false);
        int ep = (int)json_get_i64(s, "elfldr_port", DEFAULT_ELFLDR_PORT);
        if (ep > 0 && ep < 65536) ctx->settings.elfldr_port = ep;
        const char *curl_ = json_get_str(s, "community_url", "");
        if (strlen(curl_) < sizeof(ctx->settings.community_url))
            snprintf(ctx->settings.community_url, sizeof(ctx->settings.community_url), "%s", curl_);
        const char *at = json_get_str(s, "active_theme", "crimson");
        if (at && at[0] && strlen(at) <= 48) {
            bool ok_id = true;
            for (const char *p = at; *p; p++)
                if (!((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '-')) { ok_id = false; break; }
            if (ok_id) snprintf(ctx->settings.active_theme, sizeof(ctx->settings.active_theme), "%s", at);
        }
    }

    const json_val_t *repos = json_obj_get(root, "repos");
    if (repos && repos->type == JSON_ARRAY) {
        for (size_t i = 0; i < repos->u.arr.len && ctx->repo_count < MAX_REPOS; i++) {
            const json_val_t *item = repos->u.arr.items[i];
            if (!item || item->type != JSON_OBJECT) continue;
            const char *fn = json_get_str(item, "full_name", "");
            if (!*fn) continue;
            tracked_repo_t *r = &ctx->repos[ctx->repo_count++];
            memset(r, 0, sizeof(*r));
            snprintf(r->full_name, sizeof(r->full_name), "%s", fn);
            snprintf(r->url, sizeof(r->url), "https://github.com/%s", fn);
            snprintf(r->label, sizeof(r->label), "%s", json_get_str(item, "label", fn));
            snprintf(r->installed_tag, sizeof(r->installed_tag), "%s", json_get_str(item, "installed_tag", ""));
            snprintf(r->installed_file, sizeof(r->installed_file), "%s", json_get_str(item, "installed_file", ""));
            snprintf(r->installed_asset, sizeof(r->installed_asset), "%s", json_get_str(item, "installed_asset", ""));
            snprintf(r->installed_at, sizeof(r->installed_at), "%s", json_get_str(item, "installed_at", ""));
            snprintf(r->asset_families, sizeof(r->asset_families), "%s", json_get_str(item, "asset_families", ""));
            snprintf(r->latest_tag, sizeof(r->latest_tag), "%s", json_get_str(item, "latest_tag", ""));
            r->latest_checked_at = (time_t)json_get_i64(item, "latest_checked_at", 0);
            r->has_update = json_get_bool(item, "has_update", false);
            r->favorite = json_get_bool(item, "favorite", false);
            r->locked = json_get_bool(item, "locked", false);
            snprintf(r->latest_notes, sizeof(r->latest_notes), "%s", json_get_str(item, "latest_notes", ""));
            snprintf(r->latest_url, sizeof(r->latest_url), "%s", json_get_str(item, "latest_url", ""));
        }
    }

    const json_val_t *favs = json_obj_get(root, "favorites");
    if (favs && favs->type == JSON_ARRAY) {
        for (size_t i = 0; i < favs->u.arr.len; i++) {
            const json_val_t *v = favs->u.arr.items[i];
            if (v && v->type == JSON_STRING && v->u.str[0])
                state_set_favorite_locked(ctx, v->u.str, true);
        }
    }
    for (int i = 0; i < ctx->repo_count; i++) {
        if (ctx->repos[i].favorite)
            state_set_favorite_locked(ctx, ctx->repos[i].full_name, true);
        else if (state_is_favorite_locked(ctx, ctx->repos[i].full_name))
            ctx->repos[i].favorite = true;
    }

    int schema = (int)json_get_i64(root, "state_schema", 0);
    ctx->settings.payload_dir_custom = json_get_bool(root, "payload_dir_custom", false);
    bool changed = schema < 2 || !json_get_bool(root, "repos_initialized", false);

    if (schema < 2) {
        const char *saved = s && s->type == JSON_OBJECT ? json_get_str(s, "payload_dir", "") : "";
        bool old_default = strcmp(saved, ETAHEN_PAYLOAD_DIR) == 0 ||
                           strcmp(saved, ETAHEN_PAYLOAD_DIR "/") == 0;
#ifndef __PROSPERO__
        if (strcmp(saved, "./payloads-host") == 0) old_default = true;
#endif
        if (old_default && !ctx->settings.payload_dir_custom &&
            !(payload_dir_override && *payload_dir_override)) {
            char old_dir[512];
            snprintf(old_dir, sizeof(old_dir), "%s", saved);
            snprintf(ctx->settings.payload_dir, sizeof(ctx->settings.payload_dir), "%s", disk_default_dir());
            disk_ensure_dirs(ctx->settings.payload_dir);
            log_msg("INFO", "Migrated default payload folder from %s to %s for PS5 Payload Manager (v%s)",
                    old_dir, ctx->settings.payload_dir, APP_VERSION);

            /* Copy payloads previously installed by this updater; retain the originals as backups. */
            for (int i = 0; i < ctx->repo_count; i++) {
                tracked_repo_t *r = &ctx->repos[i];
                if (!r->installed_file[0]) continue;
                char *bufs = (char *)calloc(4, 1200);
                if (!bufs) break;
                char *existing = bufs, *oldrel = bufs + 1200, *source = bufs + 2400, *copied = bufs + 3600;
                if (disk_resolve_existing(old_dir, r->installed_file, existing, 1200, oldrel, 1200)) {
                    memcpy(source, existing, strlen(existing) + 1);
                    int rc = disk_copy_into(source, ctx->settings.payload_dir, disk_base(oldrel),
                                            r->installed_tag, r->full_name, copied, 1200);
                    if (rc >= 0) {
                        snprintf(r->installed_file, sizeof(r->installed_file), "%s", copied);
                        log_msg("INFO", "%s %s %s %s/%s (original retained)",
                                rc == 0 ? "Copied" : "Found existing payload for", source,
                                rc == 0 ? "to" : "at", ctx->settings.payload_dir, copied);
                    } else {
                        log_msg("WARN", "Could not copy %s to %s", source, ctx->settings.payload_dir);
                    }
                }
                free(bufs);
            }
        } else if (old_default && (payload_dir_override && *payload_dir_override)) {
            /* Keep the command-line override for this run. */
            ctx->settings.payload_dir_custom = true;
        } else if (saved[0]) {
            ctx->settings.payload_dir_custom = strcmp(saved, disk_default_dir()) != 0;
            log_msg("INFO", "Keeping existing payload folder %s", ctx->settings.payload_dir);
        }
    }
    if (payload_dir_override && *payload_dir_override) {
        ctx->settings.payload_dir_custom = true;
    }

    /* An existing repository list is authoritative, even when it is empty. */
    json_free(root);
    disk_ensure_dirs(ctx->settings.payload_dir);
    if (changed && state_save_locked(ctx) != 0) {
        log_msg("ERROR", "Could not save migrated state to %s", ctx->state_path);
    }
    state_unlock();
}

int state_save_locked(const app_ctx_t *ctx) {
    mkdir_p(ctx->data_dir);
    strbuf_t sb;
    sb_init(&sb);

    sb_puts(&sb, "{\n  \"state_schema\": 2,\n  \"repos_initialized\": true,\n");
    sb_printf(&sb, "  \"payload_dir_custom\": %s,\n  \"settings\": {\n",
              ctx->settings.payload_dir_custom ? "true" : "false");
    sb_puts(&sb, "    \"payload_dir\": "); sb_append_json_str(&sb, ctx->settings.payload_dir); sb_puts(&sb, ",\n");
    sb_puts(&sb, "    \"github_token\": "); sb_append_json_str(&sb, ctx->settings.github_token); sb_puts(&sb, ",\n");
    sb_printf(&sb, "    \"notifications\": %s,\n", ctx->settings.notifications ? "true" : "false");
    sb_printf(&sb, "    \"insecure_tls\": %s,\n", ctx->settings.insecure_tls ? "true" : "false");
    sb_printf(&sb, "    \"elfldr_port\": %d,\n", ctx->settings.elfldr_port);
    sb_puts(&sb, "    \"community_url\": "); sb_append_json_str(&sb, ctx->settings.community_url); sb_puts(&sb, ",\n");
    sb_puts(&sb, "    \"active_theme\": "); sb_append_json_str(&sb, ctx->settings.active_theme[0] ? ctx->settings.active_theme : "crimson"); sb_puts(&sb, "\n");
    sb_puts(&sb, "  },\n  \"repos\": [\n");

    for (int i = 0; i < ctx->repo_count; i++) {
        const tracked_repo_t *r = &ctx->repos[i];
        sb_puts(&sb, "    {\n");
        sb_puts(&sb, "      \"full_name\": "); sb_append_json_str(&sb, r->full_name); sb_puts(&sb, ",\n");
        sb_puts(&sb, "      \"label\": "); sb_append_json_str(&sb, r->label); sb_puts(&sb, ",\n");
        sb_puts(&sb, "      \"installed_tag\": "); sb_append_json_str(&sb, r->installed_tag); sb_puts(&sb, ",\n");
        sb_puts(&sb, "      \"installed_file\": "); sb_append_json_str(&sb, r->installed_file); sb_puts(&sb, ",\n");
        sb_puts(&sb, "      \"installed_asset\": "); sb_append_json_str(&sb, r->installed_asset); sb_puts(&sb, ",\n");
        sb_puts(&sb, "      \"installed_at\": "); sb_append_json_str(&sb, r->installed_at); sb_puts(&sb, ",\n");
        sb_puts(&sb, "      \"asset_families\": "); sb_append_json_str(&sb, r->asset_families); sb_puts(&sb, ",\n");
        sb_puts(&sb, "      \"latest_tag\": "); sb_append_json_str(&sb, r->latest_tag); sb_puts(&sb, ",\n");
        sb_printf(&sb, "      \"latest_checked_at\": %lld,\n", (long long)r->latest_checked_at);
        sb_printf(&sb, "      \"has_update\": %s,\n", r->has_update ? "true" : "false");
        sb_printf(&sb, "      \"favorite\": %s,\n", r->favorite ? "true" : "false");
        sb_printf(&sb, "      \"locked\": %s,\n", r->locked ? "true" : "false");
        sb_puts(&sb, "      \"latest_notes\": "); sb_append_json_str(&sb, r->latest_notes); sb_puts(&sb, ",\n");
        sb_puts(&sb, "      \"latest_url\": "); sb_append_json_str(&sb, r->latest_url); sb_puts(&sb, "\n");
        sb_printf(&sb, "    }%s\n", (i + 1 < ctx->repo_count) ? "," : "");
    }
    sb_puts(&sb, "  ],\n  \"favorites\": [");
    for (int i = 0; i < ctx->favorite_count; i++) {
        if (i > 0) sb_puts(&sb, ", ");
        sb_append_json_str(&sb, ctx->favorites[i]);
    }
    sb_puts(&sb, "]\n}\n");

    char tmp[640];
    snprintf(tmp, sizeof(tmp), "%s.tmp", ctx->state_path);
    FILE *fp = fopen(tmp, "wb");
    if (!fp) {
        sb_free(&sb);
        return -1;
    }
    size_t expected = sb.len;
    size_t w = fwrite(sb.data, 1, expected, fp);
    int closed = fclose(fp);
    sb_free(&sb);
    if (w != expected || closed != 0) {
        remove(tmp);
        return -1;
    }
    if (rename(tmp, ctx->state_path) != 0) {
        remove(tmp);
        return -1;
    }
    return 0;
}

int state_upsert_repo_locked(app_ctx_t *ctx, const char *full_name,
                             const char *label, tracked_repo_t **out_ptr) {
    for (int i = 0; i < ctx->repo_count; i++) {
        if (strcasecmp(ctx->repos[i].full_name, full_name) == 0) {
            if (label && *label) {
                snprintf(ctx->repos[i].label, sizeof(ctx->repos[i].label), "%s", label);
            }
            if (out_ptr) *out_ptr = &ctx->repos[i];
            return 0;
        }
    }
    if (ctx->repo_count >= MAX_REPOS) return -1;
    tracked_repo_t *r = &ctx->repos[ctx->repo_count++];
    memset(r, 0, sizeof(*r));
    snprintf(r->full_name, sizeof(r->full_name), "%s", full_name);
    snprintf(r->url, sizeof(r->url), "https://github.com/%s", full_name);
    snprintf(r->label, sizeof(r->label), "%s", (label && *label) ? label : full_name);
    r->favorite = state_is_favorite_locked(ctx, full_name);
    if (out_ptr) *out_ptr = r;
    return 0;
}

bool state_remove_repo_locked(app_ctx_t *ctx, const char *full_name) {
    for (int i = 0; i < ctx->repo_count; i++) {
        if (strcasecmp(ctx->repos[i].full_name, full_name) == 0) {
            for (int j = i; j + 1 < ctx->repo_count; j++) {
                ctx->repos[j] = ctx->repos[j + 1];
            }
            ctx->repo_count--;
            return true;
        }
    }
    return false;
}

int state_count_updates_locked(const app_ctx_t *ctx) {
    int n = 0;
    for (int i = 0; i < ctx->repo_count; i++) {
        if (ctx->repos[i].has_update) n++;
    }
    return n;
}


bool state_is_favorite_locked(const app_ctx_t *ctx, const char *full_name) {
    if (!full_name || !*full_name) return false;
    for (int i = 0; i < ctx->favorite_count; i++) {
        if (strcasecmp(ctx->favorites[i], full_name) == 0) return true;
    }
    return false;
}

bool state_set_favorite_locked(app_ctx_t *ctx, const char *full_name, bool fav) {
    if (!full_name || !*full_name) return false;
    for (int i = 0; i < ctx->repo_count; i++) {
        if (strcasecmp(ctx->repos[i].full_name, full_name) == 0) {
            ctx->repos[i].favorite = fav;
        }
    }
    int idx = -1;
    for (int i = 0; i < ctx->favorite_count; i++) {
        if (strcasecmp(ctx->favorites[i], full_name) == 0) { idx = i; break; }
    }
    if (fav) {
        if (idx >= 0) return true;
        if (ctx->favorite_count >= MAX_FAVORITES) return false;
        snprintf(ctx->favorites[ctx->favorite_count++], sizeof(ctx->favorites[0]), "%s", full_name);
        return true;
    } else {
        if (idx < 0) return true;
        for (int j = idx; j + 1 < ctx->favorite_count; j++) {
            memmove(ctx->favorites[j], ctx->favorites[j + 1], sizeof(ctx->favorites[0]));
        }
        ctx->favorite_count--;
        return true;
    }
}

void state_clear_favorites_locked(app_ctx_t *ctx) {
    ctx->favorite_count = 0;
    for (int i = 0; i < ctx->repo_count; i++) ctx->repos[i].favorite = false;
}
