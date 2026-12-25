#include "backend.h"
#include "store.h"

#include <errno.h>
#include <poll.h>
#include <sys/stat.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t stop;

static void on_signal(int sig)
{
    (void)sig;
    stop = 1;
}

static void on_data(const char *mime, const void *data, size_t len, void *user)
{
    ClipStore *s = user;
    if (clip_store_add(s, mime, data, len))
        fprintf(stderr, "clipboard-no-bs-daemon: stored %s (%zu bytes)\n", mime, len);
}

#define CLIPBOARD_NO_BS_DAEMON_VERSION "0.0.1"

static void usage(const char *argv0)
{
    fprintf(stderr,
            "clipboard-no-bs-daemon " CLIPBOARD_NO_BS_DAEMON_VERSION "\n"
            "Lightweight clipboard history daemon (X11 + Wayland)\n\n"
            "Usage: %s [options]\n\n"
            "Options:\n"
            "  -h, --help        show this help and exit\n"
            "  -V, --version     show version and exit\n"
            "      --dir DIR     store directory (default ~/.local/share/clip)\n\n"
            "Environment:\n"
            "  CLIP_DIR          store directory (--dir wins)\n"
            "  CLIP_BACKEND      wayland|x11 (overrides session detection)\n\n"
            "Config: ~/.config/clip/config.conf (TTL expiry, PRIMARY capture)\n"
            "Socket: <store>/clip.sock (LIST/PIN/DELETE/CLEAR for the picker)\n\n"
            "https://github.com/vedantdubal-141/clipboard-no-bs\n",
            argv0);
}

static int write_all(int fd, const char *buf, size_t len)
{
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fd, buf + off, len - off);
        if (w <= 0)
            return 0;
        off += (size_t)w;
    }
    return 1;
}

static dev_t g_sock_dev;
static ino_t g_sock_ino;

static int64_t g_ttl_unpinned_sec;
static int64_t g_ttl_pinned_sec;
static int g_capture_primary;
static time_t g_cfg_mtime;
static ino_t g_cfg_ino;
static time_t g_last_expire;

static char *daemon_config_path(void)
{
    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    const char *base = (xdg && *xdg) ? xdg : home;
    if (!base)
        return NULL;
    size_t n = strlen(base) + 32;
    char *p = malloc(n);
    if (!p)
        return NULL;
    if (xdg && *xdg)
        snprintf(p, n, "%s/clip/config.conf", base);
    else
        snprintf(p, n, "%s/.config/clip/config.conf", base);
    return p;
}

static void reload_ttl_config(void)
{
    char *path = daemon_config_path();
    if (!path)
        return;
    struct stat st;
    if (stat(path, &st) != 0) {
        free(path);
        return;
    }
    if (st.st_mtime == g_cfg_mtime && st.st_ino == g_cfg_ino &&
        g_cfg_mtime != 0) {
        free(path);
        return;
    }
    g_cfg_mtime = st.st_mtime;
    g_cfg_ino = st.st_ino;
    int64_t unpinned_h = 0, pinned_h = 0;
    int capture_primary = 0;
    FILE *f = fopen(path, "r");
    free(path);
    if (!f)
        return;
    char *line = NULL;
    size_t cap = 0;
    while (getline(&line, &cap, f) > 0) {
        char *p = line;
        while (*p == ' ' || *p == '\t')
            p++;
        if (*p == '#' || *p == '\n' || *p == '\0')
            continue;
        char *eq = strchr(p, '=');
        if (!eq)
            continue;
        *eq = '\0';
        char *val = eq + 1;
        while (*val == ' ' || *val == '\t')
            val++;
        char *ke = eq;
        while (ke > p && (ke[-1] == ' ' || ke[-1] == '\t'))
            *--ke = '\0';
        long long h = strtoll(val, NULL, 10);
        if (h < 0)
            h = 0;
        if (!strcmp(p, "auto_clear_unpinned_hours"))
            unpinned_h = (int64_t)h;
        else if (!strcmp(p, "auto_clear_pinned_hours"))
            pinned_h = (int64_t)h;
        else if (!strcmp(p, "capture_primary"))
            capture_primary = h ? 1 : 0;
    }
    free(line);
    fclose(f);
    g_ttl_unpinned_sec = unpinned_h * 3600;
    g_ttl_pinned_sec = pinned_h * 3600;
    g_capture_primary = capture_primary;
}

static void sync_config(ClipBackend *b, ClipStore *store, int force_expire)
{
    int prev_primary = g_capture_primary;
    reload_ttl_config();
    if (b && b->set_capture_primary && g_capture_primary != prev_primary) {
        b->set_capture_primary(b, g_capture_primary);
        fprintf(stderr, "clipboard-no-bs-daemon: capture_primary=%d\n", g_capture_primary);
    }
    time_t now = time(NULL);
    if (!force_expire && now - g_last_expire < 60)
        return;
    g_last_expire = now;
    int n = clip_store_expire(store, g_ttl_unpinned_sec, g_ttl_pinned_sec);
    if (n > 0)
        fprintf(stderr, "clipboard-no-bs-daemon: expired %d entries\n", n);
}

/* -2 when another clipboard-no-bs-daemon already answers on this socket */
static int socket_open(const char *path)
{
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    if (strlen(path) >= sizeof addr.sun_path) {
        fprintf(stderr, "clipboard-no-bs-daemon: socket path too long: %s\n", path);
        close(fd);
        return -1;
    }
    memcpy(addr.sun_path, path, strlen(path) + 1);

    /* a live daemon keeps its socket: do not steal it (two daemons on one
     * store fight over the index, and the one that exits unlinks the other) */
    int probe = socket(AF_UNIX, SOCK_STREAM, 0);
    int alive = probe >= 0 &&
                connect(probe, (struct sockaddr *)&addr, sizeof addr) == 0;
    if (probe >= 0)
        close(probe);
    if (alive) {
        close(fd);
        return -2;
    }

    unlink(path);
    mode_t old_umask = umask(0077);
    int bound = bind(fd, (struct sockaddr *)&addr, sizeof addr);
    umask(old_umask);
    if (bound != 0 || listen(fd, 8) != 0) {
        close(fd);
        return -1;
    }
    struct stat st;
    if (stat(path, &st) == 0) {
        g_sock_dev = st.st_dev;
        g_sock_ino = st.st_ino;
    }
    return fd;
}

static void handle_client(int srv, ClipBackend *b, ClipStore *store)
{
    int c = accept(srv, NULL, NULL);
    if (c < 0)
        return;
    struct timeval tv = {.tv_sec = 2, .tv_usec = 0};
    setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);

    char line[512];
    ssize_t n = read(c, line, sizeof line - 1);
    if (n > 0) {
        line[n] = '\0';
        char *nl = strchr(line, '\n');
        if (nl)
            *nl = '\0';
        char *cmd = strtok(line, " ");
        char *a1 = strtok(NULL, " ");
        char *a2 = strtok(NULL, " ");
        if (cmd && !strcmp(cmd, "LIST")) {
            sync_config(b, store, 1);
            char *list = clip_store_list(store);
            if (list) {
                write_all(c, list, strlen(list));
                free(list);
            }
        } else if (cmd && !strcmp(cmd, "PIN") && a1 && a2) {
            int ok = clip_store_set_pinned(store, a1, atoi(a2));
            write_all(c, ok ? "OK\n" : "ERR\n", ok ? 3 : 4);
        } else if (cmd && !strcmp(cmd, "DELETE") && a1) {
            int ok = clip_store_remove(store, a1);
            write_all(c, ok ? "OK\n" : "ERR\n", ok ? 3 : 4);
        } else if (cmd && !strcmp(cmd, "CLEAR")) {
            clip_store_clear(store, 1);
            write_all(c, "OK\n", 3);
        } else {
            write_all(c, "ERR\n", 4);
        }
    }
    close(c);
}

int main(int argc, char **argv)
{
    const char *dir = getenv("CLIP_DIR");
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--dir") && i + 1 < argc) {
            dir = argv[++i];
        } else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
            usage(argv[0]);
            return 0;
        } else if (!strcmp(argv[i], "-v") || !strcmp(argv[i], "-V") ||
                   !strcmp(argv[i], "--version")) {
            printf("clipboard-no-bs-daemon %s\n",
                   CLIPBOARD_NO_BS_DAEMON_VERSION);
            return 0;
        } else {
            usage(argv[0]);
            return 1;
        }
    }

    char *def = NULL;
    if (!dir) {
        const char *home = getenv("HOME");
        if (!home) {
            fprintf(stderr, "clipboard-no-bs-daemon: HOME is not set\n");
            return 1;
        }
        def = malloc(strlen(home) + 32);
        if (!def)
            return 1;
        sprintf(def, "%s/.local/share/clip", home);
        dir = def;
    }

    ClipStore *store = clip_store_open(dir);
    if (!store) {
        fprintf(stderr, "clipboard-no-bs-daemon: cannot open store at %s\n", dir);
        free(def);
        return 1;
    }

    const char *forced = getenv("CLIP_BACKEND");
    const char *session = getenv("XDG_SESSION_TYPE");
    int use_x11;
    if (forced)
        use_x11 = !strcmp(forced, "x11");
    else if (session && *session)
        use_x11 = strcmp(session, "wayland") != 0;
    else
        use_x11 = !getenv("WAYLAND_DISPLAY");
    ClipBackend *b = use_x11 ? clip_backend_x11(on_data, store)
                            : clip_backend_wayland(on_data, store);
    if (!b) {
        fprintf(stderr, "clipboard-no-bs-daemon: cannot create backend\n");
        clip_store_close(store);
        free(def);
        return 1;
    }
    if (b->init(b) != 0) {
        b->destroy(b);
        clip_store_close(store);
        free(def);
        return 1;
    }

    char *sockpath = malloc(strlen(dir) + 16);
    if (sockpath)
        sprintf(sockpath, "%s/clip.sock", dir);
    int srv = sockpath ? socket_open(sockpath) : -1;
    if (srv == -2) {
        fprintf(stderr, "clipboard-no-bs-daemon: already running on %s\n", sockpath);
        b->destroy(b);
        clip_store_close(store);
        free(sockpath);
        free(def);
        return 0;
    }
    if (srv < 0)
        fprintf(stderr, "clipboard-no-bs-daemon: control socket unavailable\n");

    signal(SIGPIPE, SIG_IGN);
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    fprintf(stderr, "clipboard-no-bs-daemon: %s backend, store %s%s%s\n",
            use_x11 ? "x11" : "wayland", dir, srv >= 0 ? ", socket " : "",
            srv >= 0 ? sockpath : "");

    int bfd = b->fd(b);
    int status = 0;
    sync_config(b, store, 1);
    while (!stop) {
        struct pollfd fds[2] = {{.fd = bfd, .events = POLLIN},
                               {.fd = srv, .events = POLLIN}};
        int r = poll(fds, srv >= 0 ? 2 : 1, 500);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        sync_config(b, store, 0);
        if (fds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) {
            fprintf(stderr, "clipboard-no-bs-daemon: display connection lost\n");
            status = 1;
            break;
        }
        if (b->dispatch(b, (fds[0].revents & POLLIN) != 0) != 0) {
            fprintf(stderr, "clipboard-no-bs-daemon: display connection lost\n");
            status = 1;
            break;
        }
        if (srv >= 0 && (fds[1].revents & POLLIN)) {
            handle_client(srv, b, store);
        } else if (srv >= 0 &&
                   (fds[1].revents & (POLLERR | POLLHUP | POLLNVAL))) {
            close(srv);
            srv = -1;
        }
    }

    if (srv >= 0) {
        close(srv);
        struct stat st;
        if (stat(sockpath, &st) == 0 && st.st_dev == g_sock_dev &&
            st.st_ino == g_sock_ino)
            unlink(sockpath);
    }
    free(sockpath);
    b->destroy(b);
    clip_store_close(store);
    free(def);
    return status;
}
