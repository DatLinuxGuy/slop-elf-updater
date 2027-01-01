#include "app.h"

#include <curl/curl.h>
#include <openssl/rand.h>
#include <fcntl.h>
#include <unistd.h>
#ifdef __PROSPERO__
#include <sys/syscall.h>
#endif
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static app_ctx_t g_ctx;

static void on_signal(int sig) {
    (void)sig;
    server_stop(&g_ctx);
}

int main(int argc, char **argv) {
#ifdef __PROSPERO__
    /* PS5 Payload Manager reads kinfo_proc.ki_comm (COMMLEN = 19 chars + NUL)
     * and checks for a ".elf" suffix in is_user_daemon(). "slop_elf_updater.elf"
     * is 20 chars and would truncate to "slop_elf_updater.el", losing ".elf".
     * "slopelfupdater.elf" (18 chars) fits ki_comm cleanly and keeps ".elf". */
    syscall(SYS_thr_set_name, -1, "slopelfupdater.elf");
#endif
    signal(SIGPIPE, SIG_IGN);
    memset(&g_ctx, 0, sizeof(g_ctx));
    g_ctx.listen_fd = -1;
    g_ctx.port = DEFAULT_PORT;

    const char *data_dir = getenv("PAYLOAD_UPDATER_DATA_DIR");
    if (!data_dir || !*data_dir) data_dir = DEFAULT_DATA_DIR;

    const char *payload_dir_env = getenv("PAYLOAD_UPDATER_PAYLOAD_DIR");
    const char *port_env = getenv("PAYLOAD_UPDATER_PORT");
    if (port_env && *port_env) {
        int p = atoi(port_env);
        if (p > 0 && p < 65536) g_ctx.port = p;
    }

    for (int i = 1; i < argc; i++) {
        if ((strcmp(argv[i], "-p") == 0 || strcmp(argv[i], "--port") == 0) && i + 1 < argc) {
            int p = atoi(argv[++i]);
            if (p > 0 && p < 65536) g_ctx.port = p;
        } else if (strcmp(argv[i], "--data-dir") == 0 && i + 1 < argc) {
            data_dir = argv[++i];
        } else if (strcmp(argv[i], "--payload-dir") == 0 && i + 1 < argc) {
            payload_dir_env = argv[++i];
        }
    }

    signal(SIGPIPE, SIG_IGN);
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    log_init(data_dir, g_ctx.log_path, sizeof(g_ctx.log_path));
    log_msg("INFO", "Slop ELF Updater v%s starting...", APP_VERSION);

    if (curl_global_init(CURL_GLOBAL_DEFAULT) != 0) {
        log_msg("ERROR", "curl_global_init failed");
        log_close();
        return 1;
    }

    curl_version_info_data *cv = curl_version_info(CURLVERSION_NOW);
    if (cv) log_msg("INFO", "TLS stack: libcurl %s, %s", cv->version ? cv->version : "?",
                    cv->ssl_version ? cv->ssl_version : "no TLS");
    state_init(&g_ctx, data_dir, payload_dir_env);
    gh_prepare_ca(data_dir);

    int random_fd = open("/dev/urandom", O_RDONLY);
    if (random_fd >= 0) close(random_fd);
#ifdef __PROSPERO__
    int rdrand_fd = open("/dev/random", O_RDONLY);
    if (rdrand_fd >= 0) close(rdrand_fd);
    log_msg("INFO", "TLS entropy: /dev/urandom %s, /dev/random %s, OpenSSL RAND %s",
            random_fd >= 0 ? "available" : "unavailable",
            rdrand_fd >= 0 ? "available" : "unavailable",
            RAND_status() == 1 ? "ready" : "not ready");
#else
    log_msg("INFO", "TLS entropy: /dev/urandom %s, OpenSSL RAND %s",
            random_fd >= 0 ? "available" : "unavailable",
            RAND_status() == 1 ? "ready" : "not ready");
#endif
    detect_lan_ip(g_ctx.ip_addr, sizeof(g_ctx.ip_addr));
    log_msg("INFO", "Detected LAN IP: %s", g_ctx.ip_addr);

    int rc = server_start(&g_ctx);
    if (rc == 2) {
        /* A worker may still be using libcurl; terminate the process directly. */
        _exit(0);
    }
    curl_global_cleanup();
    log_msg("INFO", "Slop ELF Updater exited cleanly");
    log_close();
    return rc == 0 ? 0 : 1;
}
