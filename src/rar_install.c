#include "app.h"
#include "rar_extract.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define RAR_DOWNLOAD_MAX_BYTES ((int64_t)256 * 1024 * 1024)

bool asset_is_rar(const char *name) {
    return name && str_ends_with_ci(name, ".rar");
}

void asset_elf_name(const char *asset, char *out, size_t sz) {
    snprintf(out, sz, "%s", asset ? asset : "");
    size_t n = strlen(out);
    if (n >= 4 && asset_is_rar(out)) memcpy(out + n - 4, ".elf", 4);
}

static bool copy_file(const char *src, const char *dst) {
    FILE *in = fopen(src, "rb");
    if (!in) return false;
    FILE *out = fopen(dst, "wb");
    if (!out) {
        fclose(in);
        return false;
    }
    char buf[65536];
    bool ok = true;
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), in)) > 0) {
        if (fwrite(buf, 1, n, out) != n) { ok = false; break; }
    }
    if (ferror(in)) ok = false;
    if (fclose(out) != 0) ok = false;
    fclose(in);
    if (!ok) unlink(dst);
    return ok;
}

int rar_download_and_install(app_ctx_t *ctx, const char *download_url, const char *asset_name,
                            const char *dest_dir, const char *dest_name,
                            int64_t *out_bytes, char *err, size_t err_sz) {
    err[0] = '\0';
    char data_dir[512];
    state_lock();
    snprintf(data_dir, sizeof(data_dir), "%s", ctx->data_dir);
    state_unlock();

    char root[700], work[800], rar_path[900], extract_dir[900];
    snprintf(root, sizeof(root), "%s/rar-tmp", data_dir);
    if (mkdir_p(data_dir) != 0 || mkdir_p(root) != 0) {
        snprintf(err, err_sz, "Cannot create temporary folder %s: %s", root, strerror(errno));
        return -1;
    }
    /* Remove leftovers from an interrupted earlier extraction. */
    rar_remove_tree(root);
    if (mkdir_p(root) != 0) {
        snprintf(err, err_sz, "Cannot create temporary folder %s: %s", root, strerror(errno));
        return -1;
    }
    snprintf(work, sizeof(work), "%s/job", root);
    snprintf(rar_path, sizeof(rar_path), "%s/download.rar", work);
    snprintf(extract_dir, sizeof(extract_dir), "%s/extract", work);
    if (mkdir(work, 0700) != 0 || mkdir(extract_dir, 0700) != 0) {
        snprintf(err, err_sz, "Cannot create temporary folder %s: %s", work, strerror(errno));
        rar_remove_tree(root);
        return -1;
    }

    if (ctx) snprintf(ctx->progress.filename, sizeof(ctx->progress.filename), "%s", asset_name ? asset_name : "download.rar");
    int64_t dl_bytes = 0;
    if (gh_download_file(ctx, download_url, rar_path, RAR_DOWNLOAD_MAX_BYTES, &dl_bytes, err, err_sz) != 0) {
        rar_remove_tree(root);
        return -1;
    }
    log_msg("INFO", "Downloaded RAR %s (%lld bytes)", asset_name ? asset_name : "", (long long)dl_bytes);

    if (ctx) snprintf(ctx->progress.status, sizeof(ctx->progress.status), "Extracting RAR...");
    char xerr[300] = {0};
    int xrc = rar_extract_archive(rar_path, extract_dir, xerr, sizeof(xerr));
    /* The .rar is deleted as soon as extraction finishes, success or failure. */
    if (unlink(rar_path) != 0 && errno != ENOENT)
        log_msg("WARN", "Could not delete temporary RAR %s: %s", rar_path, strerror(errno));
    else
        log_msg("INFO", "Deleted temporary RAR %s", rar_path);
    if (xrc != 0) {
        rar_remove_tree(root);
        snprintf(err, err_sz, "Could not extract %s: %s. The RAR and all extracted files were deleted.",
                 asset_name ? asset_name : "RAR archive", xerr[0] ? xerr : "extraction failed");
        if (ctx) {
            ctx->progress.active = false;
            snprintf(ctx->progress.status, sizeof(ctx->progress.status), "Failed");
        }
        log_msg("ERROR", "%s", err);
        return -1;
    }

    char stem[300] = {0};
    if (asset_name) {
        const char *base = strrchr(asset_name, '/');
        snprintf(stem, sizeof(stem), "%s", base ? base + 1 : asset_name);
        size_t n = strlen(stem);
        if (n >= 4 && asset_is_rar(stem)) stem[n - 4] = '\0';
    }
    char found[1400];
    int count = 0;
    rar_find_elf(extract_dir, stem, found, sizeof(found), &count);
    if (count == 0) {
        rar_remove_tree(root);
        snprintf(err, err_sz, "No .elf file was found inside %s. The RAR and all extracted files were deleted.",
                 asset_name ? asset_name : "the RAR archive");
        log_msg("WARN", "%s", err);
        ps5_notify(ctx, "Slop ELF Updater: no .elf found in %s. All extracted files were deleted.",
                   asset_name ? asset_name : "the RAR archive");
        if (ctx) {
            ctx->progress.active = false;
            snprintf(ctx->progress.status, sizeof(ctx->progress.status), "No ELF in RAR");
        }
        return -1;
    }
    if (count > 1)
        log_msg("INFO", "RAR %s contains %d ELF files; using %s", asset_name ? asset_name : "", count, found);

    if (mkdir_p(dest_dir) != 0) {
        rar_remove_tree(root);
        snprintf(err, err_sz, "Cannot create payload directory %s: %s", dest_dir, strerror(errno));
        return -1;
    }
    char tmp_path[1200], final_path[1200];
    snprintf(tmp_path, sizeof(tmp_path), "%s/.%s.tmp", dest_dir, dest_name);
    snprintf(final_path, sizeof(final_path), "%s/%s", dest_dir, dest_name);
    bool copied = copy_file(found, tmp_path);
    struct stat st;
    if (!copied || stat(found, &st) != 0) {
        unlink(tmp_path);
        rar_remove_tree(root);
        snprintf(err, err_sz, "Could not copy the extracted ELF into %s", dest_dir);
        return -1;
    }
    int64_t bytes = (int64_t)st.st_size;
    /* Delete the temp extraction directory and every non-ELF extracted file. */
    rar_remove_tree(root);
    if (rename(tmp_path, final_path) != 0) {
        snprintf(err, err_sz, "Failed to move %s to %s: %s", tmp_path, final_path, strerror(errno));
        unlink(tmp_path);
        return -1;
    }
    if (out_bytes) *out_bytes = bytes;
    if (ctx) {
        ctx->progress.active = false;
        ctx->progress.downloaded = bytes;
        ctx->progress.total = bytes;
        snprintf(ctx->progress.status, sizeof(ctx->progress.status), "Installed %s", dest_name);
    }
    log_msg("INFO", "Installed ELF %s (%lld bytes) extracted from RAR %s", final_path, (long long)bytes,
            asset_name ? asset_name : "");
    return 0;
}
