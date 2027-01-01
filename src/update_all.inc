/* Included by server.c to share its file and state helpers. */
typedef struct {
    int updated;
    int up_to_date;
    int skipped;
    int failed;
} update_counts_t;

typedef struct {
    strbuf_t files;
    int count;
    update_counts_t counts;
    char old_version[128];
    char old_file[DISK_PATH_LEN];
    char new_version[128];
    char new_file[DISK_PATH_LEN];
    char reason[512];
} update_repo_result_t;

typedef struct {
    char dir[512];
    char parent[1200];
    char dest[DISK_PATH_LEN];
    char full[1200];
    char old[1200];
    char name[256];
    char err[512];
    char target_version[128];
    char installed_version[128];
} update_work_t;

static pthread_mutex_t g_update_all_mu = PTHREAD_MUTEX_INITIALIZER;
/* Set while Update All runs in preview mode: no downloads happen, and RAR
 * assets that would be downloaded are collected for the pre-download warning. */
static bool g_update_preview = false;
static strbuf_t g_preview_rar;
static int g_preview_rar_count = 0;

static tracked_repo_t *find_repo_locked(app_ctx_t *ctx, const char *name) {
    for (int i = 0; i < ctx->repo_count; i++)
        if (strcasecmp(ctx->repos[i].full_name, name) == 0) return &ctx->repos[i];
    return NULL;
}

static void update_count(update_counts_t *c, const char *status) {
    if (!strcmp(status, "updated")) c->updated++;
    else if (!strcmp(status, "up_to_date")) c->up_to_date++;
    else if (!strcmp(status, "skipped")) c->skipped++;
    else c->failed++;
}

static const char *aggregate_update_status(const update_counts_t *c) {
    if (c->failed) return "failed";
    if (c->updated) return "updated";
    if (c->skipped) return "skipped";
    return "up_to_date";
}

static void add_update_result(update_repo_result_t *r, update_counts_t *total,
                              const char *status, const char *old_file, const char *old_version,
                              const char *new_file, const char *new_version, const char *reason) {
    if (r->count++) sb_puts(&r->files, ",");
    sb_puts(&r->files, "{\"status\":");
    sb_append_json_str(&r->files, status);
    kv(&r->files, "old_file", old_file);
    kv(&r->files, "old_version", old_version);
    kv(&r->files, "new_file", new_file);
    kv(&r->files, "new_version", new_version);
    kv(&r->files, "reason", reason);
    sb_puts(&r->files, "}");
    update_count(&r->counts, status);
    update_count(total, status);
    if (r->count == 1) {
        snprintf(r->old_file, sizeof(r->old_file), "%s", old_file);
        snprintf(r->old_version, sizeof(r->old_version), "%s", old_version);
        snprintf(r->new_file, sizeof(r->new_file), "%s", new_file);
        snprintf(r->new_version, sizeof(r->new_version), "%s", new_version);
    }
    if (reason && *reason) {
        size_t n = strlen(r->reason);
        if (n + 1 < sizeof(r->reason))
            snprintf(r->reason + n, sizeof(r->reason) - n, "%s%s", n ? "; " : "", reason);
    }
}

/* Returns 1 if target is newer, 0 if equal or installed is newer. */
static int compare_update_versions(const char *installed, const char *target) {
    char a[128], b[128];
    disk_version(installed, a, sizeof(a));
    disk_version(target, b, sizeof(b));
    if (a[0] && b[0]) return disk_compare_versions(a, b) < 0 ? 1 : 0;
    return strcmp(installed, target) == 0 ? 0 : 1;
}

static void update_one_file(app_ctx_t *ctx, update_work_t *w, const disk_file_t *f,
                            const disk_list_t *list, const tracked_repo_t *repo,
                            const gh_release_t *rel, update_repo_result_t *result,
                            update_counts_t *total) {
    const char *installed = effective_version(f, repo);
    snprintf(w->installed_version, sizeof(w->installed_version), "%s", installed);

    if (f->meta_repo[0] && strcasecmp(f->meta_repo, repo->full_name) != 0) {
        add_update_result(result, total, "skipped", f->rel, w->installed_version, "", "",
                          "Skipped (file belongs to another repository)");
        return;
    }

    int idx = disk_select_update_asset(f, repo, rel);
    if (idx < 0) {
        add_update_result(result, total, "skipped", f->rel, w->installed_version, "", "",
                          idx == -2 ? "Skipped (multiple variants — choose manually)" :
                          "Skipped (no matching variant in the new release — choose manually)");
        return;
    }
    const gh_asset_t *asset = &rel->elves[idx];
    if (!w->installed_version[0]) {
        add_update_result(result, total, "skipped", f->rel, "", "", rel->tag_name,
                          "Skipped (installed version is unknown — choose manually)");
        return;
    }

    char file_version[128], asset_version[128];
    disk_version(f->rel, file_version, sizeof(file_version));
    disk_version(asset->name, asset_version, sizeof(asset_version));
    /* Compare asset versions when both filenames carry one; otherwise use release tags. */
    if (file_version[0] && asset_version[0] &&
        disk_compare_versions(file_version, w->installed_version) == 0)
        snprintf(w->target_version, sizeof(w->target_version), "%s", asset_version);
    else
        snprintf(w->target_version, sizeof(w->target_version), "%s", rel->tag_name);

    if (!w->target_version[0]) {
        add_update_result(result, total, "skipped", f->rel, w->installed_version, "", "",
                          "Skipped (new release version is unknown)");
        return;
    }
    if (!compare_update_versions(w->installed_version, w->target_version)) {
        add_update_result(result, total, "up_to_date", f->rel, w->installed_version,
                          f->rel, w->installed_version, "");
        return;
    }

    char asset_elf[256];
    asset_elf_name(asset->name, asset_elf, sizeof(asset_elf));
    if (!sanitize_elf_filename(asset_elf, w->name, sizeof(w->name))) {
        add_update_result(result, total, "failed", f->rel, w->installed_version, "", "",
                          "New release has an invalid ELF filename");
        return;
    }

    const char *slash = strrchr(f->rel, '/');
    int n;
    if (slash)
        n = snprintf(w->dest, sizeof(w->dest), "%.*s/%s", (int)(slash - f->rel), f->rel, w->name);
    else
        n = snprintf(w->dest, sizeof(w->dest), "%s", w->name);
    parent_dir_of(w->dir, w->dest, w->parent, sizeof(w->parent));
    disk_full(w->dir, w->dest, w->full, sizeof(w->full));
    disk_full(w->dir, f->rel, w->old, sizeof(w->old));
    if (n < 0 || (size_t)n >= sizeof(w->dest) || strlen(w->full) + 8 >= 800 ||
        strlen(w->parent) + strlen(w->name) + 8 >= 800) {
        add_update_result(result, total, "failed", f->rel, w->installed_version, "", "",
                          "Destination path is too long");
        return;
    }

    struct stat st;
    if (lstat(w->old, &st) != 0 || !S_ISREG(st.st_mode)) {
        add_update_result(result, total, "skipped", f->rel, w->installed_version, "", "",
                          "Skipped (installed file changed or was removed)");
        return;
    }
    bool collision = false;
    if (strcmp(w->dest, f->rel) != 0 && lstat(w->full, &st) == 0) collision = true;
    for (size_t i = 0; i < list->count; i++) {
        if (strcmp(list->items[i].rel, f->rel) != 0 &&
            strcasecmp(list->items[i].rel, w->dest) == 0) collision = true;
    }
    if (collision) {
        add_update_result(result, total, "skipped", f->rel, w->installed_version, w->dest, rel->tag_name,
                          "Skipped (destination file already exists — choose manually)");
        return;
    }

    if (g_update_preview) {
        if (asset->is_rar) {
            if (g_preview_rar_count++) sb_puts(&g_preview_rar, ",");
            sb_puts(&g_preview_rar, "{\"repo\":");
            sb_append_json_str(&g_preview_rar, repo->full_name);
            kv(&g_preview_rar, "asset", asset->name);
            kv(&g_preview_rar, "file", f->rel);
            sb_puts(&g_preview_rar, "}");
        }
        add_update_result(result, total, "updated", f->rel, w->installed_version, w->dest, rel->tag_name,
                          asset->is_rar ? "Would update from a .rar archive" : "Would update");
        return;
    }

    int64_t bytes = 0;
    w->err[0] = '\0';
    int dl_rc = asset->is_rar
        ? rar_download_and_install(ctx, asset->download_url, asset->name, w->parent, w->name, &bytes, w->err, sizeof(w->err))
        : gh_download_elf(ctx, asset->download_url, w->parent, w->name, &bytes, w->err, sizeof(w->err));
    if (dl_rc != 0) {
        add_update_result(result, total, "failed", f->rel, w->installed_version, "", rel->tag_name,
                          w->err[0] ? w->err : "Download failed");
        return;
    }

    int meta = disk_write_metadata(w->dir, w->dest, rel->tag_name, repo->full_name);
    const char *status = "updated";
    const char *reason = "";
    if (strcmp(w->dest, f->rel) != 0 && unlink(w->old) != 0) {
        status = "failed";
        reason = "New version was downloaded, but the old file could not be removed";
    } else if (meta != 0) {
        reason = "Updated, but Payload Manager metadata could not be written";
    }

    state_lock();
    tracked_repo_t *tr = find_repo_locked(ctx, repo->full_name);
    if (tr) {
        bool tracked_this = !tr->installed_file[0] ||
            strcmp(tr->installed_file, f->rel) == 0 ||
            (!strchr(tr->installed_file, '/') &&
             strcasecmp(tr->installed_file, disk_base(f->rel)) == 0);
        if (tracked_this) {
            snprintf(tr->installed_file, sizeof(tr->installed_file), "%s", w->dest);
            snprintf(tr->installed_asset, sizeof(tr->installed_asset), "%s", asset->name);
            snprintf(tr->installed_tag, sizeof(tr->installed_tag), "%s", rel->tag_name);
            iso_now(tr->installed_at, sizeof(tr->installed_at));
        }
        snprintf(tr->latest_tag, sizeof(tr->latest_tag), "%s", rel->tag_name);
        tr->latest_checked_at = time(NULL);
        if (state_save_locked(ctx) != 0) {
            status = "failed";
            reason = "File was updated, but saved state could not be written";
        }
    }
    state_unlock();
    log_msg("INFO", "Update All: %s/%s -> %s (%s)", w->dir, f->rel, w->dest, status);
    add_update_result(result, total, status, f->rel, w->installed_version, w->dest, rel->tag_name, reason);
}

static void handle_api_update_all(int fd, app_ctx_t *ctx, bool preview) {
    if (pthread_mutex_trylock(&g_update_all_mu) != 0) {
        send_json_error(fd, 409, "Conflict", "Update All is already running");
        return;
    }
    tracked_repo_t *snap = (tracked_repo_t *)calloc(MAX_REPOS, sizeof(*snap));
    tracked_repo_t *current = (tracked_repo_t *)calloc(1, sizeof(*current));
    gh_release_t *rel = (gh_release_t *)calloc(1, sizeof(*rel));
    update_work_t *w = (update_work_t *)calloc(1, sizeof(*w));
    update_repo_result_t *rr = (update_repo_result_t *)calloc(1, sizeof(*rr));
    if (!snap || !current || !rel || !w || !rr) {
        free(snap); free(current); free(rel); free(w); free(rr);
        g_update_preview = false;
        pthread_mutex_unlock(&g_update_all_mu);
        send_json_error(fd, 500, "Internal Server Error", "Out of memory");
        return;
    }

    app_settings_t settings;
    state_lock();
    settings = ctx->settings;
    int count = ctx->repo_count;
    memcpy(snap, ctx->repos, (size_t)count * sizeof(*snap));
    state_unlock();
    snprintf(w->dir, sizeof(w->dir), "%s", settings.payload_dir);
    g_update_preview = preview;
    g_preview_rar_count = 0;
    sb_free(&g_preview_rar);
    sb_init(&g_preview_rar);

    /* Avoid processing the same installed file twice if two saved repositories match it. */
    disk_list_t processed = {0};
    update_counts_t total = {0};
    strbuf_t details;
    sb_init(&details);
    sb_puts(&details, "[");

    for (int i = 0; i < count; i++) {
        memset(rr, 0, sizeof(*rr));
        sb_init(&rr->files);
        memset(rel, 0, sizeof(*rel));
        char owner[128], repo[128], err[512] = {0};

        state_lock();
        tracked_repo_t *pre = find_repo_locked(ctx, snap[i].full_name);
        bool still_saved = pre != NULL;
        bool is_locked = pre != NULL && pre->locked;
        state_unlock();

        if (!still_saved) {
            add_update_result(rr, &total, "skipped", "", "", "", "", "Skipped (repository was removed)");
        } else if (is_locked) {
            add_update_result(rr, &total, "skipped", "", "", "", "", "Skipped (version locked)");
        } else if (!parse_github_repo(snap[i].full_name, owner, sizeof(owner), repo, sizeof(repo))) {
            add_update_result(rr, &total, "failed", "", "", "", "", "Invalid repository name");
        } else if (gh_fetch_latest_release(&settings, owner, repo, rel, err, sizeof(err)) != 0) {
            add_update_result(rr, &total, "failed", "", "", "", "", err[0] ? err : "Could not fetch latest release");
        } else {
            pthread_mutex_lock(&g_files_mu);
            state_lock();
            tracked_repo_t *tr = find_repo_locked(ctx, snap[i].full_name);
            bool exists = tr != NULL;
            bool same_dir = strcmp(ctx->settings.payload_dir, w->dir) == 0;
            if (tr) {
                cache_release_families(tr, rel);
                snprintf(tr->latest_tag, sizeof(tr->latest_tag), "%s", rel->tag_name);
                copy_release_notes(tr->latest_notes, sizeof(tr->latest_notes), rel->body);
                snprintf(tr->latest_url, sizeof(tr->latest_url), "%s", rel->html_url);
                tr->latest_checked_at = time(NULL);
                *current = *tr;
            }
            state_unlock();

            disk_list_t *list = exists && same_dir ? disk_scan(w->dir) : NULL;
            if (!exists) {
                add_update_result(rr, &total, "skipped", "", "", "", "", "Skipped (repository was removed)");
            } else if (!same_dir) {
                add_update_result(rr, &total, "failed", "", "", "", "", "Payload folder changed during Update All");
            } else if (!list || list->failed) {
                add_update_result(rr, &total, "failed", "", "", "", "", "Could not scan payload folder");
            } else if (rel->elf_count == 0) {
                add_update_result(rr, &total, "skipped", "", "", "", "", "Skipped (release has no ELF files)");
            } else {
                for (size_t k = 0; k < list->count; k++) {
                    disk_file_t *f = &list->items[k];
                    if (!disk_match_repo(f, current)) {
                        bool asset_match = false;
                        for (int a = 0; a < rel->elf_count; a++) {
                            if (disk_match_asset(f, rel->elves[a].name, current->full_name)) {
                                asset_match = true;
                                break;
                            }
                        }
                        if (!asset_match) continue;
                    }

                    /* Leave a file for its own repository when that repository is also saved. */
                    if (f->meta_repo[0] && strcasecmp(f->meta_repo, current->full_name) != 0) {
                        bool owner_saved = false;
                        state_lock();
                        owner_saved = find_repo_locked(ctx, f->meta_repo) != NULL;
                        state_unlock();
                        if (owner_saved) continue;
                    }
                    bool duplicate = false;
                    for (size_t p = 0; p < processed.count; p++)
                        if (!strcmp(processed.items[p].rel, f->rel)) { duplicate = true; break; }
                    if (duplicate) continue;
                    disk_file_t *grown = (disk_file_t *)realloc(processed.items,
                                             (processed.count + 1) * sizeof(*grown));
                    if (!grown) {
                        add_update_result(rr, &total, "failed", f->rel, "", "", "", "Out of memory");
                        continue;
                    }
                    processed.items = grown;
                    processed.items[processed.count++] = *f;

                    state_lock();
                    tr = find_repo_locked(ctx, current->full_name);
                    if (tr) *current = *tr;
                    bool dir_changed = strcmp(ctx->settings.payload_dir, w->dir) != 0;
                    state_unlock();
                    if (dir_changed) {
                        add_update_result(rr, &total, "failed", f->rel, "", "", "",
                                          "Payload folder changed during Update All");
                        break;
                    }
                    update_one_file(ctx, w, f, list, current, rel, rr, &total);
                }
                if (!rr->count) {
                    add_update_result(rr, &total, "skipped", "", "", "", "",
                        rel->elf_count > 1 ? "Skipped (multiple variants — choose manually)" :
                                            "Skipped (not installed — install manually)");
                }
            }
            disk_free(list);
            pthread_mutex_unlock(&g_files_mu);
        }

        if (i) sb_puts(&details, ",");
        sb_puts(&details, "{\"repo\":");
        sb_append_json_str(&details, snap[i].full_name);
        kv(&details, "status", aggregate_update_status(&rr->counts));
        kv(&details, "old_version", rr->old_version);
        kv(&details, "old_file", rr->old_file);
        kv(&details, "new_version", rr->new_version);
        kv(&details, "new_file", rr->new_file);
        kv(&details, "reason", rr->reason);
        sb_puts(&details, ",\"files\":[");
        if (rr->files.data) sb_append(&details, rr->files.data, rr->files.len);
        sb_puts(&details, "]}");
        sb_free(&rr->files);
    }
    sb_puts(&details, "]");

    int saved = 0;
    if (!preview) {
        state_lock();
        disk_list_t *final_list = disk_scan(ctx->settings.payload_dir);
        for (int i = 0; i < ctx->repo_count; i++)
            ctx->repos[i].has_update = repo_update_available(final_list, &ctx->repos[i]);
        disk_free(final_list);
        saved = state_save_locked(ctx);
        state_unlock();

        ps5_notify(ctx, "Update All: %d payload(s) updated, %d up to date, %d skipped, %d failed",
                   total.updated, total.up_to_date, total.skipped, total.failed);
    }

    strbuf_t sb;
    sb_init(&sb);
    if (preview) {
        sb_printf(&sb, "{\"ok\":true,\"preview\":true,\"would_update\":%d,\"rar_count\":%d,\"rar_assets\":[",
                  total.updated, g_preview_rar_count);
        if (g_preview_rar.data) sb_append(&sb, g_preview_rar.data, g_preview_rar.len);
        sb_puts(&sb, "]");
        sb_puts(&sb, ",\"results\":");
        sb_append(&sb, details.data, details.len);
        sb_puts(&sb, "}");
        send_json(fd, 200, "OK", &sb);
        sb_free(&sb);
        sb_free(&details);
        free(processed.items);
        free(snap); free(current); free(rel); free(w); free(rr);
        g_update_preview = false;
        pthread_mutex_unlock(&g_update_all_mu);
        return;
    }
    sb_printf(&sb, "{\"ok\":true,\"updated\":%d,\"up_to_date\":%d,\"skipped\":%d,\"failed\":%d",
              total.updated, total.up_to_date, total.skipped, total.failed);
    if (saved != 0) kv(&sb, "warning", "Could not save the final state to the PS5");
    sb_puts(&sb, ",\"results\":");
    sb_append(&sb, details.data, details.len);
    sb_puts(&sb, "}");
    send_json(fd, 200, "OK", &sb);
    sb_free(&sb);
    sb_free(&details);
    free(processed.items);
    free(snap); free(current); free(rel); free(w); free(rr);
    g_update_preview = false;
        pthread_mutex_unlock(&g_update_all_mu);
}
