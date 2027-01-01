#ifndef APP_H
#define APP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#define APP_VERSION "2.0.1"
#define APP_NAME "Slop ELF Updater"
/* GitHub account that hosts slop-elf-updater. Override at build time with
 * make GITHUB_OWNER=<username>, or change the Community URL in Settings. */
#ifndef GITHUB_OWNER
#define GITHUB_OWNER "DatLinuxGuy"
#endif
#define COMMUNITY_REPO "slop-elf-updater"
#define DEFAULT_COMMUNITY_URL "https://raw.githubusercontent.com/" GITHUB_OWNER "/" COMMUNITY_REPO "/main/community.json"
#define DEFAULT_THEMES_URL "https://raw.githubusercontent.com/" GITHUB_OWNER "/" COMMUNITY_REPO "/main/themes.json"
#define DEFAULT_PORT 9095
#define DEFAULT_ELFLDR_PORT 9021

#ifdef __PROSPERO__
#define DEFAULT_DATA_DIR "/data/payload-updater"
#define DEFAULT_PAYLOAD_DIR "/data/pldmgr/payloads"
#else
#define DEFAULT_DATA_DIR "./data-host"
#define DEFAULT_PAYLOAD_DIR "/data/pldmgr/payloads"
#endif

#define MAX_ASSETS 64
#define MAX_REPOS  64
#define MAX_FAVORITES 256
#define MAX_RELEASES_LIST 10

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} strbuf_t;

typedef struct {
    char name[256];
    char download_url[1024];
    int64_t size;
    char updated_at[64];
    bool is_rar;               /* .rar archive that is extracted after download */
} gh_asset_t;

typedef struct {
    char owner[128];
    char repo[128];
    char full_name[260];
    char tag_name[128];
    char release_name[256];
    char published_at[64];
    char html_url[512];
    char body[1536];
    bool prerelease;
    bool from_html_fallback;
    int total_assets;
    int elf_count;
    gh_asset_t elves[MAX_ASSETS];
} gh_release_t;

typedef struct {
    char tag_name[128];
    char name[256];
    char published_at[64];
    char html_url[512];
    bool prerelease;
} gh_release_summary_t;

typedef struct {
    char full_name[260];       /* owner/repo */
    char url[512];             /* https://github.com/owner/repo */
    char label[128];           /* friendly name */
    char installed_tag[128];   /* tag installed */
    char installed_file[512];  /* local filename in payload_dir */
    char installed_asset[256]; /* original asset name */
    char installed_at[64];     /* ISO timestamp */
    char latest_tag[128];      /* last seen release tag */
    time_t latest_checked_at;  /* unix epoch of last check */
    bool has_update;           /* latest_tag != installed_tag (when installed) */
    char asset_families[512];  /* normalized ELF asset families from last release */
    bool favorite;             /* starred in My Repos / Community */
    bool locked;               /* skip during Update All */
    char latest_notes[800];    /* trimmed release notes for What's new preview */
    char latest_url[512];      /* HTML URL of latest release */
} tracked_repo_t;

typedef struct {
    char payload_dir[512];
    char github_token[256];
    bool notifications;
    bool insecure_tls;
    int elfldr_port;
    bool payload_dir_custom;
    char community_url[512];   /* empty = DEFAULT_COMMUNITY_URL */
    char active_theme[64];     /* built-in or installed theme id */
} app_settings_t;

typedef struct {
    bool active;
    char filename[256];
    int64_t downloaded;
    int64_t total;
    char status[128];
} dl_progress_t;

typedef struct {
    char data_dir[512];
    char log_path[600];
    char state_path[600];
    char ip_addr[64];
    int port;
    volatile int running;
    int listen_fd;
    app_settings_t settings;
    tracked_repo_t repos[MAX_REPOS];
    int repo_count;
    char favorites[MAX_FAVORITES][260];
    int favorite_count;
    dl_progress_t progress;
} app_ctx_t;

/* util.c */
void sb_init(strbuf_t *sb);
void sb_free(strbuf_t *sb);
bool sb_append(strbuf_t *sb, const char *s, size_t n);
bool sb_puts(strbuf_t *sb, const char *s);
bool sb_printf(strbuf_t *sb, const char *fmt, ...);
bool sb_append_json_str(strbuf_t *sb, const char *s);

int mkdir_p(const char *path);
void log_init(const char *data_dir, char *out_log_path, size_t out_sz);
void log_msg(const char *level, const char *fmt, ...);
void log_close(void);
void ps5_notify(const app_ctx_t *ctx, const char *fmt, ...);
void detect_lan_ip(char *out, size_t out_sz);
void iso_now(char *out, size_t out_sz);
bool sanitize_elf_filename(const char *in, char *out, size_t out_sz);
void url_decode(const char *src, char *dst, size_t dst_sz);
bool str_ends_with_ci(const char *s, const char *suffix);

/* github.c */
bool parse_github_repo(const char *input, char *owner, size_t owner_sz,
                       char *repo, size_t repo_sz);
int gh_fetch_latest_release(const app_settings_t *settings,
                            const char *owner, const char *repo,
                            gh_release_t *out, char *err, size_t err_sz);
int gh_fetch_release_by_tag(const app_settings_t *settings,
                            const char *owner, const char *repo,
                            const char *tag,
                            gh_release_t *out, char *err, size_t err_sz);
int gh_fetch_releases_list(const app_settings_t *settings,
                           const char *owner, const char *repo, int limit,
                           gh_release_summary_t *out, int *out_count,
                           char *err, size_t err_sz);
int gh_fetch_latest_tag_lightweight(const app_settings_t *settings,
                                    const char *owner, const char *repo,
                                    char *out_tag, size_t out_sz,
                                    char *err, size_t err_sz);
int gh_download_elf(app_ctx_t *ctx, const char *download_url,
                    const char *payload_dir, const char *target_filename,
                    int64_t *out_bytes, char *err, size_t err_sz);
int gh_download_file(app_ctx_t *ctx, const char *download_url, const char *dest_path,
                     int64_t max_bytes, int64_t *out_bytes, char *err, size_t err_sz);

/* RAR release assets (.rar). Implemented in rar_install.c. */
bool asset_is_rar(const char *name);
/* Convert an asset name to the ELF filename it installs as: "x.rar" -> "x.elf". */
void asset_elf_name(const char *asset, char *out, size_t sz);
/* Download a .rar asset into a temp dir under data_dir, extract it, delete the
 * .rar, and copy the ELF found inside to dest_dir/dest_name. Temp files are
 * always removed. If no ELF is found, a PS5 notification is sent. */
int rar_download_and_install(app_ctx_t *ctx, const char *download_url, const char *asset_name,
                            const char *dest_dir, const char *dest_name,
                            int64_t *out_bytes, char *err, size_t err_sz);

int gh_prepare_ca(const char *data_dir);
int gh_fetch_text(const app_settings_t *settings, const char *url, long *out_http_code,
                  char **out_body, char *err, size_t err_sz);
/* Like gh_fetch_text, but appends a timestamp query parameter and sends no-cache headers. */
int gh_fetch_text_fresh(const app_settings_t *settings, const char *url, long *out_http_code,
                        char **out_body, char *err, size_t err_sz);
/* Fetch a repository README (max 64 KiB). Returns 0 on success, 1 if not found, -1 on error. */
int gh_fetch_readme(const app_settings_t *settings, const char *owner, const char *repo,
                    char **out_body, bool *out_truncated, bool *out_html, long *out_http_code, char *err, size_t err_sz);

/* state.c */
void state_lock(void);
void state_unlock(void);
void state_init(app_ctx_t *ctx, const char *data_dir, const char *payload_dir_override);
int state_save_locked(const app_ctx_t *ctx);
int state_upsert_repo_locked(app_ctx_t *ctx, const char *full_name,
                             const char *label, tracked_repo_t **out_ptr);
bool state_remove_repo_locked(app_ctx_t *ctx, const char *full_name);
int state_count_updates_locked(const app_ctx_t *ctx);
bool state_is_favorite_locked(const app_ctx_t *ctx, const char *full_name);
bool state_set_favorite_locked(app_ctx_t *ctx, const char *full_name, bool fav);
void state_clear_favorites_locked(app_ctx_t *ctx);

/* server.c */
int server_start(app_ctx_t *ctx);
void server_stop(app_ctx_t *ctx);
int send_elf_to_elfldr(const char *filepath, int port, char *err, size_t err_sz);

#endif /* APP_H */
