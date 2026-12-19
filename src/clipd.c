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
        fprintf(stderr, "clipd: stored %s (%zu bytes)\n", mime, len);
}

static void usage(const char *argv0)
{
    fprintf(stderr,
            "usage: %s [--dir DIR]\n"
            "  clipboard history daemon; reads $CLIP_DIR, --dir wins\n"
            "  CLIP_BACKEND=wayland|x11 overrides display detection\n",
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

/* -2 when another clipd already answers on this socket */
static int socket_open(const char *path)
{
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof addr.sun_path, "%s", path);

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
    if (bind(fd, (struct sockaddr *)&addr, sizeof addr) != 0 ||
        listen(fd, 8) != 0) {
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

static void handle_client(int srv, ClipStore *store)
{
    int c = accept(srv, NULL, NULL);
    if (c < 0)
        return;
    struct timeval tv = {.tv_sec = 2, .tv_usec = 0};
    setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);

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
        } else {
            usage(argv[0]);
            return 1;
        }
    }

    char *def = NULL;
    if (!dir) {
        const char *home = getenv("HOME");
        if (!home) {
            fprintf(stderr, "clipd: HOME is not set\n");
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
        fprintf(stderr, "clipd: cannot open store at %s\n", dir);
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
        fprintf(stderr, "clipd: cannot create backend\n");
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
        fprintf(stderr, "clipd: already running on %s\n", sockpath);
        b->destroy(b);
        clip_store_close(store);
        free(sockpath);
        free(def);
        return 0;
    }
    if (srv < 0)
        fprintf(stderr, "clipd: control socket unavailable\n");

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    fprintf(stderr, "clipd: %s backend, store %s%s%s\n",
            use_x11 ? "x11" : "wayland", dir, srv >= 0 ? ", socket " : "",
            srv >= 0 ? sockpath : "");

    int bfd = b->fd(b);
    int status = 0;
    while (!stop) {
        struct pollfd fds[2] = {{.fd = bfd, .events = POLLIN},
                               {.fd = srv, .events = POLLIN}};
        int r = poll(fds, srv >= 0 ? 2 : 1, 500);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (fds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) {
            fprintf(stderr, "clipd: display connection lost\n");
            status = 1;
            break;
        }
        if (b->dispatch(b, (fds[0].revents & POLLIN) != 0) != 0) {
            fprintf(stderr, "clipd: display connection lost\n");
            status = 1;
            break;
        }
        if (srv >= 0 && (fds[1].revents & POLLIN)) {
            handle_client(srv, store);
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
