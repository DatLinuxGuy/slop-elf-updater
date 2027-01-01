/* Embedded RAR extraction built on the vendored UnRAR library.
 *
 * UnRAR source code may be used in any software to handle RAR archives without
 * limitations free of charge, but cannot be used to develop RAR (WinRAR)
 * compatible archiver and to re-create RAR compression algorithm, which is
 * proprietary. Distribution of modified UnRAR source code in separate form or as
 * a part of other software is permitted, provided that full text of this
 * paragraph, starting from "UnRAR source code" words, is included in license, or
 * in documentation if license is not available, and in source code comments of
 * resulting package.
 */
#include "rar_extract.h"

#ifndef _UNIX
#define _UNIX
#endif
#include "../third_party/unrar/dll.hpp"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define RAR_MAX_ARCHIVE_BYTES ((int64_t)256 * 1024 * 1024)
#define RAR_MAX_ENTRY_BYTES   ((int64_t)128 * 1024 * 1024)
#define RAR_MAX_TOTAL_BYTES   ((int64_t)256 * 1024 * 1024)
#define RAR_MAX_ENTRIES       512
#define RAR_MAX_NAME          512

typedef struct {
    FILE *fp;            /* current output file, NULL if entry is skipped */
    char path[1200];
    int64_t written;
    int64_t expected;
    int64_t total;
    bool failed;
    char err[256];
} rar_sink_t;

static void sink_fail(rar_sink_t *s, const char *msg) {
    if (!s->failed) {
        s->failed = true;
        snprintf(s->err, sizeof(s->err), "%s", msg);
    }
    if (s->fp) {
        fclose(s->fp);
        s->fp = NULL;
        unlink(s->path);
    }
}

static int rar_callback(UINT msg, LPARAM user, LPARAM p1, LPARAM p2) {
    rar_sink_t *s = (rar_sink_t *)user;
    if (msg == UCM_PROCESSDATA) {
        if (!s || s->failed) return -1;
        if (!s->fp) return 1; /* skipped entry */
        size_t n = (size_t)p2;
        if (s->written + (int64_t)n > s->expected || s->total + (int64_t)n > RAR_MAX_TOTAL_BYTES) {
            sink_fail(s, "RAR archive expands beyond its declared size or the size limit");
            return -1;
        }
        if (fwrite((const void *)p1, 1, n, s->fp) != n) {
            sink_fail(s, "Could not write extracted file");
            return -1;
        }
        s->written += (int64_t)n;
        s->total += (int64_t)n;
        return 1;
    }
    if (msg == UCM_NEEDPASSWORD || msg == UCM_NEEDPASSWORDW) return -1;
    if (msg == UCM_CHANGEVOLUME || msg == UCM_CHANGEVOLUMEW) return -1;
    if (msg == UCM_LARGEDICT) {
        /* p2 is the maximum dictionary (KB) the caller allows. Allow up to 1 GiB. */
        return (p1 <= 1024 * 1024) ? 1 : -1;
    }
    return 1;
}

/* Validate an entry name and convert it to a relative path with '/' separators. */
static bool safe_entry_name(const char *in, char *out, size_t sz) {
    if (!in || !*in) return false;
    size_t n = strlen(in);
    if (n >= sz || n > RAR_MAX_NAME) return false;
    if (in[0] == '/' || in[0] == '\\') return false;
    if (n >= 2 && ((in[0] >= 'A' && in[0] <= 'Z') || (in[0] >= 'a' && in[0] <= 'z')) && in[1] == ':')
        return false;
    size_t j = 0;
    size_t comp = 0; /* start of current component */
    for (size_t i = 0; i <= n; i++) {
        char c = in[i];
        if (c == '\\') c = '/';
        if ((unsigned char)c < 0x20 && c != '\0') return false;
        if (c == '/' || c == '\0') {
            size_t len = j - comp;
            if (len == 0 && c == '/') {
                /* allow doubled separators, collapse */
                continue;
            }
            if (len == 2 && out[comp] == '.' && out[comp + 1] == '.') return false;
            if (c == '\0') break;
            out[j++] = '/';
            comp = j;
            continue;
        }
        out[j++] = c;
    }
    while (j > 0 && out[j - 1] == '/') j--;
    out[j] = '\0';
    return j > 0;
}

/* Create parent directories of rel under root, refusing symlinks on the way. */
static bool make_parents(const char *root, const char *rel) {
    char path[1200];
    snprintf(path, sizeof(path), "%s", root);
    size_t len = strlen(path);
    const char *p = rel;
    while ((p = strchr(p, '/')) != NULL) {
        size_t clen = (size_t)(p - rel);
        if (len + 1 + clen + 1 >= sizeof(path)) return false;
        snprintf(path, sizeof(path), "%s/%.*s", root, (int)clen, rel);
        struct stat st;
        if (lstat(path, &st) == 0) {
            if (!S_ISDIR(st.st_mode)) return false;
        } else if (mkdir(path, 0700) != 0 && errno != EEXIST) {
            return false;
        }
        p++;
    }
    return true;
}

void rar_remove_tree(const char *path) {
    struct stat st;
    if (!path || !*path || lstat(path, &st) != 0) return;
    if (!S_ISDIR(st.st_mode)) {
        unlink(path);
        return;
    }
    DIR *d = opendir(path);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
            char child[1400];
            int n = snprintf(child, sizeof(child), "%s/%s", path, e->d_name);
            if (n > 0 && (size_t)n < sizeof(child)) rar_remove_tree(child);
        }
        closedir(d);
    }
    rmdir(path);
}

bool rar_file_has_signature(const char *path) {
    unsigned char m[8] = {0};
    FILE *fp = fopen(path, "rb");
    size_t n = fp ? fread(m, 1, sizeof(m), fp) : 0;
    if (fp) fclose(fp);
    if (n < 7 || memcmp(m, "Rar!\x1a\x07", 6) != 0) return false;
    return m[6] == 0x00 || m[6] == 0x01;
}

static const char *dll_error_text(int rc) {
    switch (rc) {
    case ERAR_NO_MEMORY: return "out of memory";
    case ERAR_BAD_DATA: return "archive data is corrupt";
    case ERAR_BAD_ARCHIVE: return "not a valid RAR archive";
    case ERAR_UNKNOWN_FORMAT: return "unknown RAR format";
    case ERAR_EOPEN: return "could not open the archive";
    case ERAR_ECREATE: return "could not create output";
    case ERAR_EREAD: return "read error";
    case ERAR_EWRITE: return "write error";
    case ERAR_MISSING_PASSWORD: return "archive is password protected";
    case ERAR_BAD_PASSWORD: return "archive is password protected";
    case ERAR_EREFERENCE: return "archive uses unsupported references";
    case ERAR_LARGE_DICT: return "archive dictionary is too large";
    default: return "extraction failed";
    }
}

int rar_extract_archive(const char *rar_path, const char *extract_dir,
                        char *err, size_t err_sz) {
    if (err && err_sz) err[0] = '\0';
    struct stat st;
    if (stat(rar_path, &st) != 0 || !S_ISREG(st.st_mode)) {
        snprintf(err, err_sz, "Downloaded RAR file is missing");
        return -1;
    }
    if ((int64_t)st.st_size > RAR_MAX_ARCHIVE_BYTES) {
        snprintf(err, err_sz, "RAR archive is too large");
        return -1;
    }
    if (!rar_file_has_signature(rar_path)) {
        snprintf(err, err_sz, "Downloaded file is not a RAR archive");
        return -1;
    }

    rar_sink_t *sink = (rar_sink_t *)calloc(1, sizeof(*sink));
    if (!sink) {
        snprintf(err, err_sz, "Out of memory");
        return -1;
    }

    struct RAROpenArchiveDataEx oa;
    memset(&oa, 0, sizeof(oa));
    oa.ArcName = (char *)rar_path;
    oa.OpenMode = RAR_OM_EXTRACT;
    oa.Callback = rar_callback;
    oa.UserData = (LPARAM)sink;
    HANDLE h = RAROpenArchiveEx(&oa);
    if (!h || oa.OpenResult != ERAR_SUCCESS) {
        if (h) RARCloseArchive(h);
        snprintf(err, err_sz, "Could not open RAR archive: %s", dll_error_text((int)oa.OpenResult));
        free(sink);
        return -1;
    }
    if (oa.Flags & ROADF_VOLUME) {
        RARCloseArchive(h);
        snprintf(err, err_sz, "Multi-volume RAR archives are not supported");
        free(sink);
        return -1;
    }
    if (oa.Flags & ROADF_ENCHEADERS) {
        RARCloseArchive(h);
        snprintf(err, err_sz, "Password-protected RAR archives are not supported");
        free(sink);
        return -1;
    }

    int result = 0;
    int entries = 0;
    struct RARHeaderDataEx hd;
    memset(&hd, 0, sizeof(hd));
    int rc;
    while ((rc = RARReadHeaderEx(h, &hd)) == ERAR_SUCCESS) {
        if (++entries > RAR_MAX_ENTRIES) {
            snprintf(err, err_sz, "RAR archive contains too many files");
            result = -1;
            break;
        }
        int64_t unpacked = ((int64_t)hd.UnpSizeHigh << 32) | (int64_t)hd.UnpSize;
        char rel[RAR_MAX_NAME + 1];
        bool is_dir = (hd.Flags & RHDF_DIRECTORY) != 0;
        bool is_link = hd.RedirType != 0;
        bool skip = is_dir || is_link;
        if (!skip && !safe_entry_name(hd.FileName, rel, sizeof(rel))) {
            snprintf(err, err_sz, "RAR archive contains an unsafe path: %.200s", hd.FileName);
            result = -1;
            break;
        }
        if (hd.Flags & RHDF_ENCRYPTED) {
            snprintf(err, err_sz, "Password-protected RAR archives are not supported");
            result = -1;
            break;
        }
        if ((hd.Flags & (RHDF_SPLITBEFORE | RHDF_SPLITAFTER)) != 0) {
            snprintf(err, err_sz, "Multi-volume RAR archives are not supported");
            result = -1;
            break;
        }
        if (unpacked < 0 || unpacked > RAR_MAX_ENTRY_BYTES ||
            sink->total + unpacked > RAR_MAX_TOTAL_BYTES) {
            snprintf(err, err_sz, "RAR archive is too large when extracted");
            result = -1;
            break;
        }

        sink->fp = NULL;
        sink->written = 0;
        sink->expected = unpacked;
        if (!skip) {
            if (!make_parents(extract_dir, rel)) {
                snprintf(err, err_sz, "Could not create extraction folder for %.200s", rel);
                result = -1;
                break;
            }
            int n = snprintf(sink->path, sizeof(sink->path), "%s/%s", extract_dir, rel);
            if (n < 0 || (size_t)n >= sizeof(sink->path)) {
                snprintf(err, err_sz, "Extracted path is too long");
                result = -1;
                break;
            }
            int fd = open(sink->path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
            if (fd < 0) {
                snprintf(err, err_sz, "Could not create extracted file %.200s: %s", rel, strerror(errno));
                result = -1;
                break;
            }
            sink->fp = fdopen(fd, "wb");
            if (!sink->fp) {
                close(fd);
                unlink(sink->path);
                snprintf(err, err_sz, "Could not create extracted file %.200s", rel);
                result = -1;
                break;
            }
        }

        int pr = RARProcessFile(h, RAR_TEST, NULL, NULL);
        if (sink->fp) {
            if (fclose(sink->fp) != 0 && !sink->failed) sink_fail(sink, "Could not write extracted file");
            sink->fp = NULL;
        }
        if (sink->failed) {
            snprintf(err, err_sz, "%s", sink->err);
            result = -1;
            break;
        }
        if (pr != ERAR_SUCCESS) {
            if (!skip) unlink(sink->path);
            snprintf(err, err_sz, "Could not extract %.200s: %s", hd.FileName, dll_error_text(pr));
            result = -1;
            break;
        }
        if (!skip && sink->written != unpacked) {
            unlink(sink->path);
            snprintf(err, err_sz, "Extracted file %.200s has the wrong size (corrupt archive)", rel);
            result = -1;
            break;
        }
    }
    if (result == 0 && rc != ERAR_END_ARCHIVE) {
        snprintf(err, err_sz, "Could not read RAR archive: %s", dll_error_text(rc));
        result = -1;
    }
    RARCloseArchive(h);
    free(sink);
    return result;
}

static bool is_elf_file(const char *path) {
    struct stat st;
    if (lstat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 64) return false;
    unsigned char m[4] = {0};
    FILE *fp = fopen(path, "rb");
    size_t n = fp ? fread(m, 1, 4, fp) : 0;
    if (fp) fclose(fp);
    return n == 4 && m[0] == 0x7f && m[1] == 'E' && m[2] == 'L' && m[3] == 'F';
}

typedef struct {
    int count;
    int best_depth;
    bool best_preferred;
    char best[1400];
} elf_search_t;

static void search_dir(const char *dir, int depth, const char *prefer, elf_search_t *s) {
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
        char path[1400];
        int n = snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
        if (n < 0 || (size_t)n >= sizeof(path)) continue;
        struct stat st;
        if (lstat(path, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            if (depth < 16) search_dir(path, depth + 1, prefer, s);
            continue;
        }
        if (!S_ISREG(st.st_mode)) continue;
        size_t len = strlen(e->d_name);
        if (len < 5 || strcasecmp(e->d_name + len - 4, ".elf") != 0) continue;
        if (!is_elf_file(path)) continue;
        s->count++;
        bool preferred = prefer && *prefer && strcasecmp(e->d_name, prefer) == 0;
        bool better = false;
        if (!s->best[0]) better = true;
        else if (preferred && !s->best_preferred) better = true;
        else if (preferred == s->best_preferred) {
            if (depth < s->best_depth) better = true;
            else if (depth == s->best_depth && strcmp(path, s->best) < 0) better = true;
        }
        if (better) {
            snprintf(s->best, sizeof(s->best), "%s", path);
            s->best_depth = depth;
            s->best_preferred = preferred;
        }
    }
    closedir(d);
}

int rar_find_elf(const char *dir, const char *prefer_stem,
                 char *out_path, size_t out_sz, int *out_count) {
    elf_search_t s;
    memset(&s, 0, sizeof(s));
    char prefer[300] = {0};
    if (prefer_stem && *prefer_stem) snprintf(prefer, sizeof(prefer), "%.290s.elf", prefer_stem);
    search_dir(dir, 0, prefer, &s);
    if (out_count) *out_count = s.count;
    if (s.count == 0) return 0;
    snprintf(out_path, out_sz, "%s", s.best);
    return s.count;
}
