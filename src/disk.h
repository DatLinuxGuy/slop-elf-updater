#ifndef DISK_H
#define DISK_H
#include "app.h"

#define DISK_PATH_LEN 512
#define PM_DEFAULT_DIR "/data/pldmgr/payloads"
#define ETAHEN_PAYLOAD_DIR "/data/etaHEN/payloads"

typedef struct {
    char rel[DISK_PATH_LEN];
    char version[128];
    char build_version[128]; /* Version derived from a VI.QSSR build filename. */
    char meta_id[128];
    char meta_name[128];
    char meta_repo[260];
    int64_t size;
    time_t mtime;
} disk_file_t;

typedef struct {
    disk_file_t *items;
    size_t count;
    size_t cap;
    bool failed;
} disk_list_t;

typedef enum { DISK_FLAT = 0, DISK_PM_ROOT, DISK_PM_SUBROOT } disk_mode_t;

const char *disk_pm_root(void);
const char *disk_default_dir(void);
disk_mode_t disk_mode(const char *dir);
const char *disk_base(const char *path);
void disk_full(const char *dir, const char *rel, char *out, size_t sz);
disk_list_t *disk_scan(const char *dir);
void disk_free(disk_list_t *list);
void disk_family(const char *name, char *out, size_t sz);
bool disk_same_qssr_build(const char *repo, const char *a, const char *b);
void disk_qssr_build(const char *name, char *out, size_t sz);
void disk_version(const char *name, char *out, size_t sz);
int disk_compare_versions(const char *a, const char *b);
bool disk_match_asset(const disk_file_t *f, const char *asset, const char *repo);
bool disk_match_repo(const disk_file_t *f, const tracked_repo_t *repo);
int disk_prepare_destination(const char *dir, const disk_list_t *list, const char *asset,
                             const char *target, const char *repo, bool replace,
                             char *rel, size_t sz, bool *created_dir);
int disk_write_metadata(const char *dir, const char *rel, const char *tag, const char *repo);
void disk_remove(const char *dir, const char *rel);
bool disk_resolve_existing(const char *dir, const char *name, char *out, size_t sz, char *rel, size_t relsz);
int disk_copy_into(const char *source, const char *dir, const char *filename,
                   const char *tag, const char *repo, char *out_rel, size_t out_sz);
void disk_ensure_dirs(const char *dir);
int disk_delete_payload(const char *dir, const char *rel);
int disk_select_update_asset(const disk_file_t *f, const tracked_repo_t *r, const gh_release_t *rel);
#endif
