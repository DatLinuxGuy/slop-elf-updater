#include "disk.h"
#include "json.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <openssl/evp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

const char *disk_pm_root(void) {
#ifndef __PROSPERO__
    const char *e = getenv("PAYLOAD_UPDATER_TEST_PM_ROOT");
    if (e && *e) return e;
#endif
    return PM_DEFAULT_DIR;
}

const char *disk_default_dir(void) {
#ifdef __PROSPERO__
    return PM_DEFAULT_DIR;
#else
    const char *e = getenv("PAYLOAD_UPDATER_TEST_PM_ROOT");
    if (e && *e) return e;
    return PM_DEFAULT_DIR;
#endif
}

static bool same_dir(const char *a, const char *b) {
    size_t la = strlen(a), lb = strlen(b);
    while (la > 1 && a[la - 1] == '/') la--;
    while (lb > 1 && b[lb - 1] == '/') lb--;
    return la == lb && strncmp(a, b, la) == 0;
}

disk_mode_t disk_mode(const char *dir) {
    const char *root = disk_pm_root();
    if (same_dir(dir, root)) return DISK_PM_ROOT;
    char sub[600];
    snprintf(sub, sizeof(sub), "%s/local", root);
    if (same_dir(dir, sub)) return DISK_PM_SUBROOT;
    snprintf(sub, sizeof(sub), "%s/repo", root);
    if (same_dir(dir, sub)) return DISK_PM_SUBROOT;
    return DISK_FLAT;
}

const char *disk_base(const char *path) {
    const char *p = strrchr(path, '/');
    return p ? p + 1 : path;
}

void disk_full(const char *dir, const char *rel, char *out, size_t sz) {
    size_t n = strlen(dir);
    while (n > 1 && dir[n - 1] == '/') n--;
    snprintf(out, sz, "%.*s/%s", (int)n, dir, rel);
}

void disk_ensure_dirs(const char *dir) {
    mkdir_p(dir);
    disk_mode_t m = disk_mode(dir);
    char sub[600];
    if (m == DISK_PM_ROOT) {
        disk_full(dir, "local", sub, sizeof(sub));
        mkdir_p(sub);
    }
}

static void parent_of(const char *path, char *out, size_t sz) {
    const char *p = strrchr(path, '/');
    if (!p) { out[0] = '\0'; return; }
    snprintf(out, sz, "%.*s", (int)(p - path), path);
}

typedef struct {
    char text[256];
} token_t;

typedef struct {
    char *tokens[96];
    int count;
    char storage[256];
} tokens_t;

static bool version_token(const char *s) {
    if (*s == 'v' || *s == 'V') s++;
    return isdigit((unsigned char)*s) != 0;
}

/* A numeric version token: 1, 01, v1. The input is split on dots as well. */
static bool is_version(const char *s) {
    if (!version_token(s)) return false;
    if (*s == 'v' || *s == 'V') s++;
    for (; *s; s++) if (!isdigit((unsigned char)*s)) return false;
    return true;
}

static void tokenize(const char *name, tokens_t *t, bool strip_ext) {
    memset(t, 0, sizeof(*t));
    snprintf(t->storage, sizeof(t->storage), "%s", disk_base(name ? name : ""));
    size_t n = strlen(t->storage);
    if (strip_ext && (str_ends_with_ci(t->storage, ".elf") || str_ends_with_ci(t->storage, ".rar")))
        t->storage[n - 4] = '\0';
    char *p = t->storage;
    while (*p && t->count < 96) {
        while (*p && !isalnum((unsigned char)*p)) p++;
        if (!*p) break;
        t->tokens[t->count++] = p;
        while (*p && isalnum((unsigned char)*p)) {
            *p = (char)tolower((unsigned char)*p);
            p++;
        }
        if (*p) *p++ = '\0';
    }
}

static bool beta_suffix(const char *s) {
    return strcmp(s, "beta") == 0 || strcmp(s, "alpha") == 0 || strcmp(s, "rc") == 0 ||
           (strncmp(s, "beta", 4) == 0 && isdigit((unsigned char)s[4])) ||
           (strncmp(s, "rc", 2) == 0 && isdigit((unsigned char)s[2]));
}

static bool release_version_token(const char *s);

void disk_family(const char *name, char *out, size_t sz) {
    tokens_t t;
    tokenize(name, &t, true);
    int start = 0, end = t.count;
    while (start < end && (strcmp(t.tokens[start], "ps5") == 0 || strcmp(t.tokens[start], "ps4") == 0)) start++;
    while (end > start && (strcmp(t.tokens[end - 1], "ps5") == 0 || strcmp(t.tokens[end - 1], "ps4") == 0)) end--;

    size_t j = 0;
    bool in_version = false;
    if (sz) out[0] = '\0';
    for (int i = start; i < end; i++) {
        const char *s = t.tokens[i];
        if (strcmp(s, "ps5") == 0 || strcmp(s, "ps4") == 0) continue;
        if (release_version_token(s)) { in_version = true; continue; }
        if (in_version && beta_suffix(s)) continue;
        in_version = false;
        for (; *s && j + 1 < sz; s++) out[j++] = *s;
    }
    if (sz) out[j] = '\0';

    /* Common aliases for FG NG. Keep the lsfg4 variant distinct. */
    if (strcmp(out, "framegenerationng") == 0) snprintf(out, sz, "fgng");
}

void disk_version(const char *name, char *out, size_t sz) {
    tokens_t t;
    tokenize(name, &t, true);
    if (sz) out[0] = '\0';
    size_t j = 0;
    bool found = false;
    for (int i = 0; i < t.count; i++) {
        const char *s = t.tokens[i];
        if (strcmp(s, "ps5") == 0 || strcmp(s, "ps4") == 0) {
            if (found) break;
            continue;
        }
        if (release_version_token(s)) {
            if (*s == 'v' || *s == 'r') s++;
            if (found && j + 1 < sz) out[j++] = '.';
            found = true;
            for (; *s && j + 1 < sz; s++) out[j++] = *s;
        } else if (found) break;
    }
    if (sz) out[j] = '\0';
}

int disk_compare_versions(const char *a, const char *b) {
    while (*a || *b) {
        while (*a && !isdigit((unsigned char)*a)) a++;
        while (*b && !isdigit((unsigned char)*b)) b++;
        unsigned long long x = 0, y = 0;
        while (isdigit((unsigned char)*a)) { x = x * 10 + (unsigned)(*a++ - '0'); }
        while (isdigit((unsigned char)*b)) { y = y * 10 + (unsigned)(*b++ - '0'); }
        if (x < y) return -1;
        if (x > y) return 1;
    }
    return 0;
}

static bool same_family(const char *a, const char *b) {
    if (!a || !*a || !b || !*b) return false;
    char x[256], y[256];
    disk_family(a, x, sizeof(x));
    disk_family(b, y, sizeof(y));
    return x[0] && strcmp(x, y) == 0;
}

bool disk_match_asset(const disk_file_t *f, const char *asset, const char *repo) {
    (void)repo;
    if (!f || !asset || !*asset) return false;
    if (strcasecmp(disk_base(f->rel), disk_base(asset)) == 0) return true;
    if (same_family(f->rel, asset)) return true;

    return false;
}

bool disk_match_repo(const disk_file_t *f, const tracked_repo_t *r) {
    if (!f || !r) return false;
    if (f->meta_repo[0] && strcasecmp(f->meta_repo, r->full_name) == 0) return true;
    if (!f->meta_repo[0] && disk_same_qssr_build(r->full_name, f->rel, "VI-QSSR-fgng-b28.elf"))
        return true;
    if (r->installed_file[0]) {
        if (strcasecmp(f->rel, r->installed_file) == 0 ||
            strcasecmp(disk_base(f->rel), disk_base(r->installed_file)) == 0) return true;
        if (same_family(f->rel, r->installed_file)) return true;
    }
    if (r->installed_asset[0] && same_family(f->rel, r->installed_asset)) return true;

    const char *repo = disk_base(r->full_name);
    if (same_family(f->rel, repo)) return true;
    if (same_family(f->meta_id, repo) || same_family(f->meta_name, repo)) return true;

    /* Match asset families remembered from the last fetched release. */
    if (r->asset_families[0]) {
        char fam[256];
        disk_family(f->rel, fam, sizeof(fam));
        const char *p = r->asset_families;
        while (*p && fam[0]) {
            const char *end = strchr(p, ',');
            size_t n = end ? (size_t)(end - p) : strlen(p);
            if (n == strlen(fam) && strncmp(p, fam, n) == 0) return true;
            if (!end) break;
            p = end + 1;
        }
    }

    if (strcasecmp(r->full_name, "Swordpdf/ps5-fgng") == 0) {
        char fam[256];
        disk_family(f->rel, fam, sizeof(fam));
        if (strcmp(fam, "fgng") == 0 || strncmp(fam, "fgnglsfg", 8) == 0) return true;
    }
    return false;
}

static json_val_t *read_json_file(const char *path) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return NULL; }
    long n = ftell(fp);
    if (n <= 0 || n > 1024 * 1024) { fclose(fp); return NULL; }
    rewind(fp);
    char *buf = (char *)malloc((size_t)n + 1);
    if (!buf) { fclose(fp); return NULL; }
    size_t got = fread(buf, 1, (size_t)n, fp);
    fclose(fp);
    buf[got] = '\0';
    json_val_t *v = json_parse(buf);
    free(buf);
    return v;
}

/* Recognize the FGNG build names published by princ3-ali/VI.QSSR.
 * Older builds (fgng27) used a different release-tag scheme, so only the
 * -b<number> form is converted into a displayable release version. */
static bool qssr_fgng_build(const char *name) {
    const char *s = disk_base(name);
    if (strncasecmp(s, "VI-QSSR-fgng-b", 14) == 0) s += 14;
    else if (strncasecmp(s, "VI.QSSR-fgng", 12) == 0) {
        s += 12;
        if (strncasecmp(s, "-b", 2) == 0) s += 2;
    } else return false;
    if (!isdigit((unsigned char)*s)) return false;
    while (isdigit((unsigned char)*s)) s++;
    return strcasecmp(s, ".elf") == 0;
}

bool disk_same_qssr_build(const char *repo, const char *a, const char *b) {
    return repo && a && b && strcasecmp(repo, "princ3-ali/VI.QSSR") == 0 &&
           qssr_fgng_build(a) && qssr_fgng_build(b);
}

void disk_qssr_build(const char *name, char *out, size_t sz) {
    if (!sz) return;
    out[0] = '\0';
    const char *s = disk_base(name);
    const char *digits = NULL;
    if (strncasecmp(s, "VI-QSSR-fgng-b", 14) == 0) digits = s + 14;
    else if (strncasecmp(s, "VI.QSSR-fgng-b", 14) == 0) digits = s + 14;
    if (!digits || !qssr_fgng_build(name)) return;
    size_t n = 0;
    while (isdigit((unsigned char)digits[n])) n++;
    if (n > 10) return;
    snprintf(out, sz, "v%.*s.0", (int)n, digits);
}

static void add_file(disk_list_t *list, const char *dir, const char *rel) {
    char full[1200];
    disk_full(dir, rel, full, sizeof(full));
    struct stat st;
    if (lstat(full, &st) != 0 || !S_ISREG(st.st_mode)) return;
    if (list->count >= 1024) return;
    if (list->count == list->cap) {
        size_t cap = list->cap ? list->cap * 2 : 32;
        disk_file_t *ni = (disk_file_t *)realloc(list->items, cap * sizeof(*ni));
        if (!ni) { list->failed = true; return; }
        list->items = ni;
        list->cap = cap;
    }
    disk_file_t *f = &list->items[list->count++];
    memset(f, 0, sizeof(*f));
    snprintf(f->rel, sizeof(f->rel), "%s", rel);
    f->size = (int64_t)st.st_size;
    f->mtime = st.st_mtime;
    disk_version(rel, f->version, sizeof(f->version));
    disk_qssr_build(rel, f->build_version, sizeof(f->build_version));
}

static void scan_files(disk_list_t *list, const char *dir, const char *sub, json_val_t *meta) {
    char full[1200];
    if (sub[0]) disk_full(dir, sub, full, sizeof(full));
    else snprintf(full, sizeof(full), "%s", dir);
    DIR *d = opendir(full);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.' || !str_ends_with_ci(e->d_name, ".elf")) continue;
        char rel[DISK_PATH_LEN];
        int n = sub[0] ? snprintf(rel, sizeof(rel), "%s/%s", sub, e->d_name)
                       : snprintf(rel, sizeof(rel), "%s", e->d_name);
        if (n < 0 || (size_t)n >= sizeof(rel)) continue;
        size_t before = list->count;
        add_file(list, dir, rel);
        if (meta && list->count > before) {
            disk_file_t *f = &list->items[list->count - 1];
            const char *mf = json_get_str(meta, "filename", "");
            if (!mf[0] || strcmp(mf, e->d_name) == 0) {
                const char *v = json_get_str(meta, "version", "");
                if (v[0]) {
                    char parsed[128];
                    disk_version(v, parsed, sizeof(parsed));
                    if (parsed[0]) snprintf(f->version, sizeof(f->version), "%s", parsed);
                }
                snprintf(f->meta_id, sizeof(f->meta_id), "%s", json_get_str(meta, "id", ""));
                snprintf(f->meta_name, sizeof(f->meta_name), "%.127s", json_get_str(meta, "name", ""));
                const char *keys[] = {"url", "source", "source_direct", "origin_detail"};
                for (size_t k = 0; k < sizeof(keys) / sizeof(keys[0]); k++) {
                    const char *u = json_get_str(meta, keys[k], "");
                    if (strncasecmp(u, "https://github.com/", 19) == 0 ||
                        strncasecmp(u, "https://www.github.com/", 23) == 0) {
                        char owner[128], repo[128];
                        if (parse_github_repo(u, owner, sizeof(owner), repo, sizeof(repo))) {
                            snprintf(f->meta_repo, sizeof(f->meta_repo), "%s/%s", owner, repo);
                            break;
                        }
                    }
                }
            }
        }
    }
    closedir(d);
}

static bool real_dir(const char *dir, const char *rel) {
    char full[1200];
    disk_full(dir, rel, full, sizeof(full));
    struct stat st;
    return lstat(full, &st) == 0 && S_ISDIR(st.st_mode);
}

static void scan_slots(disk_list_t *list, const char *dir, const char *parent) {
    char full[1200];
    disk_full(dir, parent, full, sizeof(full));
    DIR *d = opendir(full);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        char rel[DISK_PATH_LEN];
        int n = parent[0] ? snprintf(rel, sizeof(rel), "%s/%s", parent, e->d_name)
                          : snprintf(rel, sizeof(rel), "%s", e->d_name);
        if (n < 0 || (size_t)n >= sizeof(rel) || !real_dir(dir, rel)) continue;
        char mp[1200];
        disk_full(dir, rel, mp, sizeof(mp));
        size_t l = strlen(mp);
        if (l + 11 >= sizeof(mp)) continue;
        memcpy(mp + l, "/meta.json", 11);
        json_val_t *meta = read_json_file(mp);
        scan_files(list, dir, rel, meta);
        json_free(meta);
    }
    closedir(d);
}

static int cmp_disk(const void *a, const void *b) {
    return strcasecmp(((const disk_file_t *)a)->rel, ((const disk_file_t *)b)->rel);
}

disk_list_t *disk_scan(const char *dir) {
    disk_list_t *list = (disk_list_t *)calloc(1, sizeof(*list));
    if (!list) return NULL;
    disk_mode_t mode = disk_mode(dir);
    if (mode == DISK_FLAT) {
        scan_files(list, dir, "", NULL);
    } else if (mode == DISK_PM_ROOT) {
        if (real_dir(dir, "local")) scan_slots(list, dir, "local");
        if (real_dir(dir, "repo")) scan_slots(list, dir, "repo");
    } else {
        scan_slots(list, dir, "");
    }
    if (list->count > 1) qsort(list->items, list->count, sizeof(*list->items), cmp_disk);
    return list;
}

void disk_free(disk_list_t *list) {
    if (!list) return;
    free(list->items);
    free(list);
}

/* Same naming convention as Payload Manager's slot_local_key(), with variant suffixes retained. */
static void slot_key(const char *filename, char *out, size_t sz) {
    char clean[256];
    snprintf(clean, sizeof(clean), "%s", disk_base(filename));
    size_t n = strlen(clean);
    if (str_ends_with_ci(clean, ".elf")) { clean[n - 4] = '\0'; n -= 4; }

    char tmp[256];
    size_t j = 0;
    size_t i = 0;
    while (i < n) {
        size_t start = i;
        while (i < n && clean[i] != '-' && clean[i] != '_' && clean[i] != '.' && clean[i] != ' ') i++;
        char tok[256];
        snprintf(tok, sizeof(tok), "%.*s", (int)(i - start), clean + start);
        for (char *p = tok; *p; p++) *p = (char)tolower((unsigned char)*p);
        if (tok[0] && !(start > 0 && is_version(tok))) {
            if (j && tmp[j - 1] != '-') tmp[j++] = '-';
            for (char *p = tok; *p && j + 1 < sizeof(tmp); p++) {
                if (isalnum((unsigned char)*p)) tmp[j++] = *p;
            }
        }
        if (i < n) i++;
    }
    tmp[j] = '\0';
    if (j >= 4 && strcmp(tmp + j - 4, "-ps5") == 0) tmp[j - 4] = '\0';
    else if (j >= 4 && strcmp(tmp + j - 4, "-ps4") == 0) tmp[j - 4] = '\0';
    if (!tmp[0]) strcpy(tmp, "payload");
    snprintf(out, sz, "%.100s", tmp);
}

int disk_prepare_destination(const char *dir, const disk_list_t *list, const char *asset,
                             const char *target, const char *repo, bool replace,
                             char *rel, size_t sz, bool *created_dir) {
    *created_dir = false;
    disk_ensure_dirs(dir);
    const disk_file_t *existing = NULL;
    if (list) {
        /* Exact filename takes priority, then the same payload family. */
        for (size_t i = 0; i < list->count; i++) {
            const disk_file_t *f = &list->items[i];
            if (strcasecmp(disk_base(f->rel), target) == 0 &&
                (!(repo && *repo) || !f->meta_repo[0] || strcasecmp(repo, f->meta_repo) == 0)) {
                existing = f;
                break;
            }
        }
        if (!existing && replace) {
            for (size_t i = 0; i < list->count; i++) {
                if (disk_match_asset(&list->items[i], asset, repo) ||
                    (disk_same_qssr_build(repo, list->items[i].rel, asset) &&
                     (!list->items[i].meta_repo[0] || strcasecmp(repo, list->items[i].meta_repo) == 0))) {
                    existing = &list->items[i];
                    break;
                }
            }
        }
    }

    disk_mode_t mode = disk_mode(dir);
    if (mode == DISK_FLAT) {
        if (existing && replace) {
            char old[1200];
            disk_full(dir, existing->rel, old, sizeof(old));
            /* Reuse the existing spelling for a case-insensitive exact match. */
            if (strcasecmp(existing->rel, target) == 0) {
                snprintf(rel, sz, "%s", existing->rel);
                return 0;
            }
        } else if (existing && !replace) {
            snprintf(rel, sz, "%s", target);
            char full[1200];
            disk_full(dir, rel, full, sizeof(full));
            struct stat st;
            if (lstat(full, &st) == 0) {
                for (int k = 2; k < 1000; k++) {
                    char stem[256];
                    snprintf(stem, sizeof(stem), "%s", target);
                    size_t l = strlen(stem);
                    if (str_ends_with_ci(stem, ".elf")) stem[l - 4] = '\0';
                    snprintf(rel, sz, "%.230s-copy%d.elf", stem, k);
                    disk_full(dir, rel, full, sizeof(full));
                    if (lstat(full, &st) != 0) break;
                }
            }
            return 0;
        }
        /* If a different file already has the target name, don't overwrite it. */
        snprintf(rel, sz, "%s", target);
        if (list) {
            for (size_t i = 0; i < list->count; i++) {
                const disk_file_t *f = &list->items[i];
                if (strcasecmp(f->rel, target) == 0 && repo && *repo && f->meta_repo[0] &&
                    strcasecmp(repo, f->meta_repo) != 0) return -1;
            }
        }
        return 0;
    }

    if (existing && replace) {
        char parent[DISK_PATH_LEN];
        parent_of(existing->rel, parent, sizeof(parent));
        const char *name = strcasecmp(disk_base(existing->rel), target) == 0 ? disk_base(existing->rel) : target;
        int n = snprintf(rel, sz, "%s/%s", parent, name);
        if (n < 0 || (size_t)n >= sz) return -1;
        char full[1200];
        struct stat st;
        disk_full(dir, rel, full, sizeof(full));
        if (strcmp(rel, existing->rel) != 0 && lstat(full, &st) == 0) return -1;
        return 0;
    }

    char key[128];
    slot_key(target, key, sizeof(key));
    const char *prefix = mode == DISK_PM_ROOT ? "local/" : "";
    for (int k = 1; k < 1000; k++) {
        char slot[DISK_PATH_LEN], full[1200];
        if (k == 1) snprintf(slot, sizeof(slot), "%s%s", prefix, key);
        else snprintf(slot, sizeof(slot), "%s%s-%d", prefix, key, k);
        disk_full(dir, slot, full, sizeof(full));
        struct stat st;
        if (lstat(full, &st) == 0) continue;
        if (mkdir(full, 0777) != 0) {
            if (errno == EEXIST) continue;
            return -1;
        }
        *created_dir = true;
        int n = snprintf(rel, sz, "%s/%s", slot, target);
        if (n < 0 || (size_t)n >= sz) {
            rmdir(full);
            *created_dir = false;
            return -1;
        }
        return 0;
    }
    return -1;
}

static void serialize(strbuf_t *sb, const json_val_t *v) {
    if (!v) { sb_puts(sb, "null"); return; }
    switch (v->type) {
        case JSON_NULL: sb_puts(sb, "null"); break;
        case JSON_BOOL: sb_puts(sb, v->u.b ? "true" : "false"); break;
        case JSON_NUMBER: sb_printf(sb, "%.17g", v->u.num); break;
        case JSON_STRING: sb_append_json_str(sb, v->u.str); break;
        case JSON_ARRAY:
            sb_puts(sb, "[");
            for (size_t i = 0; i < v->u.arr.len; i++) {
                if (i) sb_puts(sb, ",");
                serialize(sb, v->u.arr.items[i]);
            }
            sb_puts(sb, "]");
            break;
        case JSON_OBJECT:
            sb_puts(sb, "{");
            for (size_t i = 0; i < v->u.obj.len; i++) {
                if (i) sb_puts(sb, ",");
                sb_append_json_str(sb, v->u.obj.kvs[i].key);
                sb_puts(sb, ":");
                serialize(sb, v->u.obj.kvs[i].val);
            }
            sb_puts(sb, "}");
            break;
    }
}

static void field(strbuf_t *sb, const char *key, const char *value) {
    sb_puts(sb, ",");
    sb_append_json_str(sb, key);
    sb_puts(sb, ":");
    sb_append_json_str(sb, value ? value : "");
}

static bool file_sha256(const char *path, char out[65]) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return false;
    unsigned char *buf = (unsigned char *)malloc(16384);
    EVP_MD_CTX *c = EVP_MD_CTX_new();
    if (!buf || !c) {
        free(buf);
        EVP_MD_CTX_free(c);
        fclose(fp);
        return false;
    }
    bool ok = EVP_DigestInit_ex(c, EVP_sha256(), NULL) == 1;
    size_t n;
    while (ok && (n = fread(buf, 1, 16384, fp)) > 0)
        ok = EVP_DigestUpdate(c, buf, n) == 1;
    if (ferror(fp)) ok = false;
    unsigned char hash[EVP_MAX_MD_SIZE];
    unsigned int len = 0;
    if (ok) ok = EVP_DigestFinal_ex(c, hash, &len) == 1 && len == 32;
    if (ok) {
        for (unsigned int i = 0; i < len; i++) sprintf(out + i * 2, "%02x", hash[i]);
        out[64] = '\0';
    }
    EVP_MD_CTX_free(c);
    free(buf);
    fclose(fp);
    return ok;
}

int disk_write_metadata(const char *dir, const char *rel, const char *tag, const char *repo) {
    if (disk_mode(dir) == DISK_FLAT || !strchr(rel, '/')) return 0;
    char *paths = (char *)calloc(4, 1200);
    if (!paths) return -1;
    char *mp = paths, *tmp = paths + 1200, *full = paths + 2400, *slot = paths + 3600;
    const char *slash = strrchr(rel, '/');
    char parent[DISK_PATH_LEN];
    snprintf(parent, sizeof(parent), "%.*s", (int)(slash - rel), rel);
    disk_full(dir, parent, slot, 1200);
    snprintf(mp, 1200, "%.1100s/meta.json", slot);
    snprintf(tmp, 1200, "%.1100s/.meta-updater.tmp", slot);
    disk_full(dir, rel, full, 1200);

    json_val_t *old = read_json_file(mp);
    strbuf_t sb;
    sb_init(&sb);
    char now[64], hash[65] = {0};
    iso_now(now, sizeof(now));
    file_sha256(full, hash);

    const char *kind = json_get_str(old, "kind", "");
    if ((!kind[0]) && (strstr(rel, "repo/") == rel)) kind = "repo";
    if (!kind[0]) kind = "local";

    sb_puts(&sb, "{\"schema\":2");
    field(&sb, "kind", kind);
    field(&sb, "filename", disk_base(rel));
    field(&sb, "installed_at", now);
    if (old && old->type == JSON_OBJECT) {
        for (size_t i = 0; i < old->u.obj.len; i++) {
            const char *k = old->u.obj.kvs[i].key;
            if (!strcmp(k, "schema") || !strcmp(k, "kind") || !strcmp(k, "filename") ||
                !strcmp(k, "installed_at") || !strcmp(k, "version") || !strcmp(k, "checksum")) continue;
            sb_puts(&sb, ",");
            sb_append_json_str(&sb, k);
            sb_puts(&sb, ":");
            serialize(&sb, old->u.obj.kvs[i].val);
        }
    } else {
        field(&sb, "origin", "web_upload");
        if (repo && *repo) {
            char url[320];
            snprintf(url, sizeof(url), "https://github.com/%s", repo);
            field(&sb, "origin_detail", url);
        } else {
            field(&sb, "origin_detail", "Slop ELF Updater");
        }
    }
    char version[128] = {0};
    if (tag && *tag) snprintf(version, sizeof(version), "%s", tag);
    else disk_version(rel, version, sizeof(version));
    field(&sb, "version", version);
    if (hash[0] && (!strcmp(kind, "repo"))) field(&sb, "checksum", hash);
    sb_puts(&sb, "}\n");
    json_free(old);

    int rc = -1;
    FILE *fp = fopen(tmp, "wb");
    if (fp) {
        size_t w = fwrite(sb.data, 1, sb.len, fp);
        int closed = fclose(fp);
        if (w == sb.len && closed == 0 && rename(tmp, mp) == 0) rc = 0;
        else unlink(tmp);
    }
    sb_free(&sb);
    free(paths);
    if (rc != 0) log_msg("WARN", "Could not write Payload Manager metadata for %s", rel);
    return rc;
}

void disk_remove(const char *dir, const char *rel) {
    char full[1200];
    disk_full(dir, rel, full, sizeof(full));
    unlink(full);
}

/* Public helper for removing a file and cleaning up its now-empty Payload Manager slot. */
static void remove_empty_slot(const char *dir, const char *rel) {
    if (disk_mode(dir) == DISK_FLAT || !strchr(rel, '/')) return;
    char parent[DISK_PATH_LEN], full[1200];
    parent_of(rel, parent, sizeof(parent));
    disk_full(dir, parent, full, sizeof(full));
    DIR *d = opendir(full);
    if (!d) return;

    char remaining_payload[256] = {0};
    bool other_files = false;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        const char *n = e->d_name;
        if (!strcmp(n, ".") || !strcmp(n, "..") || !strcmp(n, "meta.json")) continue;
        if (n[0] != '.' && (str_ends_with_ci(n, ".elf") || str_ends_with_ci(n, ".bin"))) {
            if (!remaining_payload[0]) snprintf(remaining_payload, sizeof(remaining_payload), "%s", n);
            other_files = true;
            continue;
        }
        /* Remove only temporary files created by this updater. */
        size_t len = strlen(n);
        if (!strcmp(n, ".meta-updater.tmp") || !strcmp(n, ".copy-updater.tmp") ||
            (n[0] == '.' && len > 9 && str_ends_with_ci(n, ".elf.tmp"))) {
            char temp[1500];
            snprintf(temp, sizeof(temp), "%s/%s", full, n);
            if (unlink(temp) == 0) continue;
        }
        other_files = true;
    }
    closedir(d);

    char meta[1300];
    snprintf(meta, sizeof(meta), "%s/meta.json", full);
    if (!remaining_payload[0]) {
        if (unlink(meta) != 0 && errno != ENOENT)
            log_msg("WARN", "Could not remove Payload Manager metadata %s: %s", meta, strerror(errno));
        if (!other_files) {
            if (rmdir(full) != 0 && errno != ENOENT)
                log_msg("WARN", "Could not remove empty Payload Manager folder %s: %s", full, strerror(errno));
        }
    } else {
        json_val_t *m = read_json_file(meta);
        if (m && strcmp(json_get_str(m, "filename", ""), disk_base(rel)) == 0) {
            char next[DISK_PATH_LEN];
            int n = snprintf(next, sizeof(next), "%s/%s", parent, remaining_payload);
            if (n > 0 && (size_t)n < sizeof(next)) disk_write_metadata(dir, next, "", "");
        }
        json_free(m);
    }
}

/* Removes a payload and cleans up its Payload Manager slot when empty. */
int disk_delete_payload(const char *dir, const char *rel) {
    char full[1200];
    disk_full(dir, rel, full, sizeof(full));
    if (unlink(full) != 0) return -1;
    remove_empty_slot(dir, rel);
    return 0;
}

bool disk_resolve_existing(const char *dir, const char *name, char *out, size_t sz, char *rel, size_t relsz) {
    disk_list_t *list = disk_scan(dir);
    if (!list) return false;
    const disk_file_t *found = NULL;
    for (size_t i = 0; i < list->count; i++) {
        if (strcmp(list->items[i].rel, name) == 0) { found = &list->items[i]; break; }
    }
    if (!found && !strchr(name, '/')) {
        /* Backward compatibility for older clients that send only a basename. */
        for (size_t i = 0; i < list->count; i++) {
            if (strcmp(disk_base(list->items[i].rel), name) == 0) {
                if (found) { found = NULL; break; }
                found = &list->items[i];
            }
        }
    }
    if (found) {
        disk_full(dir, found->rel, out, sz);
        if (rel) snprintf(rel, relsz, "%s", found->rel);
    }
    disk_free(list);
    return found != NULL;
}

int disk_copy_into(const char *source, const char *dir, const char *filename,
                   const char *tag, const char *repo, char *out_rel, size_t out_sz) {
    FILE *in = fopen(source, "rb");
    if (!in) return -1;
    unsigned char magic[4];
    if (fread(magic, 1, 4, in) != 4 || memcmp(magic, "\x7f" "ELF", 4) != 0) {
        fclose(in);
        return -1;
    }
    rewind(in);

    disk_list_t *list = disk_scan(dir);
    if (!list || list->failed) { disk_free(list); fclose(in); return -1; }
    for (size_t i = 0; i < list->count; i++) {
        if (disk_match_asset(&list->items[i], filename, repo)) {
            if (out_rel) snprintf(out_rel, out_sz, "%s", list->items[i].rel);
            disk_free(list);
            fclose(in);
            return 1; /* existing destination is left unchanged */
        }
    }
    char rel[DISK_PATH_LEN];
    bool created = false;
    if (disk_prepare_destination(dir, list, filename, filename, repo, true, rel, sizeof(rel), &created) != 0) {
        disk_free(list);
        fclose(in);
        return -1;
    }
    disk_free(list);
    char full[1200], tmp[1240];
    disk_full(dir, rel, full, sizeof(full));
    char parent[DISK_PATH_LEN], pfull[1200];
    parent_of(rel, parent, sizeof(parent));
    if (parent[0]) disk_full(dir, parent, pfull, sizeof(pfull));
    else snprintf(pfull, sizeof(pfull), "%s", dir);
    snprintf(tmp, sizeof(tmp), "%s/.copy-updater.tmp", pfull);

    int rc = -1;
    FILE *out = fopen(tmp, "wb");
    char *buf = (char *)malloc(16384);
    if (out && buf) {
        size_t n;
        bool ok = true;
        while ((n = fread(buf, 1, 16384, in)) > 0) {
            if (fwrite(buf, 1, n, out) != n) { ok = false; break; }
        }
        if (ferror(in)) ok = false;
        if (fclose(out) != 0) ok = false;
        out = NULL;
        if (ok && rename(tmp, full) == 0) rc = 0;
    }
    if (out) fclose(out);
    free(buf);
    fclose(in);
    if (rc != 0) {
        unlink(tmp);
        if (created) rmdir(pfull);
        return -1;
    }
    disk_write_metadata(dir, rel, tag, repo);
    if (out_rel) snprintf(out_rel, out_sz, "%s", rel);
    return 0;
}


/* Strict update key: remove release versions, but retain platform and variant tokens. */
static bool release_version_token(const char *s) {
    if (is_version(s)) return true;
    if (s[0] == 'r' && s[1]) {
        for (s++; *s; s++) if (!isdigit((unsigned char)*s)) return false;
        return true;
    }
    return false;
}

static bool lsfg_token(const char *s) {
    if (strncmp(s, "lsfg", 4) != 0) return false;
    for (s += 4; *s; s++) if (!isdigit((unsigned char)*s)) return false;
    return true;
}

static void append_key_token(char *out, size_t sz, const char *token) {
    size_t n = strlen(out);
    if (n && n + 1 < sz) out[n++] = '-';
    while (*token && n + 1 < sz) out[n++] = *token++;
    if (sz) out[n < sz ? n : sz - 1] = '\0';
}

static void strict_variant_key(const char *name, const char *repo, bool loose_lsfg, bool fg_alias,
                               char *out, size_t sz) {
    tokens_t t;
    tokenize(name, &t, true);
    char parts[256] = {0};
    bool in_version = false;
    for (int i = 0; i < t.count; i++) {
        const char *s = t.tokens[i];
        if (release_version_token(s)) { in_version = true; continue; }
        if (in_version && beta_suffix(s)) continue;
        in_version = false;
        append_key_token(parts, sizeof(parts), loose_lsfg && lsfg_token(s) ? "lsfg" : s);
    }

    if (fg_alias && repo && strcasecmp(repo, "Swordpdf/ps5-fgng") == 0) {
        const char *p = parts;
        if (strncmp(p, "ps5-", 4) == 0) p += 4;
        const char *aliases[] = {"fg-ng", "fgng", "frame-generation-ng", "framegenerationng"};
        for (size_t i = 0; i < sizeof(aliases) / sizeof(aliases[0]); i++) {
            size_t n = strlen(aliases[i]);
            if (strncmp(p, aliases[i], n) == 0 && (p[n] == '\0' || p[n] == '-')) {
                snprintf(out, sz, "fgng%s", p + n);
                return;
            }
        }
    }
    snprintf(out, sz, "%s", parts);
}

static bool has_lsfg(const char *name) {
    tokens_t t;
    tokenize(name, &t, true);
    for (int i = 0; i < t.count; i++) if (lsfg_token(t.tokens[i])) return true;
    return false;
}

/* Used only when a release contains a single renamed ELF. */
static void variant_signature(const char *name, char *out, size_t sz) {
    static const char *markers[] = {
        "lite", "debug", "dev", "test", "testing", "experimental", "nightly",
        "pro", "plus", "beta", "alpha", "ps4", "mini", "full", "legacy",
        "compat", "arm64", "x64", "x86", "usb", "internal"
    };
    tokens_t t;
    tokenize(name, &t, true);
    if (sz) out[0] = '\0';
    bool lsfg = false;
    for (int i = 0; i < t.count; i++) if (lsfg_token(t.tokens[i])) lsfg = true;
    if (lsfg) append_key_token(out, sz, "lsfg");
    for (size_t m = 0; m < sizeof(markers) / sizeof(markers[0]); m++) {
        for (int i = 0; i < t.count; i++) {
            if (strcmp(t.tokens[i], markers[m]) == 0) {
                append_key_token(out, sz, markers[m]);
                break;
            }
        }
    }
}

/* Returns asset index, -1 for no match, or -2 for an ambiguous match. */
static int select_update_asset_for_name(const char *name, const gh_release_t *rel, const char *repo) {
    if (!name || !*name) return -1;
    bool fg = repo && strcasecmp(repo, "Swordpdf/ps5-fgng") == 0;
    int tiers = fg ? 4 : 2;
    for (int tier = 0; tier < tiers; tier++) {
        bool loose = fg ? tier >= 2 : tier == 1;
        bool alias = fg && (tier == 1 || tier == 3);
        char want[256];
        strict_variant_key(name, repo, loose, alias, want, sizeof(want));
        if (!want[0]) continue;
        int found = -1;
        for (int i = 0; i < rel->elf_count; i++) {
            char got[256];
            strict_variant_key(rel->elves[i].name, repo, loose, alias, got, sizeof(got));
            if (strcmp(want, got) == 0 && has_lsfg(name) == has_lsfg(rel->elves[i].name)) {
                if (found >= 0) return -2;
                found = i;
            }
        }
        if (found >= 0) return found;
    }
    return -1;
}

int disk_select_update_asset(const disk_file_t *f, const tracked_repo_t *r, const gh_release_t *rel) {
    int result = select_update_asset_for_name(f->rel, rel, r->full_name);
    if (result != -1) return result;

    bool tracked = r->installed_file[0] &&
        (strcmp(r->installed_file, f->rel) == 0 ||
         (!strchr(r->installed_file, '/') && strcasecmp(r->installed_file, disk_base(f->rel)) == 0));
    const char *identity = f->rel;

    /* A custom filename can use the original asset recorded when it was installed. */
    if (tracked && r->installed_asset[0]) {
        bool disk_lsfg = has_lsfg(f->rel);
        if (!disk_lsfg || has_lsfg(r->installed_asset)) {
            char disk_sig[256], asset_sig[256];
            variant_signature(f->rel, disk_sig, sizeof(disk_sig));
            variant_signature(r->installed_asset, asset_sig, sizeof(asset_sig));
            /* Don't ignore explicit variant markers on the file currently on disk. */
            if (!disk_sig[0] || strcmp(disk_sig, asset_sig) == 0) {
                identity = r->installed_asset;
                result = select_update_asset_for_name(identity, rel, r->full_name);
                if (result != -1) return result;
            }
        }
    }

    if (rel->elf_count == 1) {
        char a[256], b[256];
        variant_signature(identity, a, sizeof(a));
        variant_signature(rel->elves[0].name, b, sizeof(b));
        if (strcmp(a, b) == 0 && has_lsfg(f->rel) == has_lsfg(rel->elves[0].name))
            return 0;
    }
    return -1;
}
