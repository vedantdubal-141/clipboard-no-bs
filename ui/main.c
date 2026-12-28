/*
 * clipboard-no-bs - the clipboard picker: search, browse, preview, copy back.
 *
 * Reads the history the clipboard-no-bs-daemon daemon keeps in $CLIP_DIR (default
 * ~/.local/share/clip): index.tsv, newest first, and blobs/<sha256>.
 * Copying hands the payload to a small holder (wl-copy / xclip) that keeps
 * serving the clipboard after this window quits.
 */
#include <Raven.h>

#include "emoji_data.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define DEFAULT_MAX_ROWS 60
#define DEFAULT_WIN_W 760
#define DEFAULT_WIN_H 620
#define SCALE_MIN 0.5f
#define SCALE_MAX 2.5f
#define FULLTEXT_SEARCH_LIMIT (1024 * 1024)

typedef struct {
    float ui_scale;
    float font_scale;
    int window_width;
    int window_height;
    int max_rows;
    int auto_paste;
    int capture_primary;
    int auto_start_daemon;
    int auto_clear_unpinned_hours;
    int auto_clear_pinned_hours;
    char theme[32];
} Config;

static Config cfg = {
    .ui_scale = 1.0f,
    .font_scale = 1.0f,
    .window_width = DEFAULT_WIN_W,
    .window_height = DEFAULT_WIN_H,
    .max_rows = DEFAULT_MAX_ROWS,
    .auto_paste = 0,
    .capture_primary = 0,
    .auto_start_daemon = 1,
    .auto_clear_unpinned_hours = 0,
    .auto_clear_pinned_hours = 0,
    .theme = "glass-dark",
};

typedef struct {
    char hash[65];
    char *mime;
    unsigned long long size;
    long long time;
    int pinned;
    char *snippet; /* first bytes of text entries, for search and the list */
    int iw, ih;    /* natural size of an image, 0 until known */
} Entry;

typedef struct {
    char hash[65];
    Rid tex;
} Thumb;

#define COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))

typedef enum {
    TAB_CLIP,
    TAB_FAV,
    TAB_EMOJI,
    TAB_GIF,
    TAB_KAOMOJI,
    TAB_SYMBOLS,
    TAB_SETTINGS,
    TAB_COUNT
} Tab;

static const char *const g_kaomoji[] = {
    "(^_^)", "(^_^)v", "(￣▽￣)", "(・∀・)",
    "(＾▽＾)", "(T_T)", "(>_<)", "(o_O)", "(*_*)", "(¬_¬)",
    "¯\\_(ツ)_/¯", "ヽ(•‿•)ノ",
    "(╯°□°)╯︵ ┻━┻",
    "┬─┬ノ( º _ ºノ)", "(ง'̀-'́)ง",
    "(づ｡◕‿‿◕｡)づ", "ʕ•ᴥ•ʔ",
    "(•_•) ( •_•)>⌐■─■ (⌐■_■)",
    "(っ◔◡◔)っ", "ಠ_ಠ", "(@_@)", "(^ω^)",
    "UwU", "OwO", "o/", "\\o", "\\(^-^)/", "(>‿◠)✌",
    "( ͡° ͜ʖ ͡°)", "(◕‿◕✿)",
    "(°□°)", "(≧▽≦)", "(゜—゜)",
    "( ˘ε˘ )", "(⌒‿⌒)", "(´▽`)",
    "(｡◕‿◕｡)", "(　・∀・　)",
    "(·ω·)", "(☞ᴥ☞)", "(✿◡✿)",
    "(ò_ó)", "(ó_ò)", "(ò﹏ó)",
    "(╯°□°）╯︵┻━┻",
    "┻━┻ノ( º _ ºノ) ┻━┻",
    "(づ｡▴‿▴｡)づ", "ง(งᴥง)ง",
    "(ง ͡° ͜ʖ ͡°)ง",
    "ඞ(ඞᴥඞ)ඞ", "ݒ(ݒᴥݒ)ݒ",
    "(ᴥᴥ)", "ʕᴥʔ", "(´є`)",
    "(っʖωʖっ)", "(´ᴗ`)",
    "(⇀‿↼)", " ( ˆ ω ˆ ) ",
    "(⌒⃒ε⃒)⌒",
    "←(≧ᴥ≦)←", "(お･ω･お)",
    "(つ｡◕‿◕｡)つ", "(ง•ᴥ•)ง",
    "(≧Θ≦)",
    "(´×ω×)",
};

static const char *const g_symbols[] = {
    "→", "←", "↑", "↓", "↔", "⇒", "⇔",
    "✓", "✗", "★", "☆", "♥", "♦", "♣",
    "♠", "•", "…", "©", "®", "™", "€",
    "£", "¥", "¢", "°", "±", "×", "÷",
    "≠", "≈", "≤", "≥", "∞", "√", "∑",
    "∆", "Ω", "µ", "π", "¶", "§", "†"
};

typedef struct {
    char *url;
    Rid tex;
} GifItem;


typedef struct {
    Rid window, search, scroll, listbox, header;
    Entry *entries;
    int n;
    int *filtered;
    int nf;
    int sel;
    char *dir;
    Rid preview_tex;
    Rid *deferred_tex;
    int ndeferred_tex;

    Tab tab;
    Rid tab_btn[TAB_COUNT];
    Rid search_row, clear_btn;
    Rid clip_scroll, chip_view, chip_scroll, chip_box, chip_pager, chip_page_label;
    int chip_page;
    Rid gif_view, gif_search, gif_grid, gif_status, gif_panel, gif_source_input, gif_sources_box;
    int gif_panel_shown;
    Rid settings_view, settings_box, settings_src_input;
    Rid status_label;
    double status_until;
    GifItem *gifs;
    int ngifs;
    int gif_source;
    char gif_query[128];
    char gif_file[256];
    pid_t gif_pid;
    pid_t copy_pid;   /* async GIF download for copying */
} UI;

static UI app;
static int g_daemon;
static Thumb *g_thumbs;
static int g_nthumbs;

static void defer_tex_destroy(Rid tex)
{
    if (tex == R_INVALID_ID)
        return;
    Rid *arr = realloc(app.deferred_tex,
                       (size_t)(app.ndeferred_tex + 1) * sizeof *arr);
    if (!arr)
        return;
    app.deferred_tex = arr;
    app.deferred_tex[app.ndeferred_tex++] = tex;
}

static void flush_deferred_tex(void)
{
    for (int i = 0; i < app.ndeferred_tex; i++)
        Rtexture_destroy(app.deferred_tex[i]);
    free(app.deferred_tex);
    app.deferred_tex = NULL;
    app.ndeferred_tex = 0;
}

/* ---------------------------------------------------------------- files */

static char *path_join3(const char *a, const char *b, const char *c)
{
    size_t n = strlen(a) + strlen(b) + strlen(c) + 3;
    char *p = malloc(n);
    if (p)
        snprintf(p, n, "%s/%s/%s", a, b, c);
    return p;
}

static char *blob_path(const char *hash)
{
    size_t n = strlen(app.dir) + strlen(hash) + 10;
    char *p = malloc(n);
    if (p)
        snprintf(p, n, "%s/blobs/%s", app.dir, hash);
    return p;
}

static char *read_file(const char *path, size_t limit, size_t *out_len)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    size_t cap = 4096, len = 0;
    char *buf = malloc(cap + 1);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    while (len < limit) {
        if (len == cap) {
            cap *= 2;
            char *nb = realloc(buf, cap + 1);
            if (!nb)
                break;
            buf = nb;
        }
        size_t want = cap - len;
        if (want > limit - len)
            want = limit - len;
        size_t r = fread(buf + len, 1, want, f);
        if (r == 0)
            break;
        len += r;
    }
    fclose(f);
    buf[len] = '\0';
    if (out_len)
        *out_len = len;
    return buf;
}

static int mkdir_p(const char *path)
{
    char *p = strdup(path);
    if (!p)
        return -1;
    for (char *q = p + 1; *q; q++) {
        if (*q != '/')
            continue;
        *q = '\0';
        if (mkdir(p, 0755) != 0 && access(p, F_OK) != 0) {
            free(p);
            return -1;
        }
        *q = '/';
    }
    int r = mkdir(p, 0755);
    free(p);
    return (r == 0 || access(path, F_OK) == 0) ? 0 : -1;
}

/* Keep valid UTF-8, turn control bytes into spaces, bad bytes into '?'. */
static void sanitize_utf8(char *s)
{
    unsigned char *p = (unsigned char *)s;
    while (*p) {
        if (*p < 0x80) {
            if (*p < 0x20 || *p == 0x7f)
                *p = ' ';
            p++;
        } else if ((*p & 0xe0) == 0xc0 && (p[1] & 0xc0) == 0x80) {
            p += 2;
        } else if ((*p & 0xf0) == 0xe0 && (p[1] & 0xc0) == 0x80 &&
                   (p[2] & 0xc0) == 0x80) {
            p += 3;
        } else if ((*p & 0xf8) == 0xf0 && (p[1] & 0xc0) == 0x80 &&
                   (p[2] & 0xc0) == 0x80 && (p[3] & 0xc0) == 0x80) {
            p += 4;
        } else {
            *p++ = '?';
        }
    }
}

static void utf8_trunc(char *s, size_t max)
{
    size_t n = strlen(s);
    if (n <= max)
        return;
    size_t i = max;
    while (i > 0 && ((unsigned char)s[i] & 0xc0) == 0x80)
        i--;
    s[i] = '\0';
}

static int is_text(const char *mime)
{
    return !strncmp(mime, "text/", 5);
}

static int is_image(const char *mime)
{
    return !strncmp(mime, "image/", 6);
}

/* ---------------------------------------------------------------- store */

static char *store_dir(void)
{
    const char *d = getenv("CLIP_DIR");
    if (d && *d)
        return strdup(d);
    const char *home = getenv("HOME");
    if (!home)
        return NULL;
    char *p = malloc(strlen(home) + 32);
    if (p)
        sprintf(p, "%s/.local/share/clip", home);
    return p;
}

static void free_entries(void)
{
    for (int i = 0; i < app.n; i++) {
        free(app.entries[i].mime);
        free(app.entries[i].snippet);
    }
    free(app.entries);
    app.entries = NULL;
    app.n = 0;
}

static void add_entry_line(char *line)
{
    char *save = NULL;
    char *hash = strtok_r(line, "\t\n", &save);
    char *mime = strtok_r(NULL, "\t\n", &save);
    char *size = strtok_r(NULL, "\t\n", &save);
    char *time = strtok_r(NULL, "\t\n", &save);
    char *pinned = strtok_r(NULL, "\t\n", &save);
    if (!hash || strlen(hash) != 64 || !mime)
        return;
    Entry *e = realloc(app.entries, (app.n + 1) * sizeof *e);
    if (!e)
        return;
    app.entries = e;
    e = &app.entries[app.n++];
    memset(e, 0, sizeof *e);
    memcpy(e->hash, hash, 65);
    e->mime = strdup(mime);
    e->size = size ? strtoull(size, NULL, 10) : 0;
    e->time = time ? strtoll(time, NULL, 10) : 0;
    e->pinned = pinned ? atoi(pinned) : 0;
    if (is_text(e->mime)) {
        char *bp = blob_path(e->hash);
        size_t len = 0;
        char *data = bp ? read_file(bp, 4096, &len) : NULL;
        free(bp);
        if (data) {
            sanitize_utf8(data);
            for (char *q = data; *q; q++)
                if (*q == '\n' || *q == '\r' || *q == '\t')
                    *q = ' ';
            e->snippet = data;
        }
    }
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

/* One command to the daemon, NULL when it is not running. */
static char *daemon_cmd(const char *cmd)
{
    size_t pn = strlen(app.dir) + 16;
    char *path = malloc(pn);
    if (!path)
        return NULL;
    snprintf(path, pn, "%s/clip.sock", app.dir);
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        free(path);
        return NULL;
    }
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof addr.sun_path, "%s", path);
    free(path);
    if (connect(fd, (struct sockaddr *)&addr, sizeof addr) != 0) {
        close(fd);
        return NULL;
    }
    char *out = NULL;
    if (write_all(fd, cmd, strlen(cmd)) && write_all(fd, "\n", 1)) {
        size_t cap = 4096, len = 0;
        out = malloc(cap);
        while (out) {
            if (len == cap) {
                cap *= 2;
                char *nb = realloc(out, cap);
                if (!nb) {
                    free(out);
                    out = NULL;
                    break;
                }
                out = nb;
            }
            ssize_t r = read(fd, out + len, cap - len);
            if (r > 0)
                len += (size_t)r;
            else if (r == 0)
                break;
            else if (errno != EINTR) {
                free(out);
                out = NULL;
                break;
            }
        }
        if (out)
            out[len] = '\0';
    }
    close(fd);
    return out;
}

extern char **environ;
static int g_no_start_daemon;

/* Start clipboard-no-bs-daemon detached: prefer the binary sitting next to
 * this executable (/proc/self/exe), else look it up on PATH. All stdio goes
 * to /dev/null; the child is reparented when the picker exits. */
static int spawn_daemon_once(void)
{
    char exe[4096];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
    const char *path = "clipboard-no-bs-daemon";
    char sibling[4352];
    if (n > 0) {
        exe[n] = '\0';
        char *slash = strrchr(exe, '/');
        if (slash) {
            size_t dirlen = (size_t)(slash - exe);
            snprintf(sibling, sizeof sibling, "%.*s/clipboard-no-bs-daemon",
                     (int)dirlen, exe);
            if (access(sibling, X_OK) == 0)
                path = sibling;
        }
    }
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    char *argv[] = {(char *)path, NULL};
    pid_t pid = 0;
    int rc = (path == sibling || strchr(path, '/'))
                 ? posix_spawn(&pid, path, &fa, NULL, argv, environ)
                 : posix_spawnp(&pid, path, &fa, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    if (getenv("CLIP_DEBUG"))
        fprintf(stderr, "autostart: spawn %s rc=%d pid=%d auto=%d no_start=%d\n",
                path, rc, (int)pid, cfg.auto_start_daemon, g_no_start_daemon);
    return rc == 0;
}

static char *daemon_list_with_autostart(void)
{
    char *list = daemon_cmd("LIST");
    if (list || !cfg.auto_start_daemon || g_no_start_daemon)
        return list;
    if (!spawn_daemon_once())
        return NULL;
    for (int i = 0; i < 60 && !list; i++) {
        usleep(50 * 1000);
        list = daemon_cmd("LIST");
    }
    return list;
}

static int load_entries(void)
{
    if (!app.dir)
        app.dir = store_dir();
    if (!app.dir)
        return 0;
    free_entries();
    char *list = daemon_list_with_autostart();
    g_daemon = list != NULL;
    if (list) {
        char *save = NULL;
        for (char *line = strtok_r(list, "\n", &save); line;
             line = strtok_r(NULL, "\n", &save))
            add_entry_line(line);
        free(list);
    } else {
        size_t n = strlen(app.dir) + 16;
        char *path = malloc(n);
        if (!path)
            return 0;
        snprintf(path, n, "%s/index.tsv", app.dir);
        FILE *f = fopen(path, "r");
        free(path);
        if (!f) {
            free(app.filtered);
            app.filtered = calloc(1, sizeof *app.filtered);
            return 1;
        }
        char *line = NULL;
        size_t linecap = 0;
        while (getline(&line, &linecap, f) > 0)
            add_entry_line(line);
        free(line);
        fclose(f);
    }
    free(app.filtered);
    app.filtered = calloc(app.n ? app.n : 1, sizeof *app.filtered);
    return 1;
}

/* ---------------------------------------------------------------- saved */

/* Favorites kept by the picker itself (pinned clipboard entries are the
 * daemon's). One line per entry: "t<TAB>text" or "g<TAB>gif url". */
typedef struct {
    int kind; /* 0 text, 1 gif */
    char *payload;
    Rid tex; /* runtime only */
} Fav;

static Fav *g_favs;
static int g_nfavs;
static int g_favs_loaded;

static char *fav_path(void)
{
    if (!app.dir)
        return NULL;
    size_t n = strlen(app.dir) + 16;
    char *p = malloc(n);
    if (p)
        snprintf(p, n, "%s/favorites.tsv", app.dir);
    return p;
}

static void fav_load(void)
{
    if (g_favs_loaded)
        return;
    g_favs_loaded = 1;
    char *path = fav_path();
    FILE *f = path ? fopen(path, "r") : NULL;
    free(path);
    if (!f)
        return;
    char *line = NULL;
    size_t cap = 0;
    while (getline(&line, &cap, f) > 0) {
        char *tab = strchr(line, '\t');
        if (!tab || (line[0] != 't' && line[0] != 'g'))
            continue;
        char *end = strpbrk(tab + 1, "\r\n");
        if (end)
            *end = '\0';
        Fav *nf = realloc(g_favs, (g_nfavs + 1) * sizeof *nf);
        if (!nf)
            break;
        g_favs = nf;
        g_favs[g_nfavs].kind = line[0] == 'g';
        g_favs[g_nfavs].payload = strdup(tab + 1);
        g_favs[g_nfavs].tex = R_INVALID_ID;
        g_nfavs++;
    }
    free(line);
    fclose(f);
}

static void fav_save(void)
{
    char *path = fav_path();
    if (!path)
        return;
    size_t n = strlen(path) + 8;
    char *tmp = malloc(n);
    if (!tmp) {
        free(path);
        return;
    }
    snprintf(tmp, n, "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    if (f) {
        for (int i = 0; i < g_nfavs; i++)
            fprintf(f, "%c\t%s\n", g_favs[i].kind ? 'g' : 't',
                    g_favs[i].payload);
        fclose(f);
        rename(tmp, path);
    }
    free(tmp);
    free(path);
}

static int fav_find(int kind, const char *payload)
{
    fav_load();
    for (int i = 0; i < g_nfavs; i++)
        if (g_favs[i].kind == kind && !strcmp(g_favs[i].payload, payload))
            return i;
    return -1;
}

static void fav_toggle(int kind, const char *payload)
{
    int i = fav_find(kind, payload);
    if (i >= 0) {
        defer_tex_destroy(g_favs[i].tex);
        free(g_favs[i].payload);
        memmove(&g_favs[i], &g_favs[i + 1],
                (g_nfavs - i - 1) * sizeof *g_favs);
        g_nfavs--;
    } else {
        Fav *nf = realloc(g_favs, (g_nfavs + 1) * sizeof *nf);
        if (!nf)
            return;
        g_favs = nf;
        g_favs[g_nfavs].kind = kind;
        g_favs[g_nfavs].payload = strdup(payload);
        g_favs[g_nfavs].tex = R_INVALID_ID;
        g_nfavs++;
    }
    fav_save();
}

/* A press held longer than this becomes a long press (add/remove saved). */
#define LONG_PRESS 0.5

static int g_press_ctx = -1;
static int g_press_idx = -1;
static double g_press_time;

/* Returns 0 when unmatched/down, 1 on short-click release, 2 on long press. */
static int press_track(int ctx, int idx, const REvent *ev)
{
    if (ev->type == R_EVENT_MOUSE_DOWN && ev->button == R_MOUSE_LEFT) {
        g_press_ctx = ctx;
        g_press_idx = idx;
        g_press_time = Rget_time();
        return 0;
    }
    if (ev->type == R_EVENT_MOUSE_UP && ev->button == R_MOUSE_LEFT) {
        int matched = (g_press_ctx == ctx && g_press_idx == idx);
        double elapsed = Rget_time() - g_press_time;
        g_press_ctx = -1;
        g_press_idx = -1;
        if (!matched)
            return 0;
        return elapsed > LONG_PRESS ? 2 : 1;
    }
    return 0;
}

/* ---------------------------------------------------------------- thumbs */

static int run_cmd(char *const argv[])
{
    pid_t p = fork();
    if (p == 0) {
        int fd = open("/dev/null", O_RDWR);
        if (fd >= 0) {
            dup2(fd, 1);
            dup2(fd, 2);
            if (fd > 2)
                close(fd);
        }
        execvp(argv[0], argv);
        _exit(127);
    }
    if (p < 0)
        return 0;
    int st = 0;
    waitpid(p, &st, 0);
    return WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

static char *thumb_dir(void)
{
    const char *cache = getenv("XDG_CACHE_HOME");
    char *base;
    if (cache && *cache) {
        base = strdup(cache);
    } else {
        const char *home = getenv("HOME");
        base = home ? path_join3(home, ".cache", "") : NULL;
    }
    if (!base)
        return NULL;
    size_t n = strlen(base) + 32;
    char *dir = malloc(n);
    if (dir)
        snprintf(dir, n, "%s/clip/thumbs", base);
    free(base);
    if (dir)
        mkdir_p(dir);
    return dir;
}

typedef struct {
    char hash[65];
    int w, h;
} DimEntry;

typedef struct ThumbJob {
    char hash[65];
    char *blob_path;
    char *thumb_path;
    int need_dims;
    int need_thumb;
    int w, h;
    int thumb_ok;
    struct ThumbJob *next;
} ThumbJob;

static DimEntry *g_dims;
static int g_ndims;
static int g_dims_loaded;
static int g_dims_dirty;

static pthread_mutex_t g_job_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_job_cond = PTHREAD_COND_INITIALIZER;
static ThumbJob *g_job_head, *g_job_tail;
static ThumbJob *g_done_head, *g_done_tail;
static int g_thumb_workers_started;
static int g_thumb_stop;
static int g_thumb_inflight;
static pthread_t g_thumb_threads[2];

static char *cache_dir(void)
{
    const char *cache = getenv("XDG_CACHE_HOME");
    char *base;
    if (cache && *cache) {
        base = strdup(cache);
    } else {
        const char *home = getenv("HOME");
        base = home ? path_join3(home, ".cache", "") : NULL;
    }
    if (!base)
        return NULL;
    size_t n = strlen(base) + 16;
    char *dir = malloc(n);
    if (dir)
        snprintf(dir, n, "%s/clip", base);
    free(base);
    if (dir)
        mkdir_p(dir);
    return dir;
}

static char *dims_cache_path(void)
{
    char *dir = cache_dir();
    if (!dir)
        return NULL;
    size_t n = strlen(dir) + 16;
    char *p = malloc(n);
    if (p)
        snprintf(p, n, "%s/dims.tsv", dir);
    free(dir);
    return p;
}

static void dims_load(void)
{
    if (g_dims_loaded)
        return;
    g_dims_loaded = 1;
    char *path = dims_cache_path();
    FILE *f = path ? fopen(path, "r") : NULL;
    free(path);
    if (!f)
        return;
    char *line = NULL;
    size_t cap = 0;
    while (getline(&line, &cap, f) > 0) {
        char hash[65];
        int w = 0, h = 0;
        if (sscanf(line, "%64s\t%d\t%d", hash, &w, &h) == 3 &&
            strlen(hash) == 64 && w > 0 && h > 0) {
            DimEntry *nd = realloc(g_dims, (size_t)(g_ndims + 1) * sizeof *nd);
            if (!nd)
                break;
            g_dims = nd;
            memcpy(g_dims[g_ndims].hash, hash, 65);
            g_dims[g_ndims].w = w;
            g_dims[g_ndims].h = h;
            g_ndims++;
        }
    }
    free(line);
    fclose(f);
}

static void dims_save(void)
{
    if (!g_dims_dirty)
        return;
    char *path = dims_cache_path();
    if (!path)
        return;
    size_t n = strlen(path) + 8;
    char *tmp = malloc(n);
    if (!tmp) {
        free(path);
        return;
    }
    snprintf(tmp, n, "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    if (f) {
        for (int i = 0; i < g_ndims; i++)
            fprintf(f, "%s\t%d\t%d\n", g_dims[i].hash, g_dims[i].w,
                    g_dims[i].h);
        if (fclose(f) == 0 && rename(tmp, path) == 0)
            g_dims_dirty = 0;
        else
            unlink(tmp);
    }
    free(tmp);
    free(path);
}

static int dims_lookup(const char *hash, int *w, int *h)
{
    dims_load();
    for (int i = 0; i < g_ndims; i++) {
        if (!strcmp(g_dims[i].hash, hash)) {
            *w = g_dims[i].w;
            *h = g_dims[i].h;
            return 1;
        }
    }
    return 0;
}

static void dims_store(const char *hash, int w, int h)
{
    if (w <= 0 || h <= 0)
        return;
    dims_load();
    for (int i = 0; i < g_ndims; i++) {
        if (!strcmp(g_dims[i].hash, hash)) {
            if (g_dims[i].w != w || g_dims[i].h != h) {
                g_dims[i].w = w;
                g_dims[i].h = h;
                g_dims_dirty = 1;
            }
            return;
        }
    }
    DimEntry *nd = realloc(g_dims, (size_t)(g_ndims + 1) * sizeof *nd);
    if (!nd)
        return;
    g_dims = nd;
    memcpy(g_dims[g_ndims].hash, hash, 65);
    g_dims[g_ndims].w = w;
    g_dims[g_ndims].h = h;
    g_ndims++;
    g_dims_dirty = 1;
}

static int query_dims_sync(const char *blob, int *out_w, int *out_h)
{
    int fds[2];
    if (pipe(fds) != 0)
        return 0;
    pid_t p = fork();
    if (p == 0) {
        dup2(fds[1], 1);
        close(fds[0]);
        close(fds[1]);
        int dn = open("/dev/null", O_WRONLY);
        if (dn >= 0) {
            dup2(dn, 2);
            if (dn > 2)
                close(dn);
        }
        execlp("identify", "identify", "-format", "%w %h", blob, (char *)NULL);
        _exit(127);
    }
    close(fds[1]);
    int ok = 0;
    if (p > 0) {
        char buf[64] = "";
        ssize_t r = read(fds[0], buf, sizeof buf - 1);
        if (r > 0) {
            buf[r] = '\0';
            int w = 0, h = 0;
            if (sscanf(buf, "%d %d", &w, &h) == 2 && w > 0 && h > 0) {
                *out_w = w;
                *out_h = h;
                ok = 1;
            }
        }
        waitpid(p, NULL, 0);
    }
    close(fds[0]);
    return ok;
}

static void *thumb_worker(void *arg)
{
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&g_job_lock);
        while (!g_job_head && !g_thumb_stop)
            pthread_cond_wait(&g_job_cond, &g_job_lock);
        if (!g_job_head && g_thumb_stop) {
            pthread_mutex_unlock(&g_job_lock);
            return NULL;
        }
        ThumbJob *j = g_job_head;
        g_job_head = j->next;
        if (!g_job_head)
            g_job_tail = NULL;
        pthread_mutex_unlock(&g_job_lock);

        if (j->need_dims && j->blob_path)
            query_dims_sync(j->blob_path, &j->w, &j->h);
        if (j->need_thumb && j->blob_path && j->thumb_path) {
            if (access(j->thumb_path, R_OK) == 0) {
                j->thumb_ok = 1;
            } else {
                char *argv[] = {"magick", j->blob_path, "-thumbnail", "96x96",
                                j->thumb_path, NULL};
                int ok = run_cmd(argv);
                if (!ok) {
                    char *argv2[] = {"convert", j->blob_path, "-thumbnail",
                                     "96x96", j->thumb_path, NULL};
                    ok = run_cmd(argv2);
                }
                j->thumb_ok = ok;
            }
        }

        pthread_mutex_lock(&g_job_lock);
        j->next = NULL;
        if (g_done_tail)
            g_done_tail->next = j;
        else
            g_done_head = j;
        g_done_tail = j;
        pthread_mutex_unlock(&g_job_lock);
    }
}

static void thumb_workers_start(void)
{
    if (g_thumb_workers_started)
        return;
    g_thumb_workers_started = 1;
    g_thumb_stop = 0;
    for (int i = 0; i < 2; i++)
        pthread_create(&g_thumb_threads[i], NULL, thumb_worker, NULL);
}

static void thumb_workers_stop(void)
{
    if (!g_thumb_workers_started)
        return;
    pthread_mutex_lock(&g_job_lock);
    g_thumb_stop = 1;
    pthread_cond_broadcast(&g_job_cond);
    pthread_mutex_unlock(&g_job_lock);
    for (int i = 0; i < 2; i++)
        pthread_join(g_thumb_threads[i], NULL);
    ThumbJob *j = g_job_head;
    while (j) {
        ThumbJob *nx = j->next;
        free(j->blob_path);
        free(j->thumb_path);
        free(j);
        j = nx;
    }
    j = g_done_head;
    while (j) {
        ThumbJob *nx = j->next;
        free(j->blob_path);
        free(j->thumb_path);
        free(j);
        j = nx;
    }
    g_job_head = g_job_tail = g_done_head = g_done_tail = NULL;
    g_thumb_inflight = 0;
    g_thumb_workers_started = 0;
}

static int thumb_find_idx(const char *hash)
{
    for (int i = 0; i < g_nthumbs; i++)
        if (!strcmp(g_thumbs[i].hash, hash))
            return i;
    return -1;
}

static void thumb_record(const char *hash, Rid tex)
{
    int idx = thumb_find_idx(hash);
    if (idx >= 0) {
        if (g_thumbs[idx].tex != R_INVALID_ID && g_thumbs[idx].tex != tex)
            defer_tex_destroy(g_thumbs[idx].tex);
        g_thumbs[idx].tex = tex;
        return;
    }
    Thumb *t = realloc(g_thumbs, (size_t)(g_nthumbs + 1) * sizeof *t);
    if (!t) {
        if (tex != R_INVALID_ID)
            Rtexture_destroy(tex);
        return;
    }
    g_thumbs = t;
    memcpy(t[g_nthumbs].hash, hash, 65);
    t[g_nthumbs].tex = tex;
    g_nthumbs++;
}

static char *thumb_path_for(const char *hash)
{
    char *dir = thumb_dir();
    if (!dir)
        return NULL;
    size_t n = strlen(dir) + strlen(hash) + 8;
    char *path = malloc(n);
    if (path)
        snprintf(path, n, "%s/%s.png", dir, hash);
    free(dir);
    return path;
}

static void queue_image_meta(Entry *e, int need_thumb, int need_dims)
{
    if (!need_thumb && !need_dims)
        return;
    /* Mark hash as queued so repeated rebuilds don't spam jobs. */
    if (need_thumb && thumb_find_idx(e->hash) < 0)
        thumb_record(e->hash, R_INVALID_ID);
    char *bp = blob_path(e->hash);
    char *tp = need_thumb ? thumb_path_for(e->hash) : NULL;
    if (!bp) {
        free(tp);
        return;
    }
    ThumbJob *j = calloc(1, sizeof *j);
    if (!j) {
        free(bp);
        free(tp);
        return;
    }
    memcpy(j->hash, e->hash, 65);
    j->blob_path = bp;
    j->thumb_path = tp;
    j->need_dims = need_dims;
    j->need_thumb = need_thumb;

    thumb_workers_start();
    pthread_mutex_lock(&g_job_lock);
    if (g_job_tail)
        g_job_tail->next = j;
    else
        g_job_head = j;
    g_job_tail = j;
    g_thumb_inflight++;
    pthread_cond_signal(&g_job_cond);
    pthread_mutex_unlock(&g_job_lock);
}

static Rid thumb_for(Entry *e)
{
    int idx = thumb_find_idx(e->hash);
    if (idx >= 0)
        return g_thumbs[idx].tex;
    char *p = thumb_path_for(e->hash);
    if (p && access(p, R_OK) == 0) {
        Rid tex = Rtexture_create_from_file(p);
        free(p);
        thumb_record(e->hash, tex);
        return tex;
    }
    free(p);
    queue_image_meta(e, 1, e->iw == 0);
    return R_INVALID_ID;
}

static void ensure_dims(Entry *e)
{
    if (e->iw || !is_image(e->mime))
        return;
    if (dims_lookup(e->hash, &e->iw, &e->ih))
        return;
    /* Only queue if not already queued via thumb_for. */
    if (thumb_find_idx(e->hash) >= 0)
        return;
    queue_image_meta(e, 0, 1);
}

static int drain_thumb_results(void)
{
    pthread_mutex_lock(&g_job_lock);
    ThumbJob *list = g_done_head;
    g_done_head = g_done_tail = NULL;
    pthread_mutex_unlock(&g_job_lock);
    if (!list)
        return 0;
    int changed = 0;
    while (list) {
        ThumbJob *j = list;
        list = j->next;
        if (j->w > 0 && j->h > 0) {
            dims_store(j->hash, j->w, j->h);
            for (int i = 0; i < app.n; i++) {
                if (!strcmp(app.entries[i].hash, j->hash)) {
                    app.entries[i].iw = j->w;
                    app.entries[i].ih = j->h;
                    break;
                }
            }
            changed = 1;
        }
        if (j->need_thumb && j->thumb_ok && j->thumb_path) {
            Rid tex = Rtexture_create_from_file(j->thumb_path);
            if (tex != R_INVALID_ID) {
                thumb_record(j->hash, tex);
                changed = 1;
            }
        }
        free(j->blob_path);
        free(j->thumb_path);
        free(j);
        pthread_mutex_lock(&g_job_lock);
        if (g_thumb_inflight > 0)
            g_thumb_inflight--;
        pthread_mutex_unlock(&g_job_lock);
    }
    dims_save();
    return changed;
}

/* ---------------------------------------------------------------- filter */

/* Subsequence fuzzy match (case-insensitive, skips spaces in needle).
 * max_gap caps the distance between matched characters (0 = unlimited). */
static int fuzzy_match(const char *hay, const char *needle, int max_gap)
{
    if (!hay || !needle || !*needle)
        return 0;
    if (strcasestr(hay, needle))
        return 1;
    const char *p = needle;
    while (*p == ' ')
        p++;
    if (!*p)
        return 1;
    unsigned char first = (unsigned char)tolower((unsigned char)*p);
    for (const char *start = hay; *start; start++) {
        if ((unsigned char)tolower((unsigned char)*start) != first)
            continue;
        const char *h = start + 1;
        const char *q = p + 1;
        int gap = 0;
        while (*q) {
            if (*q == ' ') {
                q++;
                continue;
            }
            unsigned char qc = (unsigned char)tolower((unsigned char)*q);
            int found = 0;
            while (*h) {
                if ((unsigned char)tolower((unsigned char)*h) == qc) {
                    h++;
                    found = 1;
                    gap = 0;
                    break;
                }
                h++;
                gap++;
                if (max_gap > 0 && gap > max_gap)
                    break;
            }
            if (!found)
                break;
            q++;
        }
        if (!*q)
            return 1;
    }
    return 0;
}

static int matches(Entry *e, const char *q)
{
    if (!q || !*q)
        return 1;
    if (strcasestr(e->mime, q))
        return 1;
    if (e->snippet && fuzzy_match(e->snippet, q, 24))
        return 1;
    if (is_text(e->mime) && e->size > 4096) {
        char *bp = blob_path(e->hash);
        size_t len = 0;
        char *full = bp ? read_file(bp, FULLTEXT_SEARCH_LIMIT, &len) : NULL;
        free(bp);
        if (full) {
            int ok = strcasestr(full, q) != NULL;
            free(full);
            return ok;
        }
    }
    return 0;
}

static void filter(void)
{
    app.nf = 0;
    const char *q = app.search ? Rtext_input_get_text(app.search) : "";
    if (app.tab == TAB_FAV) {
        for (int i = 0; i < app.n; i++)
            if (app.entries[i].pinned && matches(&app.entries[i], q))
                app.filtered[app.nf++] = i;
    } else {
        for (int i = 0; i < app.n; i++)
            if (!q || !*q || matches(&app.entries[i], q))
                app.filtered[app.nf++] = i;
    }
    if (app.sel >= app.nf)
        app.sel = app.nf ? app.nf - 1 : 0;
}

/* ---------------------------------------------------------------- layout */

static Rid vbox(Rid parent, float spacing, int fill)
{
    Rid w = Rwidget_add_child(parent, Rwidget_create(R_WIDGET_VBOX));
    Rpanel_set_spacing(w, spacing);
    if (fill)
        Rslot_set_fill(w, 1);
    return w;
}

static Rid hbox(Rid parent, float spacing, int fill)
{
    Rid w = Rwidget_add_child(parent, Rwidget_create(R_WIDGET_HBOX));
    Rpanel_set_spacing(w, spacing);
    if (fill)
        Rslot_set_fill(w, 1);
    return w;
}

static Rid border(Rid parent, float radius, float pad)
{
    Rid w = Rwidget_add_child(parent, Rwidget_create(R_WIDGET_BORDER));
    Rborder_set_corner_radius(w, radius, radius, radius, radius);
    Rborder_set_padding(w, pad, pad, pad, pad);
    return w;
}

static Rid label(Rid parent, const char *text, float size, float opacity)
{
    Rid l = Rwidget_add_child(parent, Rlabel_create(text));
    Rlabel_set_text_size(l, size);
    Rwidget_set_opacity(l, opacity);
    Rslot_set_valign(l, R_VALIGN_CENTER);
    return l;
}

/* The big preview: natural size when the image fits, scaled down otherwise.
 * Returns the height it takes. */
static float preview_size(Entry *e, int *out_w, int *out_h)
{
    int iw = e->iw, ih = e->ih;
    if (!iw || !ih) {
        *out_w = 0;
        *out_h = 0;
        return 0;
    }
    float avail_w = 310.0f, max_h = 130.0f;
    float scale = avail_w / (float)iw;
    if (ih * scale > max_h)
        scale = max_h / (float)ih;
    float h = ih * scale;
    *out_w = (int)(iw * scale);
    *out_h = (int)h;
    return h;
}

static float est_row_height(int fi)
{
    float h = 66.0f;
    if (fi != app.sel)
        return h;
    Entry *e = &app.entries[app.filtered[fi]];
    if (is_image(e->mime)) {
        int w, ph;
        preview_size(e, &w, &ph);
        return h + ph + 10.0f;
    }
    if (e->snippet)
        h += 8.0f + 18.0f * 6;
    return h;
}

static void rebuild_rows(void);
static void rebuild_chips(void);
static void copy_selected(void);
static int on_fav_event(Rid w, const REvent *ev, void *ud);
static void on_fav_clicked(Rid button, void *ud);
static void toggle_pin(int fi);
static void delete_entry(int fi);
static int on_pin_event(Rid w, const REvent *ev, void *ud);
static int on_delete_event(Rid w, const REvent *ev, void *ud);

static int on_row_event(Rid w, const REvent *ev, void *ud)
{
    (void)w;
    int fi = (int)(intptr_t)ud - 1;
    if (ev->type == R_EVENT_MOUSE_DOWN && ev->button == R_MOUSE_LEFT) {
        if (Rwidget_get_type(ev->target) == R_WIDGET_BUTTON)
            return 0;
        app.sel = fi;
        if (ev->clicks >= 2) {
            copy_selected();
            return 1;
        }
        rebuild_rows();
        return 1;
    }
    return 0;
}

static Rid row_icon(Rid parent, const char *icon, float r, float g, float b,
                    float a, RWidgetEventCallback cb, int fi)
{
    Rid box = Rwidget_add_child(parent, Rwidget_create(R_WIDGET_BORDER));
    Rborder_set_corner_radius(box, 7, 7, 7, 7);
    Rborder_set_padding(box, 5, 5, 5, 5);
    Rborder_set_background(box, 1, 1, 1, 0.04f);
    Rid im = Rwidget_add_child(box, Rwidget_create(R_WIDGET_IMAGE));
    Rimage_set_texture(im, Ricon_get(icon));
    Rimage_set_tint_color(im, r, g, b, a);
    Rwidget_set_size(im, 13, 13);
    Rwidget_set_event_callback(box, cb, (void *)(intptr_t)(fi + 1));
    Rslot_set_valign(box, R_VALIGN_CENTER);
    return box;
}

static const char *entry_icon_name(Entry *e)
{
    if (!strncmp(e->mime, "text/html", 9))
        return "code";
    if (e->snippet && (!strncmp(e->snippet, "http://", 7) ||
                       !strncmp(e->snippet, "https://", 8)))
        return "link";
    return "file";
}

static Rid row_badge_icon(Rid parent, const char *icon_name)
{
    Rid badge = Rwidget_add_child(parent, Rwidget_create(R_WIDGET_BORDER));
    Rborder_set_corner_radius(badge, 8, 8, 8, 8);
    Rborder_set_background(badge, 1.0f, 1.0f, 1.0f, 0.06f);
    Rborder_set_outline(badge, 1.0f, 1.0f, 1.0f, 1.0f, 0.08f);
    Rwidget_set_size(badge, 44, 44);
    Rslot_set_valign(badge, R_VALIGN_CENTER);
    Rid icon = Rwidget_add_child(badge, Rwidget_create(R_WIDGET_IMAGE));
    Rimage_set_texture(icon, Ricon_get(icon_name));
    Rimage_set_tint_text(icon, 1);
    Rwidget_set_size(icon, 20, 20);
    Rslot_set_valign(icon, R_VALIGN_CENTER);
    Rslot_set_halign(icon, R_HALIGN_CENTER);
    return badge;
}

static void rebuild_rows(void)
{
    flush_deferred_tex();
    Rwidget_clear_children(app.listbox);
    defer_tex_destroy(app.preview_tex);
    app.preview_tex = R_INVALID_ID;

    if (app.sel >= 0 && app.sel < app.nf) {
        Entry *e = &app.entries[app.filtered[app.sel]];
        if (is_image(e->mime)) {
            ensure_dims(e);
            char *bp = blob_path(e->hash);
            if (bp) {
                app.preview_tex = Rtexture_create_from_file(bp);
                free(bp);
            }
        }
    }

    for (int fi = 0; fi < app.nf && fi < cfg.max_rows; fi++) {
        Entry *e = &app.entries[app.filtered[fi]];
        int selected = fi == app.sel;
        Rid row = border(app.listbox, 12, 10);
        if (selected) {
            Rborder_set_background(row, 0.42f, 0.48f, 0.66f, 0.28f);
            Rborder_set_outline(row, 1.0f, 0.62f, 0.68f, 0.85f, 0.35f);
        } else {
            Rborder_set_background(row, 1.0f, 1.0f, 1.0f, 0.03f);
        }
        Rwidget_set_event_callback(row, on_row_event,
                                   (void *)(intptr_t)(fi + 1));

        Rid col = vbox(row, 8, 1);
        Rid top = hbox(col, 12, 0);

        if (is_image(e->mime)) {
            ensure_dims(e);
            Rid tex = thumb_for(e);
            if (tex != R_INVALID_ID) {
                Rid img = Rwidget_add_child(top, Rwidget_create(R_WIDGET_IMAGE));
                Rimage_set_texture(img, tex);
                Rimage_set_stretch(img, R_STRETCH_COVER);
                Rimage_set_corner_radius(img, 8);
                Rwidget_set_size(img, 44, 44);
            } else {
                row_badge_icon(top, "image");
            }
        } else {
            row_badge_icon(top, entry_icon_name(e));
        }

        Rid mid = vbox(top, 2, 1);
        char primary[256];
        if (is_image(e->mime))
            snprintf(primary, sizeof primary, "Image");
        else
            snprintf(primary, sizeof primary, "%s",
                     e->snippet && e->snippet[0] ? e->snippet : e->mime);
        utf8_trunc(primary, 120);
        label(mid, primary, 15, 0.95f);
        char sub[160];
        if (e->size < 1024)
            snprintf(sub, sizeof sub, "%s  ·  %llu B", e->mime, e->size);
        else if (e->size < 1024ull * 1024ull)
            snprintf(sub, sizeof sub, "%s  ·  %.1f KB", e->mime,
                     (double)e->size / 1024.0);
        else
            snprintf(sub, sizeof sub, "%s  ·  %.1f MB", e->mime,
                     (double)e->size / (1024.0 * 1024.0));
        label(mid, sub, 11, 0.5f);

        Rid right = vbox(top, 2, 0);
        char meta[64] = "";
        if (is_image(e->mime) && e->iw)
            snprintf(meta, sizeof meta, "%s%d × %d", e->pinned ? "★  " : "",
                     e->iw, e->ih);
        else if (e->pinned)
            snprintf(meta, sizeof meta, "★");
        Rid ml = label(right, meta, 11, 0.5f);
        Rslot_set_halign(right, R_HALIGN_RIGHT);
        Rslot_set_halign(ml, R_HALIGN_RIGHT);
        Rid pin = row_icon(top, "heart", 1.0f, e->pinned ? 0.35f : 1.0f,
                           e->pinned ? 0.45f : 1.0f, e->pinned ? 1.0f : 0.6f,
                           on_pin_event, fi);
        Rwidget_set_tooltip(pin, e->pinned ? "Unpin" : "Pin to favorites");
        Rid del = row_icon(top, "delete", 1, 1, 1, 0.55f, on_delete_event, fi);
        Rwidget_set_tooltip(del, "Delete");

        if (selected && is_image(e->mime) && app.preview_tex != R_INVALID_ID) {
            int pw, ph;
            preview_size(e, &pw, &ph);
            if (pw > 0 && ph > 0) {
                Rid img = Rwidget_add_child(col, Rwidget_create(R_WIDGET_IMAGE));
                Rimage_set_texture(img, app.preview_tex);
                Rimage_set_stretch(img, R_STRETCH_FIT);
                Rimage_set_corner_radius(img, 8);
                Rwidget_set_size(img, pw, ph);
                Rslot_set_halign(img, R_HALIGN_CENTER);
            }
        } else if (selected && !is_image(e->mime) && e->snippet) {
            char *bp = blob_path(e->hash);
            size_t len = 0;
            char *text = bp ? read_file(bp, 16 * 1024, &len) : NULL;
            free(bp);
            if (text) {
                sanitize_utf8(text);
                utf8_trunc(text, 700);
                Rid pv = Rwidget_add_child(col, Rlabel_create(text));
                Rlabel_set_wrap(pv, 1);
                Rlabel_set_text_size(pv, 13);
                Rwidget_set_opacity(pv, 0.75f);
                free(text);
            }
        }
    }

    if (app.tab == TAB_FAV) {
        fav_load();
        const char *q = app.search ? Rtext_input_get_text(app.search) : "";
        int shown_favs = 0;
        for (int i = 0; i < g_nfavs; i++)
            if (!q || !*q || fuzzy_match(g_favs[i].payload, q, 24))
                shown_favs++;
        if (shown_favs > 0) {
            Rid ttl = Rwidget_add_child(app.listbox, Rlabel_create("Saved"));
            Rlabel_set_text_size(ttl, 12);
            Rwidget_set_opacity(ttl, 0.6f);
            Rid wrap = Rwidget_add_child(app.listbox,
                                         Rwidget_create(R_WIDGET_WRAP_BOX));
            Rpanel_set_spacing(wrap, 8);
            for (int i = 0; i < g_nfavs; i++) {
                if (q && *q && !fuzzy_match(g_favs[i].payload, q, 24))
                    continue;
                if (g_favs[i].kind == 0) {
                    Rid b = Rwidget_add_child(wrap,
                                              Rbutton_create(g_favs[i].payload));
                    Rbutton_set_style(b, R_BUTTON_FLAT);
                    Rbutton_set_clicked_callback(b, on_fav_clicked,
                                                 (void *)(intptr_t)(i + 1));
                    Rwidget_set_event_callback(b, on_fav_event,
                                               (void *)(intptr_t)(i + 1));
                } else {
                    Rid card = border(wrap, 10, 4);
                    Rborder_set_background(card, 1, 1, 1, 0.05f);
                    Rwidget_set_event_callback(card, on_fav_event,
                                               (void *)(intptr_t)(i + 1));
                    Rid img = Rwidget_add_child(card,
                                                Rwidget_create(R_WIDGET_IMAGE));
                    if (g_favs[i].tex == R_INVALID_ID)
                        g_favs[i].tex =
                            Rtexture_create_from_url_async(g_favs[i].payload);
                    Rimage_set_texture(img, g_favs[i].tex);
                    Rimage_set_stretch(img, R_STRETCH_COVER);
                    Rimage_set_corner_radius(img, 7);
                    Rwidget_set_size(img, 148, 104);
                }
            }
        }
    }

    /* keep the selected row in view */
    if (app.nf > 0) {
        float y = 0;
        float view = (float)cfg.window_height - 140.0f;
        if (view < 160.0f)
            view = 160.0f;
        for (int i = 0; i < app.sel && i < cfg.max_rows; i++)
            y += est_row_height(i) + 8;
        float h = est_row_height(app.sel);
        float ox, oy;
        Rscroll_box_get_offset(app.scroll, &ox, &oy);
        if (y < oy)
            oy = y;
        else if (y + h > oy + view)
            oy = y + h - view;
        if (oy < 0)
            oy = 0;
        Rscroll_box_set_offset(app.scroll, 0, oy);
    }
}

/* ---------------------------------------------------------------- actions */

static void spawn_holder(const char *mime, const char *data, size_t len)
{
    int fds[2];
    if (pipe(fds) != 0)
        return;
    RNativeWindow native;
    memset(&native, 0, sizeof native);
    int on_wayland = Rwindow_get_native_handle(app.window, &native) &&
                     native.system == R_WINDOW_SYSTEM_WAYLAND;
    pid_t p = fork();
    if (p == 0) {
        dup2(fds[0], 0);
        close(fds[0]);
        close(fds[1]);
        if (on_wayland) {
            const char *t =
                !strcmp(mime, "text/plain") ? "text/plain;charset=utf-8" : mime;
            execlp("wl-copy", "wl-copy", "--type", t, (char *)NULL);
        } else {
            const char *t = !strcmp(mime, "text/plain") ? "UTF8_STRING" : mime;
            execlp("xclip", "xclip", "-selection", "clipboard", "-t", t, "-i",
                   (char *)NULL);
        }
        _exit(127);
    }
    close(fds[0]);
    if (p > 0) {
        size_t off = 0;
        while (off < len) {
            ssize_t w = write(fds[1], data + off, len - off);
            if (w <= 0)
                break;
            off += (size_t)w;
        }
    }
    close(fds[1]);
}

static void show_status(const char *msg, double seconds)
{
    if (!app.status_label)
        return;
    Rlabel_set_text(app.status_label, msg);
    app.status_until = Rget_time() + seconds;
}

static void maybe_auto_paste(void)
{
    if (!cfg.auto_paste)
        return;
    RNativeWindow native;
    memset(&native, 0, sizeof native);
    int on_wayland = Rwindow_get_native_handle(app.window, &native) &&
                     native.system == R_WINDOW_SYSTEM_WAYLAND;
    pid_t p = fork();
    if (p == 0) {
        setsid();
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) {
            dup2(dn, 0);
            dup2(dn, 1);
            dup2(dn, 2);
            if (dn > 2)
                close(dn);
        }
        if (on_wayland)
            execlp("sh", "sh", "-c", "sleep 0.12; wtype -M ctrl v -m ctrl",
                   (char *)NULL);
        else
            execlp("sh", "sh", "-c",
                   "sleep 0.12; xdotool key --clearmodifiers ctrl+v",
                   (char *)NULL);
        _exit(127);
    }
}

/* Strip HTML tags, decode common entities, and normalize control chars. */
static char *to_plain_text(const char *src, size_t len, const char *mime,
                           size_t *out_len)
{
    int is_html = !strncmp(mime, "text/html", 9);
    char *out = malloc(len + 1);
    if (!out)
        return NULL;
    size_t j = 0;
    int in_tag = 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)src[i];
        if (is_html) {
            if (c == '<') {
                if (i + 3 < len && !strncasecmp(src + i, "<br", 3))
                    out[j++] = '\n';
                in_tag = 1;
                continue;
            }
            if (in_tag) {
                if (c == '>')
                    in_tag = 0;
                continue;
            }
            if (c == '&') {
                if (!strncmp(src + i, "&amp;", 5)) {
                    out[j++] = '&';
                    i += 4;
                    continue;
                } else if (!strncmp(src + i, "&lt;", 4)) {
                    out[j++] = '<';
                    i += 3;
                    continue;
                } else if (!strncmp(src + i, "&gt;", 4)) {
                    out[j++] = '>';
                    i += 3;
                    continue;
                } else if (!strncmp(src + i, "&quot;", 6)) {
                    out[j++] = '"';
                    i += 5;
                    continue;
                } else if (!strncmp(src + i, "&#39;", 5)) {
                    out[j++] = '\'';
                    i += 4;
                    continue;
                } else if (!strncmp(src + i, "&nbsp;", 6)) {
                    out[j++] = ' ';
                    i += 5;
                    continue;
                }
            }
        }
        if (c == '\r')
            continue;
        if (c < 0x20 && c != '\n' && c != '\t')
            continue;
        out[j++] = (char)c;
    }
    out[j] = '\0';
    if (out_len)
        *out_len = j;
    return out;
}

static void spawn_holder_file(const char *mime, const char *path,
                              int unlink_after);
static void update_header(void);

static void copy_selected_mode(int keep_open, int plain_text)
{
    if (app.sel >= 0 && app.sel < app.nf) {
        Entry *e = &app.entries[app.filtered[app.sel]];
        char *bp = blob_path(e->hash);
        if (bp) {
            if (plain_text && is_text(e->mime)) {
                size_t len = 0;
                char *data = read_file(bp, (size_t)-1, &len);
                if (data) {
                    size_t plen = 0;
                    char *plain = to_plain_text(data, len, e->mime, &plen);
                    if (plain) {
                        spawn_holder("text/plain", plain, plen);
                        free(plain);
                    }
                    free(data);
                }
            } else {
                spawn_holder_file(e->mime, bp, 0);
            }
            free(bp);
        }
        if (keep_open) {
            show_status(plain_text ? "Copied plain text" : "Copied", 1.8);
            return;
        }
        maybe_auto_paste();
    }
    Rquit(0);
}

static void copy_selected(void)
{
    copy_selected_mode(0, 0);
}

static void refresh_all(void)
{
    int keep = app.sel;
    load_entries();
    filter();
    app.sel = keep < app.nf ? keep : (app.nf ? app.nf - 1 : 0);
    update_header();
    rebuild_rows();
}

static void toggle_pin(int fi)
{
    if (fi < 0 || fi >= app.nf)
        return;
    Entry *e = &app.entries[app.filtered[fi]];
    char cmd[160];
    snprintf(cmd, sizeof cmd, "PIN %s %d", e->hash, e->pinned ? 0 : 1);
    char *r = daemon_cmd(cmd);
    if (!r)
        return;
    free(r);
    refresh_all();
}

static void delete_entry(int fi)
{
    if (fi < 0 || fi >= app.nf)
        return;
    Entry *e = &app.entries[app.filtered[fi]];
    char cmd[160];
    snprintf(cmd, sizeof cmd, "DELETE %s", e->hash);
    char *r = daemon_cmd(cmd);
    if (!r)
        return;
    free(r);
    refresh_all();
}

static int on_pin_event(Rid w, const REvent *ev, void *ud)
{
    (void)w;
    if (ev->type != R_EVENT_MOUSE_DOWN || ev->button != R_MOUSE_LEFT)
        return 0;
    toggle_pin((int)(intptr_t)ud - 1);
    return 1;
}

static int on_delete_event(Rid w, const REvent *ev, void *ud)
{
    (void)w;
    if (ev->type != R_EVENT_MOUSE_DOWN || ev->button != R_MOUSE_LEFT)
        return 0;
    delete_entry((int)(intptr_t)ud - 1);
    return 1;
}

static int clear_armed;

static void on_clear_clicked(Rid button, void *ud)
{
    (void)ud;
    if (!clear_armed) {
        clear_armed = 1;
        Rbutton_set_text(button, "Click again to clear");
        return;
    }
    clear_armed = 0;
    Rbutton_set_text(button, "Clear all");
    char *r = daemon_cmd("CLEAR");
    free(r);
    refresh_all();
}

static void on_search_changed(Rid input, const char *text, void *user_data)
{
    (void)input;
    (void)text;
    (void)user_data;
    if (clear_armed) {
        clear_armed = 0;
        Rbutton_set_text(app.clear_btn, "Clear all");
    }
    app.sel = 0;
    filter();
    rebuild_rows();
    update_header();
}

static void on_commit(Rid input, const char *text, void *user_data)
{
    (void)input;
    (void)text;
    (void)user_data;
    copy_selected();
}

static void move_selection(int delta)
{
    if (!app.nf)
        return;
    int sel = app.sel + delta;
    if (sel < 0)
        sel = 0;
    if (sel >= app.nf)
        sel = app.nf - 1;
    app.sel = sel;
    rebuild_rows();
    update_header();
}

/* Tab cycling: like Down/Up but wraps around the filtered results (the
 * find-in-page behaviour: Tab, Tab, Tab to the match you want, Enter). */
static void move_selection_wrap(int delta)
{
    if (!app.nf)
        return;
    app.sel = ((app.sel + delta) % app.nf + app.nf) % app.nf;
    rebuild_rows();
    update_header();
}

static float clampf(float v, float lo, float hi);
static void save_config(void);
static void rebuild_settings(void);
static void rebuild_sources_panel(void);

static void apply_zoom(float new_scale)
{
    cfg.ui_scale = clampf(new_scale, SCALE_MIN, SCALE_MAX);
    Rset_ui_scale(cfg.ui_scale);
    save_config();
    char msg[64];
    snprintf(msg, sizeof msg, "UI scale: %.0f%%", cfg.ui_scale * 100.0f);
    show_status(msg, 1.8);
    if (app.tab == TAB_SETTINGS)
        rebuild_settings();
}

/* The search field keeps the focus, so Up/Down/Shift+Enter/Ctrl+Shift+C
 * and zoom shortcuts are intercepted before any widget sees them. */
static int on_window_event(Rid window, const REvent *ev, void *ud)
{
    (void)window;
    (void)ud;
    if (ev->type != R_EVENT_KEY_DOWN)
        return 0;
    if (ev->modifiers & R_MOD_CTRL) {
        if (ev->key == R_KEY_EQUAL) {
            apply_zoom(cfg.ui_scale + 0.1f);
            return 1;
        }
        if (ev->key == R_KEY_MINUS) {
            apply_zoom(cfg.ui_scale - 0.1f);
            return 1;
        }
        if (ev->key == R_KEY_0) {
            apply_zoom(1.0f);
            return 1;
        }
        if ((ev->modifiers & R_MOD_SHIFT) && ev->key == R_KEY_C &&
            (app.tab == TAB_CLIP || app.tab == TAB_FAV)) {
            copy_selected_mode(0, 1);
            return 1;
        }
    }
    if (app.tab != TAB_CLIP && app.tab != TAB_FAV)
        return 0;
    if (ev->key == R_KEY_ENTER && (ev->modifiers & R_MOD_SHIFT)) {
        copy_selected_mode(1, 0);
        return 1;
    }
    if (ev->key == R_KEY_TAB) {
        move_selection_wrap((ev->modifiers & R_MOD_SHIFT) ? -1 : 1);
        return 1;
    }
    if ((ev->modifiers & R_MOD_CTRL) && ev->key == R_KEY_G) {
        move_selection_wrap((ev->modifiers & R_MOD_SHIFT) ? -1 : 1);
        return 1;
    }
    if (ev->key == R_KEY_DOWN) {
        move_selection(1);
        return 1;
    }
    if (ev->key == R_KEY_UP) {
        move_selection(-1);
        return 1;
    }
    return 0;
}

static void on_action(Rid sender, const char *action, void *user_data)
{
    (void)sender;
    (void)user_data;
    if (!strcmp(action, "clip.down"))
        move_selection(1);
    else if (!strcmp(action, "clip.up"))
        move_selection(-1);
    else if (!strcmp(action, "clip.copy"))
        copy_selected();
    else if (!strcmp(action, "clip.pin"))
        toggle_pin(app.sel);
}

/* ---------------------------------------------------------------- tabs */

static void update_header(void)
{
    char h[96];
    switch (app.tab) {
    case TAB_CLIP:
        snprintf(h, sizeof h, "Clipboard history  ·  %d", app.nf);
        break;
    case TAB_FAV:
        snprintf(h, sizeof h, "Favorites  ·  %d", app.nf);
        break;
    case TAB_EMOJI:
        snprintf(h, sizeof h, "Emoji");
        break;
    case TAB_GIF:
        snprintf(h, sizeof h, "GIF");
        break;
    case TAB_KAOMOJI:
        snprintf(h, sizeof h, "Kaomoji");
        break;
    case TAB_SYMBOLS:
        snprintf(h, sizeof h, "Symbols");
        break;
    case TAB_SETTINGS:
        snprintf(h, sizeof h, "Settings");
        break;
    default:
        h[0] = '\0';
    }
    if (!g_daemon)
        snprintf(h + strlen(h), sizeof h - strlen(h), "   ·   clipboard-no-bs-daemon off");
    if ((app.tab == TAB_CLIP || app.tab == TAB_FAV) && app.nf > 0 &&
        app.search && app.search != R_INVALID_ID) {
        const char *q = Rtext_input_get_text(app.search);
        if (q && *q)
            snprintf(h + strlen(h), sizeof h - strlen(h),
                     "   \u00b7   match %d/%d", app.sel + 1, app.nf);
    }
    Rlabel_set_text(app.header, h);
}

static const char *const *tab_items(int *count)
{
    switch (app.tab) {
    case TAB_KAOMOJI:
        *count = COUNT(g_kaomoji);
        return g_kaomoji;
    case TAB_SYMBOLS:
        *count = COUNT(g_symbols);
        return g_symbols;
    default:
        *count = 0;
        return NULL;
    }
}

static const char *chip_text(int idx)
{
    if (app.tab == TAB_EMOJI)
        return (idx >= 0 && idx < EMOJI_COUNT) ? g_emoji[idx].emoji : NULL;
    int n;
    const char *const *arr = tab_items(&n);
    return (arr && idx >= 0 && idx < n) ? arr[idx] : NULL;
}

static int on_chip_event(Rid w, const REvent *ev, void *ud)
{
    (void)w;
    int idx = (int)(intptr_t)ud - 1;
    if (press_track(0, idx, ev) != 2)
        return 0;
    const char *text = chip_text(idx);
    if (text) {
        fav_toggle(0, text);
        rebuild_chips();
    }
    return 1;
}

static void on_chip_clicked(Rid button, void *ud)
{
    (void)button;
    int idx = (int)(intptr_t)ud - 1;
    const char *text = NULL;
    if (app.tab == TAB_EMOJI) {
        if (idx >= 0 && idx < EMOJI_COUNT)
            text = g_emoji[idx].emoji;
    } else {
        int n;
        const char *const *arr = tab_items(&n);
        if (arr && idx >= 0 && idx < n)
            text = arr[idx];
    }
    if (!text)
        return;
    spawn_holder("text/plain", text, strlen(text));
    maybe_auto_paste();
    Rquit(0);
}

#define CHIP_PAGE 120

static void rebuild_chips(void)
{
    Rwidget_clear_children(app.chip_box);
    if (app.tab == TAB_EMOJI) {
        int pages = (EMOJI_COUNT + CHIP_PAGE - 1) / CHIP_PAGE;
        if (app.chip_page >= pages)
            app.chip_page = pages - 1;
        if (app.chip_page < 0)
            app.chip_page = 0;
        int first = app.chip_page * CHIP_PAGE;
        int last = first + CHIP_PAGE;
        if (last > EMOJI_COUNT)
            last = EMOJI_COUNT;
        for (int i = first; i < last; i++) {
            Rid b = Rwidget_add_child(app.chip_box,
                                      Rbutton_create(g_emoji[i].emoji));
            Rbutton_set_style(b, fav_find(0, g_emoji[i].emoji) >= 0
                                     ? R_BUTTON_PRIMARY
                                     : R_BUTTON_FLAT);
            Rbutton_set_clicked_callback(b, on_chip_clicked,
                                         (void *)(intptr_t)(i + 1));
            Rwidget_set_event_callback(b, on_chip_event,
                                       (void *)(intptr_t)(i + 1));
        }
        char lbl[160];
        snprintf(lbl, sizeof lbl, "%s  ·  %d / %d",
                 g_emoji[first].group < EMOJI_GROUP_COUNT
                     ? g_emoji_groups[g_emoji[first].group]
                     : "",
                 app.chip_page + 1, pages);
        Rlabel_set_text(app.chip_page_label, lbl);
        Rwidget_set_visibility(app.chip_pager, R_VISIBLE);
        return;
    }
    Rwidget_set_visibility(app.chip_pager, R_COLLAPSED);
    int n;
    const char *const *arr = tab_items(&n);
    for (int i = 0; arr && i < n; i++) {
        Rid b = Rwidget_add_child(app.chip_box, Rbutton_create(arr[i]));
        Rbutton_set_style(b, fav_find(0, arr[i]) >= 0 ? R_BUTTON_PRIMARY
                                                      : R_BUTTON_FLAT);
        Rbutton_set_clicked_callback(b, on_chip_clicked,
                                     (void *)(intptr_t)(i + 1));
        Rwidget_set_event_callback(b, on_chip_event,
                                   (void *)(intptr_t)(i + 1));
    }
}

static void on_chip_page(Rid b, void *ud)
{
    (void)b;
    app.chip_page += (int)(intptr_t)ud;
    rebuild_chips();
}

/* ---------------------------------------------------------------- gif */

static char *config_dir(void)
{
    const char *xdg = getenv("XDG_CONFIG_HOME");
    char *base;
    if (xdg && *xdg) {
        base = strdup(xdg);
    } else {
        const char *home = getenv("HOME");
        base = home ? path_join3(home, ".config", "") : NULL;
    }
    if (!base)
        return NULL;
    size_t n = strlen(base) + 16;
    char *dir = malloc(n);
    if (dir)
        snprintf(dir, n, "%s/clip", base);
    free(base);
    if (dir)
        mkdir_p(dir);
    return dir;
}

static char *config_path(void)
{
    char *dir = config_dir();
    if (!dir)
        return NULL;
    size_t n = strlen(dir) + 20;
    char *p = malloc(n);
    if (p)
        snprintf(p, n, "%s/config.conf", dir);
    free(dir);
    return p;
}

static float clampf(float v, float lo, float hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static int clampi(int v, int lo, int hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static void write_default_config(const char *path)
{
    FILE *f = fopen(path, "w");
    if (!f)
        return;
    fprintf(f,
            "# clipboard-no-bs configuration\n"
            "\n"
            "# Overall UI scale multiplier on top of monitor scale (0.5 .. 2.5)\n"
            "ui_scale=1.0\n"
            "\n"
            "# Font/text scale multiplier (0.5 .. 2.5; e.g. 1.2 = 20%% larger)\n"
            "font_scale=1.0\n"
            "\n"
            "# Window size in logical units\n"
            "window_width=760\n"
            "window_height=620\n"
            "\n"
            "# Theme: glass-dark, glass-light, dark, light,\n"
            "#        high-contrast-dark, high-contrast-light\n"
            "theme=glass-dark\n"
            "\n"
            "# Maximum clipboard rows shown (10 .. 500)\n"
            "max_rows=60\n"
            "\n"
            "# Auto-paste after copying (wtype on Wayland, xdotool on X11): 0=off, 1=on\n"
            "auto_paste=0\n"
            "\n"
            "# Capture PRIMARY (middle-click) selection in clipboard-no-bs-daemon: 0=off, 1=on\n"
            "capture_primary=0\n"
            "\n"
            "# Start clipboard-no-bs-daemon automatically if it is not running: 0=off, 1=on\n"
            "auto_start_daemon=1\n"
            "\n"
            "# Optional auto-clear TTL in hours (0 = never expire)\n"
            "auto_clear_unpinned_hours=0\n"
            "auto_clear_pinned_hours=0\n");
    fclose(f);
}

static void save_config(void)
{
    char *path = config_path();
    if (!path)
        return;
    size_t n = strlen(path) + 8;
    char *tmp = malloc(n);
    if (!tmp) {
        free(path);
        return;
    }
    snprintf(tmp, n, "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    if (f) {
        fprintf(f,
                "# clipboard-no-bs configuration\n"
                "\n"
                "# Overall UI scale multiplier on top of monitor scale (0.5 .. 2.5)\n"
                "ui_scale=%.2f\n"
                "\n"
                "# Font/text scale multiplier (0.5 .. 2.5; e.g. 1.2 = 20%% larger)\n"
                "font_scale=%.2f\n"
                "\n"
                "# Window size in logical units\n"
                "window_width=%d\n"
                "window_height=%d\n"
                "\n"
                "# Theme: glass-dark, glass-light, dark, light,\n"
                "#        high-contrast-dark, high-contrast-light\n"
                "theme=%s\n"
                "\n"
                "# Maximum clipboard rows shown (10 .. 500)\n"
                "max_rows=%d\n"
                "\n"
                "# Auto-paste after copying (wtype on Wayland, xdotool on X11): 0=off, 1=on\n"
                "auto_paste=%d\n"
                "\n"
                "# Capture PRIMARY (middle-click) selection in clipboard-no-bs-daemon: 0=off, 1=on\n"
                "capture_primary=%d\n"
                "\n"
                "# Start clipboard-no-bs-daemon automatically if it is not running: 0=off, 1=on\n"
                "auto_start_daemon=%d\n"
                "\n"
                "# Optional auto-clear TTL in hours (0 = never expire)\n"
                "auto_clear_unpinned_hours=%d\n"
                "auto_clear_pinned_hours=%d\n",
                cfg.ui_scale, cfg.font_scale, cfg.window_width,
                cfg.window_height, cfg.theme, cfg.max_rows, cfg.auto_paste,
                cfg.capture_primary, cfg.auto_start_daemon,
                cfg.auto_clear_unpinned_hours,
                cfg.auto_clear_pinned_hours);
        if (fclose(f) == 0)
            rename(tmp, path);
        else
            unlink(tmp);
    }
    free(tmp);
    free(path);
}

static char *str_trim_dup(const char *s);

static void load_config(void)
{
    char *path = config_path();
    if (!path)
        return;
    FILE *f = fopen(path, "r");
    if (!f) {
        write_default_config(path);
        free(path);
        return;
    }
    char *line = NULL;
    size_t cap = 0;
    while (getline(&line, &cap, f) > 0) {
        char *t = str_trim_dup(line);
        if (!t || !*t || *t == '#') {
            free(t);
            continue;
        }
        char *eq = strchr(t, '=');
        if (!eq) {
            free(t);
            continue;
        }
        *eq = '\0';
        char *k = str_trim_dup(t);
        char *v = str_trim_dup(eq + 1);
        if (k && v && *k && *v) {
            if (!strcmp(k, "ui_scale")) {
                cfg.ui_scale = clampf(strtof(v, NULL), SCALE_MIN, SCALE_MAX);
            } else if (!strcmp(k, "font_scale")) {
                cfg.font_scale = clampf(strtof(v, NULL), SCALE_MIN, SCALE_MAX);
            } else if (!strcmp(k, "font_size")) {
                float px = strtof(v, NULL);
                if (px > 0.0f)
                    cfg.font_scale =
                        clampf(px / 13.0f, SCALE_MIN, SCALE_MAX);
            } else if (!strcmp(k, "window_width")) {
                cfg.window_width = clampi(atoi(v), 480, 1920);
            } else if (!strcmp(k, "window_height")) {
                cfg.window_height = clampi(atoi(v), 360, 1440);
            } else if (!strcmp(k, "max_rows")) {
                cfg.max_rows = clampi(atoi(v), 10, 500);
            } else if (!strcmp(k, "auto_paste")) {
                cfg.auto_paste = atoi(v) ? 1 : 0;
            } else if (!strcmp(k, "capture_primary")) {
                cfg.capture_primary = atoi(v) ? 1 : 0;
            } else if (!strcmp(k, "auto_start_daemon")) {
                cfg.auto_start_daemon = atoi(v) ? 1 : 0;
            } else if (!strcmp(k, "auto_clear_unpinned_hours")) {
                cfg.auto_clear_unpinned_hours = clampi(atoi(v), 0, 87600);
            } else if (!strcmp(k, "auto_clear_pinned_hours")) {
                cfg.auto_clear_pinned_hours = clampi(atoi(v), 0, 87600);
            } else if (!strcmp(k, "theme")) {
                snprintf(cfg.theme, sizeof cfg.theme, "%s", v);
            }
        }
        free(k);
        free(v);
        free(t);
    }
    free(line);
    fclose(f);
    free(path);
}

static RTheme resolve_theme(const char *name)
{
    if (!name || !*name || !strcmp(name, "glass-dark"))
        return R_THEME_GLASS_DARK;
    if (!strcmp(name, "glass-light"))
        return R_THEME_GLASS_LIGHT;
    if (!strcmp(name, "dark"))
        return R_THEME_DARK;
    if (!strcmp(name, "light"))
        return R_THEME_LIGHT;
    if (!strcmp(name, "high-contrast-dark"))
        return R_THEME_HIGH_CONTRAST_DARK;
    if (!strcmp(name, "high-contrast-light"))
        return R_THEME_HIGH_CONTRAST_LIGHT;
    return R_THEME_GLASS_DARK;
}

static char *gif_sources_path(void)
{
    char *dir = config_dir();
    if (!dir)
        return NULL;
    size_t n = strlen(dir) + 24;
    char *p = malloc(n);
    if (p)
        snprintf(p, n, "%s/gif-sources.conf", dir);
    free(dir);
    return p;
}

static void on_add_source(Rid b, void *ud);
static int load_gif_sources(char ***out)
{
    static const char *const defs[] = {
        "https://giphy.com/search/%s",
        "https://tenor.com/search/%s-gifs",
    };
    char *path = gif_sources_path();
    FILE *f = path ? fopen(path, "r") : NULL;
    free(path);
    int n = 0;
    char **list = NULL;
    char *line = NULL;
    size_t cap = 0;
    if (f) {
        while (getline(&line, &cap, f) > 0) {
            char *t = str_trim_dup(line);
            if (!t || !*t || *t == '#') {
                free(t);
                continue;
            }
            char **nl = realloc(list, (n + 1) * sizeof *nl);
            if (!nl) {
                free(t);
                break;
            }
            list = nl;
            list[n++] = t;
        }
        free(line);
        fclose(f);
    }
    if (n == 0) {
        list = malloc(COUNT(defs) * sizeof *list);
        if (list) {
            for (int i = 0; i < COUNT(defs); i++)
                list[i] = strdup(defs[i]);
            n = COUNT(defs);
        }
    }
    *out = list;
    return n;
}
static char *str_trim_dup(const char *s)
{
    while (*s == ' ' || *s == '\t')
        s++;
    size_t n = strlen(s);
    while (n && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' ' ||
                 s[n - 1] == '\t'))
        n--;
    char *o = malloc(n + 1);
    if (o) {
        memcpy(o, s, n);
        o[n] = '\0';
    }
    return o;
}

static void write_gif_sources(char **list, int n)
{
    char *path = gif_sources_path();
    if (!path)
        return;
    size_t len = strlen(path) + 8;
    char *tmp = malloc(len);
    if (!tmp) {
        free(path);
        return;
    }
    snprintf(tmp, len, "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    if (f) {
        for (int i = 0; i < n; i++)
            fprintf(f, "%s\n", list[i]);
        if (fclose(f) == 0)
            rename(tmp, path);
        else
            unlink(tmp);
    }
    free(tmp);
    free(path);
}

static void free_gif_sources(char **list, int n)
{
    for (int i = 0; i < n; i++)
        free(list[i]);
    free(list);
}

static void save_gif_source(const char *tpl)
{
    char **src = NULL;
    int n = load_gif_sources(&src);
    char **nl = realloc(src, (size_t)(n + 1) * sizeof *nl);
    if (nl) {
        src = nl;
        src[n++] = strdup(tpl);
        write_gif_sources(src, n);
    }
    free_gif_sources(src, n);
}

static char *percent_encode(const char *s)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t n = strlen(s);
    char *o = malloc(n * 3 + 1);
    if (!o)
        return NULL;
    size_t j = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' ||
            c == '~') {
            o[j++] = (char)c;
        } else {
            o[j++] = '%';
            o[j++] = hex[c >> 4];
            o[j++] = hex[c & 15];
        }
    }
    o[j] = '\0';
    return o;
}

extern char **environ;

static void gif_start_source(void)
{
    char **src = NULL;
    int n = load_gif_sources(&src);
    if (app.gif_source >= n) {
        for (int i = 0; i < n; i++)
            free(src[i]);
        free(src);
        Rlabel_set_text(app.gif_status, "No GIF source answered");
        return;
    }
    const char *tpl = src[app.gif_source];
    char *enc = percent_encode(app.gif_query);
    char *url = NULL;
    if (enc) {
        size_t need = strlen(tpl) + strlen(enc) + 1;
        url = malloc(need);
        if (url) {
            const char *p = strstr(tpl, "%s");
            if (p)
                snprintf(url, need, "%.*s%s%s", (int)(p - tpl), tpl, enc, p + 2);
            else
                snprintf(url, need, "%s%s", tpl, enc);
        }
        free(enc);
    }
    for (int i = 0; i < n; i++)
        free(src[i]);
    free(src);
    if (!url)
        return;

    snprintf(app.gif_file, sizeof app.gif_file, "/tmp/clip-gif-%d.json",
             (int)getpid());
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 1, app.gif_file,
                                    O_WRONLY | O_CREAT | O_TRUNC, 0644);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    char *argv[] = {"curl", "-sSL", "--max-time", "10", "-A",
                    "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 "
                    "(KHTML, like Gecko) Chrome/126 Safari/537.36",
                    url, NULL};
    pid_t pid = 0;
    int rc = posix_spawnp(&pid, "curl", &fa, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    free(url);
    if (rc != 0) {
        app.gif_source++;
        gif_start_source();
        return;
    }
    app.gif_pid = pid;
    Rlabel_set_text(app.gif_status, "Searching...");
}

static int extract_gif_urls(const char *json, char ***out)
{
    char *s = strdup(json);
    if (!s)
        return 0;
    for (char *p = s; (p = strstr(p, "\\/"));)
        memmove(p, p + 1, strlen(p));
    int n = 0;
    char **list = NULL;
    char *p = s;
    while ((p = strstr(p, "http"))) {
        char *e = p;
        while (*e && *e != '"' && *e != '\\' && *e != ' ' && *e != '\n' &&
               *e != '\r' && *e != '}')
            e++;
        char save = *e;
        *e = '\0';
        if (e - p > 8 && e - p < 1024 && strcasestr(p, ".gif")) {
            int dup = 0;
            for (int i = 0; i < n; i++)
                if (!strcmp(list[i], p))
                    dup = 1;
            if (!dup) {
                char **nl = realloc(list, (n + 1) * sizeof *nl);
                if (!nl)
                    break;
                list = nl;
                list[n++] = strdup(p);
            }
        }
        *e = save;
        p = e;
    }
    free(s);
    *out = list;
    return n;
}

static void rebuild_gif_grid(void);

/* The child reads the file itself: no blocking write in the UI thread and
 * no SIGPIPE when a clipboard holder exits early. */
static void spawn_holder_file(const char *mime, const char *path,
                              int unlink_after)
{
    RNativeWindow native;
    memset(&native, 0, sizeof native);
    int on_wayland = Rwindow_get_native_handle(app.window, &native) &&
                     native.system == R_WINDOW_SYSTEM_WAYLAND;
    pid_t p = fork();
    if (p == 0) {
        int fd = open(path, O_RDONLY);
        if (fd < 0)
            _exit(127);
        dup2(fd, 0);
        close(fd);
        if (unlink_after)
            unlink(path); /* the descriptor stays valid for the child */
        if (on_wayland) {
            const char *t =
                !strcmp(mime, "text/plain") ? "text/plain;charset=utf-8" : mime;
            execlp("wl-copy", "wl-copy", "--type", t, (char *)NULL);
        } else {
            const char *t = !strcmp(mime, "text/plain") ? "UTF8_STRING" : mime;
            execlp("xclip", "xclip", "-selection", "clipboard", "-t", t, "-i",
                   (char *)NULL);
        }
        _exit(127);
    }
}

static char g_copy_path[256];

static void copy_gif_done(void)
{
    int st = 0;
    waitpid(app.copy_pid, &st, 0);
    app.copy_pid = -1;
    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
        unlink(g_copy_path);
        Rlabel_set_text(app.gif_status, "Download failed");
        return;
    }
    spawn_holder_file("image/gif", g_copy_path, 1);
    maybe_auto_paste();
    Rquit(0);
}

/* Download off the UI thread: a blocking curl in the click handler froze
 * the whole window; writing a multi-MB GIF into a pipe could raise SIGPIPE. */
static void copy_gif(const char *url)
{
    if (app.copy_pid > 0)
        return;
    snprintf(g_copy_path, sizeof g_copy_path, "/tmp/clip-gif-%d-copy.gif",
             (int)getpid());
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    char *argv[] = {"curl", "-sSL", "--max-time", "15", "-o", g_copy_path,
                    (char *)url, NULL};
    pid_t pid = 0;
    int rc = posix_spawnp(&pid, "curl", &fa, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    if (rc != 0) {
        Rlabel_set_text(app.gif_status, "curl is not installed");
        return;
    }
    app.copy_pid = pid;
    Rlabel_set_text(app.gif_status, "Copying GIF...");
}

static void on_fav_clicked(Rid button, void *ud)
{
    (void)button;
    int idx = (int)(intptr_t)ud - 1;
    if (idx < 0 || idx >= g_nfavs)
        return;
    if (g_favs[idx].kind == 0) {
        spawn_holder("text/plain", g_favs[idx].payload,
                     strlen(g_favs[idx].payload));
        maybe_auto_paste();
        Rquit(0);
    } else {
        copy_gif(g_favs[idx].payload);
    }
}

static int on_fav_event(Rid w, const REvent *ev, void *ud)
{
    (void)w;
    int idx = (int)(intptr_t)ud - 1;
    if (idx < 0 || idx >= g_nfavs)
        return 0;
    int pt = press_track(2, idx, ev);
    if (pt == 2) {
        fav_toggle(g_favs[idx].kind, g_favs[idx].payload);
        rebuild_rows();
        return 1;
    }
    if (pt == 1 && g_favs[idx].kind == 1) {
        copy_gif(g_favs[idx].payload);
        return 1;
    }
    return 0;
}

static int on_gif_event(Rid w, const REvent *ev, void *ud)
{
    (void)w;
    int idx = (int)(intptr_t)ud - 1;
    if (idx < 0 || idx >= app.ngifs)
        return 0;
    int pt = press_track(1, idx, ev);
    if (pt == 2) {
        fav_toggle(1, app.gifs[idx].url);
        rebuild_gif_grid();
        return 1;
    }
    if (pt == 1) {
        copy_gif(app.gifs[idx].url);
        return 1;
    }
    return 0;
}

static void rebuild_gif_grid(void)
{
    Rwidget_clear_children(app.gif_grid);
    for (int i = 0; i < app.ngifs; i++) {
        Rid card = border(app.gif_grid, 10, 4);
        Rborder_set_background(card, 1, 1, 1, 0.05f);
        if (fav_find(1, app.gifs[i].url) >= 0)
            Rborder_set_background(card, 0.95f, 0.45f, 0.6f, 0.28f);
        Rwidget_set_event_callback(card, on_gif_event,
                                   (void *)(intptr_t)(i + 1));
        Rid img = Rwidget_add_child(card, Rwidget_create(R_WIDGET_IMAGE));
        if (app.gifs[i].tex == R_INVALID_ID)
            app.gifs[i].tex = Rtexture_create_from_url_async(app.gifs[i].url);
        Rimage_set_texture(img, app.gifs[i].tex);
        Rimage_set_stretch(img, R_STRETCH_COVER);
        Rimage_set_corner_radius(img, 7);
        Rwidget_set_size(img, 148, 104);
    }
    char st[64];
    snprintf(st, sizeof st, "%d GIFs  ·  click to copy", app.ngifs);
    Rlabel_set_text(app.gif_status, st);
}

static void gif_fetch_done(void)
{
    size_t len = 0;
    char *json = read_file(app.gif_file, 8 * 1024 * 1024, &len);
    unlink(app.gif_file);
    char **urls = NULL;
    int n = json ? extract_gif_urls(json, &urls) : 0;
    if (getenv("CLIP_DEBUG"))
        fprintf(stderr, "gif: %d urls from source %d%s%s\n", n, app.gif_source,
                n ? " first: " : "", n ? urls[0] : "");
    free(json);
    if (n == 0) {
        app.gif_source++;
        gif_start_source();
        return;
    }
    for (int i = 0; i < app.ngifs; i++) {
        defer_tex_destroy(app.gifs[i].tex);
        free(app.gifs[i].url);
    }
    free(app.gifs);
    app.ngifs = n > 12 ? 12 : n;
    app.gifs = calloc(app.ngifs, sizeof *app.gifs);
    if (app.gifs) {
        for (int i = 0; i < app.ngifs; i++)
            app.gifs[i].tex = R_INVALID_ID;
        for (int i = 0; i < app.ngifs; i++)
            app.gifs[i].url = urls[i];
        for (int i = app.ngifs; i < n; i++)
            free(urls[i]);
    }
    free(urls);
    rebuild_gif_grid();
}

static void on_frame(double dt, void *ud)
{
    (void)dt;
    (void)ud;
    if (app.status_until > 0.0 && Rget_time() >= app.status_until) {
        app.status_until = 0.0;
        if (app.status_label)
            Rlabel_set_text(app.status_label, "");
    }
    if (drain_thumb_results() && (app.tab == TAB_CLIP || app.tab == TAB_FAV))
        rebuild_rows();
    if (app.copy_pid > 0) {
        int st;
        if (waitpid(app.copy_pid, &st, WNOHANG) == app.copy_pid)
            copy_gif_done();
    }
    if (app.gif_pid > 0) {
        int st;
        if (waitpid(app.gif_pid, &st, WNOHANG) == app.gif_pid) {
            app.gif_pid = -1;
            gif_fetch_done();
        }
    }
}

static void gif_search(const char *q)
{
    if (!q || !*q)
        return;
    if (app.gif_pid > 0) {
        kill(app.gif_pid, SIGTERM);
        waitpid(app.gif_pid, NULL, 0);
        app.gif_pid = -1;
        if (app.gif_file[0])
            unlink(app.gif_file);
    }
    snprintf(app.gif_query, sizeof app.gif_query, "%s", q);
    app.gif_source = 0;
    gif_start_source();
}

static void on_gif_committed(Rid input, const char *text, void *user_data)
{
    (void)input;
    (void)user_data;
    gif_search(text);
}

static void on_gif_search_clicked(Rid b, void *ud)
{
    (void)b;
    (void)ud;
    gif_search(Rtext_input_get_text(app.gif_search));
}

static void on_src_move(Rid b, void *ud)
{
    (void)b;
    intptr_t code = (intptr_t)ud;
    int idx = (int)(code & 0xffff) - 1;
    int delta = (code & 0x10000) ? 1 : -1;
    char **src = NULL;
    int n = load_gif_sources(&src);
    int dst = idx + delta;
    if (idx >= 0 && idx < n && dst >= 0 && dst < n) {
        char *tmp = src[idx];
        src[idx] = src[dst];
        src[dst] = tmp;
        write_gif_sources(src, n);
    }
    free_gif_sources(src, n);
    if (app.gif_panel_shown)
        rebuild_sources_panel();
    if (app.tab == TAB_SETTINGS)
        rebuild_settings();
}

static void on_src_del(Rid b, void *ud)
{
    (void)b;
    int idx = (int)(intptr_t)ud - 1;
    char **src = NULL;
    int n = load_gif_sources(&src);
    if (idx >= 0 && idx < n && n > 1) {
        free(src[idx]);
        memmove(&src[idx], &src[idx + 1], (size_t)(n - idx - 1) * sizeof *src);
        n--;
        write_gif_sources(src, n);
    }
    free_gif_sources(src, n);
    if (app.gif_panel_shown)
        rebuild_sources_panel();
    if (app.tab == TAB_SETTINGS)
        rebuild_settings();
}

static void rebuild_sources_panel(void)
{
    Rwidget_clear_children(app.gif_sources_box);
    char **src = NULL;
    int n = load_gif_sources(&src);
    for (int i = 0; i < n; i++) {
        Rid srow = hbox(app.gif_sources_box, 6, 0);
        char buf[320];
        snprintf(buf, sizeof buf, "%d. %s", i + 1, src[i]);
        Rid l = label(srow, buf, 10, 0.7f);
        Rslot_set_fill(l, 1);
        if (i > 0) {
            Rid up = Rwidget_add_child(srow, Rbutton_create("↑"));
            Rbutton_set_style(up, R_BUTTON_FLAT);
            Rbutton_set_clicked_callback(up, on_src_move,
                                         (void *)(intptr_t)(i + 1));
        }
        if (i + 1 < n) {
            Rid dn = Rwidget_add_child(srow, Rbutton_create("↓"));
            Rbutton_set_style(dn, R_BUTTON_FLAT);
            Rbutton_set_clicked_callback(dn, on_src_move,
                                         (void *)(intptr_t)(0x10000 | (i + 1)));
        }
        if (n > 1) {
            Rid rm = Rwidget_add_child(srow, Rbutton_create("×"));
            Rbutton_set_style(rm, R_BUTTON_FLAT);
            Rbutton_set_clicked_callback(rm, on_src_del,
                                         (void *)(intptr_t)(i + 1));
        }
    }
    free_gif_sources(src, n);
    Rid row = hbox(app.gif_sources_box, 6, 0);
    app.gif_source_input =
        Rwidget_add_child(row, Rwidget_create(R_WIDGET_TEXT_INPUT));
    Rtext_input_set_placeholder(app.gif_source_input,
                                "https://site/search?q=%s");
    Rslot_set_fill(app.gif_source_input, 1);
    Rid add = Rwidget_add_child(row, Rbutton_create("Add"));
    Rbutton_set_clicked_callback(add, on_add_source, NULL);
}

static void on_add_source(Rid b, void *ud)
{
    (void)b;
    (void)ud;
    const char *t = Rtext_input_get_text(app.gif_source_input);
    if (t && *t) {
        save_gif_source(t);
        Rtext_input_set_text(app.gif_source_input, "");
        rebuild_sources_panel();
    }
}

static void on_set_ui_scale(Rid b, void *ud)
{
    (void)b;
    int mode = (int)(intptr_t)ud;
    if (mode == 0)
        apply_zoom(1.0f);
    else
        apply_zoom(cfg.ui_scale + (mode > 0 ? 0.1f : -0.1f));
}

static void on_set_font_scale(Rid b, void *ud)
{
    (void)b;
    int mode = (int)(intptr_t)ud;
    if (mode == 0)
        cfg.font_scale = 1.0f;
    else
        cfg.font_scale = clampf(cfg.font_scale + (mode > 0 ? 0.1f : -0.1f),
                                SCALE_MIN, SCALE_MAX);
    Raccessibility_set_text_scale(cfg.font_scale);
    save_config();
    char msg[64];
    snprintf(msg, sizeof msg, "Font scale: %.0f%%", cfg.font_scale * 100.0f);
    show_status(msg, 1.8);
    rebuild_settings();
}

static void on_set_max_rows(Rid b, void *ud)
{
    (void)b;
    int delta = (int)(intptr_t)ud;
    cfg.max_rows = clampi(cfg.max_rows + delta, 10, 500);
    save_config();
    rebuild_settings();
}

static void on_set_theme(Rid b, void *ud)
{
    (void)b;
    const char *name = ud;
    snprintf(cfg.theme, sizeof cfg.theme, "%s", name);
    Rtheme_apply(resolve_theme(cfg.theme));
    Raccessibility_set_text_scale(cfg.font_scale);
    save_config();
    rebuild_settings();
}

static void on_set_auto_paste(Rid cb, int checked, void *ud)
{
    (void)cb;
    (void)ud;
    cfg.auto_paste = checked ? 1 : 0;
    save_config();
    show_status(cfg.auto_paste ? "Auto-paste enabled" : "Auto-paste disabled",
                1.8);
}

static void on_set_capture_primary(Rid cb, int checked, void *ud)
{
    (void)cb;
    (void)ud;
    cfg.capture_primary = checked ? 1 : 0;
    save_config();
    show_status(cfg.capture_primary ? "PRIMARY capture enabled"
                                    : "PRIMARY capture disabled",
                1.8);
}

static void on_set_auto_start_daemon(Rid cb, int checked, void *ud)
{
    (void)cb;
    (void)ud;
    cfg.auto_start_daemon = checked ? 1 : 0;
    save_config();
    show_status(cfg.auto_start_daemon ? "Daemon auto-start enabled"
                                       : "Daemon auto-start disabled",
                1.8);
}

static void on_set_ttl_unpinned(Rid b, void *ud)
{
    (void)b;
    cfg.auto_clear_unpinned_hours = (int)(intptr_t)ud;
    save_config();
    rebuild_settings();
}

static void on_set_ttl_pinned(Rid b, void *ud)
{
    (void)b;
    cfg.auto_clear_pinned_hours = (int)(intptr_t)ud;
    save_config();
    rebuild_settings();
}

static void on_settings_add_source(Rid b, void *ud)
{
    (void)b;
    (void)ud;
    const char *t = Rtext_input_get_text(app.settings_src_input);
    if (t && *t) {
        save_gif_source(t);
        rebuild_settings();
    }
}

static Rid settings_card(Rid parent, const char *title)
{
    Rid card = border(parent, 12, 12);
    Rborder_set_background(card, 1.0f, 1.0f, 1.0f, 0.04f);
    Rborder_set_outline(card, 1.0f, 1.0f, 1.0f, 1.0f, 0.06f);
    Rid col = vbox(card, 8, 0);
    label(col, title, 12, 0.7f);
    return col;
}

static void add_ttl_btn(Rid row, const char *text, int hours, int cur,
                        RButtonClickedCallback cb)
{
    Rid b = Rwidget_add_child(row, Rbutton_create(text));
    Rbutton_set_style(b, hours == cur ? R_BUTTON_PRIMARY : R_BUTTON_FLAT);
    Rbutton_set_clicked_callback(b, cb, (void *)(intptr_t)hours);
}

static void rebuild_settings(void)
{
    Rwidget_clear_children(app.settings_box);

    /* Appearance */
    Rid ap = settings_card(app.settings_box, "Appearance");
    char buf[64];

    Rid urow = hbox(ap, 8, 0);
    Rid ul = label(urow, "UI scale (Ctrl+± / Ctrl+0)", 12, 0.85f);
    Rslot_set_fill(ul, 1);
    snprintf(buf, sizeof buf, "%.0f%%", cfg.ui_scale * 100.0f);
    Rid um = Rwidget_add_child(urow, Rbutton_create("−"));
    Rbutton_set_style(um, R_BUTTON_FLAT);
    Rbutton_set_clicked_callback(um, on_set_ui_scale, (void *)(intptr_t)-1);
    label(urow, buf, 12, 0.9f);
    Rid up = Rwidget_add_child(urow, Rbutton_create("+"));
    Rbutton_set_style(up, R_BUTTON_FLAT);
    Rbutton_set_clicked_callback(up, on_set_ui_scale, (void *)(intptr_t)1);
    Rid ur = Rwidget_add_child(urow, Rbutton_create("Reset"));
    Rbutton_set_style(ur, R_BUTTON_FLAT);
    Rbutton_set_clicked_callback(ur, on_set_ui_scale, (void *)(intptr_t)0);

    Rid frow = hbox(ap, 8, 0);
    Rid fl = label(frow, "Font scale", 12, 0.85f);
    Rslot_set_fill(fl, 1);
    snprintf(buf, sizeof buf, "%.0f%%", cfg.font_scale * 100.0f);
    Rid fm = Rwidget_add_child(frow, Rbutton_create("−"));
    Rbutton_set_style(fm, R_BUTTON_FLAT);
    Rbutton_set_clicked_callback(fm, on_set_font_scale, (void *)(intptr_t)-1);
    label(frow, buf, 12, 0.9f);
    Rid fp = Rwidget_add_child(frow, Rbutton_create("+"));
    Rbutton_set_style(fp, R_BUTTON_FLAT);
    Rbutton_set_clicked_callback(fp, on_set_font_scale, (void *)(intptr_t)1);
    Rid fr = Rwidget_add_child(frow, Rbutton_create("Reset"));
    Rbutton_set_style(fr, R_BUTTON_FLAT);
    Rbutton_set_clicked_callback(fr, on_set_font_scale, (void *)(intptr_t)0);

    Rid trow = Rwidget_add_child(ap, Rwidget_create(R_WIDGET_WRAP_BOX));
    Rpanel_set_spacing(trow, 6);
    static const char *const themes[] = {
        "glass-dark", "glass-light", "dark",
        "light",      "high-contrast-dark", "high-contrast-light"};
    for (int i = 0; i < COUNT(themes); i++) {
        Rid tb = Rwidget_add_child(trow, Rbutton_create(themes[i]));
        Rbutton_set_style(tb, !strcmp(cfg.theme, themes[i]) ? R_BUTTON_PRIMARY
                                                            : R_BUTTON_FLAT);
        Rbutton_set_clicked_callback(tb, on_set_theme, (void *)themes[i]);
    }

    /* Behavior */
    Rid bh = settings_card(app.settings_box, "Behavior");
    Rid mrow = hbox(bh, 8, 0);
    Rid ml = label(mrow, "Max visible rows", 12, 0.85f);
    Rslot_set_fill(ml, 1);
    snprintf(buf, sizeof buf, "%d", cfg.max_rows);
    Rid mm = Rwidget_add_child(mrow, Rbutton_create("−"));
    Rbutton_set_style(mm, R_BUTTON_FLAT);
    Rbutton_set_clicked_callback(mm, on_set_max_rows, (void *)(intptr_t)-10);
    label(mrow, buf, 12, 0.9f);
    Rid mp = Rwidget_add_child(mrow, Rbutton_create("+"));
    Rbutton_set_style(mp, R_BUTTON_FLAT);
    Rbutton_set_clicked_callback(mp, on_set_max_rows, (void *)(intptr_t)10);

    Rid apcb = Rwidget_add_child(
        bh, Rcheckbox_create("Auto-paste after copy (wtype / xdotool)"));
    Rcheckbox_set_checked(apcb, cfg.auto_paste);
    Rcheckbox_set_changed_callback(apcb, on_set_auto_paste, NULL);

    Rid prcb = Rwidget_add_child(
        bh, Rcheckbox_create("Capture PRIMARY selection (middle-click, clipboard-no-bs-daemon)"));
    Rcheckbox_set_checked(prcb, cfg.capture_primary);
    Rcheckbox_set_changed_callback(prcb, on_set_capture_primary, NULL);

    Rid ascb = Rwidget_add_child(
        bh, Rcheckbox_create("Start daemon automatically if not running"));
    Rcheckbox_set_checked(ascb, cfg.auto_start_daemon);
    Rcheckbox_set_changed_callback(ascb, on_set_auto_start_daemon, NULL);

    /* Auto-clear TTL */
    Rid ttl = settings_card(app.settings_box, "Auto-clear (TTL, handled by clipboard-no-bs-daemon)");
    Rid tu = hbox(ttl, 6, 0);
    Rid tul = label(tu, "Unpinned", 12, 0.85f);
    Rslot_set_fill(tul, 1);
    add_ttl_btn(tu, "Off", 0, cfg.auto_clear_unpinned_hours,
                on_set_ttl_unpinned);
    add_ttl_btn(tu, "24h", 24, cfg.auto_clear_unpinned_hours,
                on_set_ttl_unpinned);
    add_ttl_btn(tu, "7d", 168, cfg.auto_clear_unpinned_hours,
                on_set_ttl_unpinned);
    add_ttl_btn(tu, "30d", 720, cfg.auto_clear_unpinned_hours,
                on_set_ttl_unpinned);

    Rid tp = hbox(ttl, 6, 0);
    Rid tpl = label(tp, "Pinned", 12, 0.85f);
    Rslot_set_fill(tpl, 1);
    add_ttl_btn(tp, "Off", 0, cfg.auto_clear_pinned_hours, on_set_ttl_pinned);
    add_ttl_btn(tp, "7d", 168, cfg.auto_clear_pinned_hours, on_set_ttl_pinned);
    add_ttl_btn(tp, "30d", 720, cfg.auto_clear_pinned_hours,
                on_set_ttl_pinned);
    add_ttl_btn(tp, "90d", 2160, cfg.auto_clear_pinned_hours,
                on_set_ttl_pinned);

    /* GIF sources */
    Rid gs = settings_card(app.settings_box, "GIF Sources");
    char **src = NULL;
    int n = load_gif_sources(&src);
    for (int i = 0; i < n; i++) {
        Rid srow = hbox(gs, 6, 0);
        char sbuf[320];
        snprintf(sbuf, sizeof sbuf, "%d. %s", i + 1, src[i]);
        Rid sl = label(srow, sbuf, 11, 0.78f);
        Rslot_set_fill(sl, 1);
        if (i > 0) {
            Rid upb = Rwidget_add_child(srow, Rbutton_create("↑"));
            Rbutton_set_style(upb, R_BUTTON_FLAT);
            Rbutton_set_clicked_callback(upb, on_src_move,
                                         (void *)(intptr_t)(i + 1));
        }
        if (i + 1 < n) {
            Rid dnb = Rwidget_add_child(srow, Rbutton_create("↓"));
            Rbutton_set_style(dnb, R_BUTTON_FLAT);
            Rbutton_set_clicked_callback(dnb, on_src_move,
                                         (void *)(intptr_t)(0x10000 | (i + 1)));
        }
        if (n > 1) {
            Rid rm = Rwidget_add_child(srow, Rbutton_create("×"));
            Rbutton_set_style(rm, R_BUTTON_FLAT);
            Rbutton_set_clicked_callback(rm, on_src_del,
                                         (void *)(intptr_t)(i + 1));
        }
    }
    free_gif_sources(src, n);
    Rid addrow = hbox(gs, 6, 0);
    app.settings_src_input =
        Rwidget_add_child(addrow, Rwidget_create(R_WIDGET_TEXT_INPUT));
    Rtext_input_set_placeholder(app.settings_src_input,
                                "https://site/search?q=%s");
    Rslot_set_fill(app.settings_src_input, 1);
    Rid addb = Rwidget_add_child(addrow, Rbutton_create("Add"));
    Rbutton_set_clicked_callback(addb, on_settings_add_source, NULL);

    char *cp = config_path();
    if (cp) {
        char hint[320];
        snprintf(hint, sizeof hint, "Saved to %s  (scale limits: %.1f .. %.1f)",
                 cp, SCALE_MIN, SCALE_MAX);
        label(app.settings_box, hint, 10, 0.45f);
        free(cp);
    }
}

static void on_gif_menu(Rid b, void *ud)
{
    (void)b;
    (void)ud;
    app.gif_panel_shown = !app.gif_panel_shown;
    rebuild_sources_panel();
    Rwidget_set_visibility(app.gif_panel,
                           app.gif_panel_shown ? R_VISIBLE : R_COLLAPSED);
}

static void set_tab(Tab t)
{
    if (clear_armed) {
        clear_armed = 0;
        Rbutton_set_text(app.clear_btn, "Clear all");
    }
    app.tab = t;
    for (int i = 0; i < TAB_COUNT; i++) {
        if (i == (int)t)
            Rborder_set_background(app.tab_btn[i], 0.55f, 0.60f, 0.80f, 0.30f);
        else
            Rborder_set_background(app.tab_btn[i], 0, 0, 0, 0);
    }
    int list = (t == TAB_CLIP || t == TAB_FAV);
    int chips = (t == TAB_EMOJI || t == TAB_KAOMOJI || t == TAB_SYMBOLS);
    Rwidget_set_visibility(app.search_row, list ? R_VISIBLE : R_COLLAPSED);
    Rwidget_set_visibility(app.clip_scroll, list ? R_VISIBLE : R_COLLAPSED);
    Rwidget_set_visibility(app.chip_view, chips ? R_VISIBLE : R_COLLAPSED);
    Rwidget_set_visibility(app.gif_view, t == TAB_GIF ? R_VISIBLE : R_COLLAPSED);
    Rwidget_set_visibility(app.settings_view,
                           t == TAB_SETTINGS ? R_VISIBLE : R_COLLAPSED);
    Rwidget_set_visibility(app.clear_btn, t == TAB_CLIP ? R_VISIBLE : R_COLLAPSED);
    if (chips)
        rebuild_chips();
    if (t == TAB_SETTINGS)
        rebuild_settings();
    filter();
    if (list)
        rebuild_rows();
    update_header();
}

static int on_tab_event(Rid w, const REvent *ev, void *ud)
{
    (void)w;
    if (ev->type != R_EVENT_MOUSE_DOWN || ev->button != R_MOUSE_LEFT)
        return 0;
    set_tab((Tab)((intptr_t)ud - 1));
    return 1;
}

static Rid tab_button(Rid parent, const char *icon, const char *text, Tab t)
{
    Rid b = border(parent, 9, 6);
    Rid row = hbox(b, 6, 0);
    if (icon) {
        Rid im = Rwidget_add_child(row, Rwidget_create(R_WIDGET_IMAGE));
        Rimage_set_texture(im, Ricon_get(icon));
        Rimage_set_tint_text(im, 1);
        Rwidget_set_size(im, 16, 16);
        Rslot_set_valign(im, R_VALIGN_CENTER);
    }
    if (text) {
        Rid l = Rwidget_add_child(row, Rlabel_create(text));
        Rlabel_set_text_size(l, 13);
        Rslot_set_valign(l, R_VALIGN_CENTER);
    }
    Rwidget_set_event_callback(b, on_tab_event, (void *)(intptr_t)(t + 1));
    app.tab_btn[t] = b;
    return b;
}

/* ---------------------------------------------------------------- window */

static void build_ui(void)
{
    app.window = Rwindow_create("Clipboard", cfg.window_width,
                                cfg.window_height,
                                R_WINDOW_BORDERLESS | R_WINDOW_NO_RESIZE);
    Rwindow_center(app.window);

    Rid root = Rwidget_create(R_WIDGET_VBOX);
    Rpanel_set_spacing(root, 12);
    Rslot_set_padding(root, 16, 16, 16, 16);
    Rwindow_set_content(app.window, root);
    Rwidget_set_transition(root, R_TRANSITION_FADE, 0);

    Rid tabs = hbox(root, 6, 0);
    Rslot_set_halign(tabs, R_HALIGN_CENTER);
    tab_button(tabs, "paste", NULL, TAB_CLIP);
    tab_button(tabs, "heart", NULL, TAB_FAV);
    tab_button(tabs, NULL, "☺", TAB_EMOJI);
    tab_button(tabs, NULL, "GIF", TAB_GIF);
    tab_button(tabs, NULL, ";-)", TAB_KAOMOJI);
    tab_button(tabs, NULL, "Ω", TAB_SYMBOLS);
    tab_button(tabs, "settings", NULL, TAB_SETTINGS);

    app.search_row = hbox(root, 10, 0);
    Rid top = app.search_row;
    Rid find_icon = Rwidget_add_child(top, Rwidget_create(R_WIDGET_IMAGE));
    Rimage_set_texture(find_icon, Ricon_get("search"));
    Rimage_set_tint_text(find_icon, 1);
    Rwidget_set_size(find_icon, 18, 18);
    Rslot_set_valign(find_icon, R_VALIGN_CENTER);

    app.search = Rwidget_add_child(top, Rwidget_create(R_WIDGET_TEXT_INPUT));
    Rtext_input_set_placeholder(app.search, "Search the clipboard...");
    Rslot_set_fill(app.search, 1);
    Rtext_input_set_changed_callback(app.search, on_search_changed, &app);
    Rtext_input_set_committed_callback(app.search, on_commit, &app);

    Rid pill = border(top, 100, 0);
    Rborder_set_padding(pill, 12, 6, 13, 6);
    Rborder_set_background(pill, 1, 1, 1, 0.06f);
    Rslot_set_valign(pill, R_VALIGN_CENTER);
    Rid ph = hbox(pill, 7, 0);
    Rslot_set_valign(ph, R_VALIGN_CENTER);
    Rslot_set_halign(ph, R_HALIGN_CENTER);
    Rid pill_icon = Rwidget_add_child(ph, Rwidget_create(R_WIDGET_IMAGE));
    Rimage_set_texture(pill_icon, Ricon_get("paste"));
    Rimage_set_tint_text(pill_icon, 1);
    Rwidget_set_size(pill_icon, 14, 14);
    Rslot_set_valign(pill_icon, R_VALIGN_CENTER);
    label(ph, "Clipboard", 12, 0.85f);

    Rid head = hbox(root, 8, 0);
    app.header = label(head, "", 12, 0.6f);
    Rslot_set_fill(app.header, 1);
    Rslot_set_halign(app.header, R_HALIGN_LEFT);
    app.clear_btn = Rwidget_add_child(head, Rbutton_create("Clear all"));
    Rbutton_set_style(app.clear_btn, R_BUTTON_FLAT);
    Rbutton_set_clicked_callback(app.clear_btn, on_clear_clicked, NULL);
    Rslot_set_valign(app.clear_btn, R_VALIGN_CENTER);

    app.clip_scroll = Rwidget_add_child(root, Rwidget_create(R_WIDGET_SCROLL_BOX));
    Rslot_set_fill(app.clip_scroll, 1);
    app.scroll = app.clip_scroll;
    app.listbox = Rwidget_add_child(app.scroll, Rwidget_create(R_WIDGET_VBOX));
    Rpanel_set_spacing(app.listbox, 8);

    app.chip_view = vbox(root, 8, 1);
    app.chip_pager = hbox(app.chip_view, 8, 0);
    Rid prev = Rwidget_add_child(app.chip_pager, Rbutton_create("<"));
    Rbutton_set_style(prev, R_BUTTON_FLAT);
    Rbutton_set_clicked_callback(prev, on_chip_page, (void *)(intptr_t)-1);
    app.chip_page_label = label(app.chip_pager, "", 11, 0.6f);
    Rslot_set_fill(app.chip_page_label, 1);
    Rslot_set_halign(app.chip_page_label, R_HALIGN_CENTER);
    Rid next = Rwidget_add_child(app.chip_pager, Rbutton_create(">"));
    Rbutton_set_style(next, R_BUTTON_FLAT);
    Rbutton_set_clicked_callback(next, on_chip_page, (void *)(intptr_t)1);
    app.chip_scroll = Rwidget_add_child(app.chip_view, Rwidget_create(R_WIDGET_SCROLL_BOX));
    Rslot_set_fill(app.chip_scroll, 1);
    app.chip_box = Rwidget_add_child(app.chip_scroll, Rwidget_create(R_WIDGET_WRAP_BOX));
    Rpanel_set_spacing(app.chip_box, 8);
    Rslot_set_padding(app.chip_box, 4, 8, 4, 4);

    app.gif_view = vbox(root, 8, 1);
    Rid gh = hbox(app.gif_view, 8, 0);
    app.gif_search = Rwidget_add_child(gh, Rwidget_create(R_WIDGET_TEXT_INPUT));
    Rtext_input_set_placeholder(app.gif_search, "Search GIFs...");
    Rslot_set_fill(app.gif_search, 1);
    Rtext_input_set_committed_callback(app.gif_search, on_gif_committed, NULL);
    Rid sb = Rwidget_add_child(gh, Rbutton_create("Search"));
    Rbutton_set_clicked_callback(sb, on_gif_search_clicked, NULL);
    Rid mb = Rwidget_add_child(gh, Rbutton_create("..."));
    Rbutton_set_style(mb, R_BUTTON_FLAT);
    Rbutton_set_clicked_callback(mb, on_gif_menu, NULL);

    app.gif_panel = border(app.gif_view, 12, 8);
    Rborder_set_background(app.gif_panel, 1, 1, 1, 0.05f);
    Rwidget_set_visibility(app.gif_panel, R_COLLAPSED);
    app.gif_sources_box = vbox(app.gif_panel, 6, 0);

    app.gif_status = label(app.gif_view, "Type a search and press Enter", 11, 0.55f);

    Rid gscroll = Rwidget_add_child(app.gif_view, Rwidget_create(R_WIDGET_SCROLL_BOX));
    Rslot_set_fill(gscroll, 1);
    app.gif_grid = Rwidget_add_child(gscroll, Rwidget_create(R_WIDGET_WRAP_BOX));
    Rpanel_set_spacing(app.gif_grid, 10);

    app.settings_view =
        Rwidget_add_child(root, Rwidget_create(R_WIDGET_SCROLL_BOX));
    Rslot_set_fill(app.settings_view, 1);
    app.settings_box =
        Rwidget_add_child(app.settings_view, Rwidget_create(R_WIDGET_VBOX));
    Rpanel_set_spacing(app.settings_box, 10);
    Rslot_set_padding(app.settings_box, 2, 2, 6, 6);

    Rid foot = hbox(root, 12, 0);
    label(foot, "↑↓ move", 10, 0.45f);
    label(foot, "Enter copy", 10, 0.45f);
    label(foot, "Tab next match", 10, 0.45f);
    label(foot, "Shift+Enter keep", 10, 0.45f);
    label(foot, "Ctrl+Shift+C plain", 10, 0.45f);
    label(foot, "Ctrl+± zoom", 10, 0.45f);
    Rid esc_l = label(foot, "Esc quit", 10, 0.45f);
    Rslot_set_fill(esc_l, 1);
    app.status_label = label(foot, "", 10, 0.85f);
    Rslot_set_halign(app.status_label, R_HALIGN_RIGHT);

    Rwindow_register_shortcut(app.window, R_KEY_ESCAPE, 0, "app.quit");
    Rwindow_register_shortcut(app.window, R_KEY_DOWN, 0, "clip.down");
    Rwindow_register_shortcut(app.window, R_KEY_UP, 0, "clip.up");
    Rwindow_register_shortcut(app.window, R_KEY_P, R_MOD_CTRL, "clip.pin");
    Raction_bind("clip.down", on_action, &app);
    Raction_bind("clip.up", on_action, &app);
    Raction_bind("clip.pin", on_action, &app);
    Raction_bind("clip.copy", on_action, &app);

    Rwindow_set_tab_navigation(app.window, 0);
    Rwindow_set_event_hook(app.window, on_window_event, NULL);
    Rwidget_focus(app.search);
    set_tab(TAB_CLIP);
}

#define CLIPBOARD_NO_BS_VERSION "0.0.1"

static void picker_usage(const char *argv0)
{
    printf("clipboard-no-bs " CLIPBOARD_NO_BS_VERSION "\n");
    printf("Lightweight clipboard history picker (X11 + Wayland)\n\n");
    printf("Usage: %s [options]\n\n", argv0);
    printf("Options:\n");
    printf("  -h, --help        show this help and exit\n");
    printf("  -V, --version     show version and exit\n");
    printf("      --tab NAME    start on a tab: clip, fav, emoji, gif, kaomoji,\n");
    printf("                    symbols, settings\n");
    printf("      --no-start-daemon  do not auto-start the daemon if it is down\n\n");
    printf("Keys:\n");
    printf("  Up/Down           move selection      Enter        copy and quit\n");
    printf("  Shift+Enter       copy, stay open     Ctrl+Shift+C copy as plain text\n");
    printf("  Ctrl+P            pin/unpin          Esc          quit\n");
    printf("  Tab / Shift+Tab   next / previous match (wraps), Ctrl+G same\n");
    printf("  Ctrl+=/-/0        UI scale           double-click copy\n\n");
    printf("Environment:\n");
    printf("  CLIP_DIR          store directory (default ~/.local/share/clip)\n");
    printf("  CLIP_UI_TAB       initial tab (same values as --tab)\n");
    printf("  CLIP_UI_THEME     glass-dark, glass-light, dark, light,\n");
    printf("                    high-contrast-dark, high-contrast-light\n\n");
    printf("Config: ~/.config/clip/config.conf (created on first run)\n");
    printf("Daemon: clipboard-no-bs-daemon must be running for history\n\n");
    printf("https://github.com/vedantdubal-141/clipboard-no-bs\n");
}

static const char *tab_name_to_id(const char *tab)
{
    static const char *const names[] = {"clip",    "fav",     "emoji",
                                        "gif",     "kaomoji", "symbols",
                                        "settings"};
    for (int i = 0; i < TAB_COUNT; i++)
        if (!strcmp(tab, names[i]))
            return names[i];
    return NULL;
}

int main(int argc, char **argv)
{
    const char *cli_tab = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
            picker_usage(argv[0]);
            return 0;
        } else if (!strcmp(argv[i], "-v") || !strcmp(argv[i], "-V") ||
                   !strcmp(argv[i], "--version")) {
            printf("clipboard-no-bs %s\n", CLIPBOARD_NO_BS_VERSION);
            return 0;
        } else if (!strcmp(argv[i], "--no-start-daemon")) {
            g_no_start_daemon = 1;
        } else if (!strcmp(argv[i], "--tab") && i + 1 < argc) {
            cli_tab = argv[++i];
            if (!tab_name_to_id(cli_tab)) {
                fprintf(stderr, "clipboard-no-bs: unknown tab '%s' "
                                "(clip, fav, emoji, gif, kaomoji, symbols, settings)\n",
                        cli_tab);
                return 1;
            }
        } else {
            fprintf(stderr, "clipboard-no-bs: unknown option '%s' (try --help)\n",
                    argv[i]);
            return 1;
        }
    }
    signal(SIGPIPE, SIG_IGN);
    load_config();
    RInitDesc desc;
    memset(&desc, 0, sizeof desc);
    desc.backend = R_BACKEND_DEFAULT;
    desc.ui_scale = cfg.ui_scale;
    if (!Rinit_ex(&desc))
        return 1;
    const char *theme = getenv("CLIP_UI_THEME");
    Rtheme_apply(resolve_theme(theme && *theme ? theme : cfg.theme));
    Raccessibility_set_text_scale(cfg.font_scale);
    app.preview_tex = R_INVALID_ID;
    app.gif_pid = -1;
    app.copy_pid = -1;
    app.sel = 0;
    if (!load_entries()) {
        fprintf(stderr, "clipboard-no-bs: no clipboard store found\n");
        Rshutdown();
        return 1;
    }
    build_ui();
    const char *tab = cli_tab ? cli_tab : getenv("CLIP_UI_TAB");
    if (tab) {
        static const char *const names[] = {"clip",    "fav",     "emoji",
                                           "gif",     "kaomoji", "symbols",
                                           "settings"};
        for (int i = 0; i < TAB_COUNT; i++)
            if (!strcmp(tab, names[i]))
                set_tab((Tab)i);
    }
    const char *search = getenv("CLIP_UI_SEARCH");
    if (search && *search) {
        Rtext_input_set_text(app.search, search);
        app.sel = 0;
        filter();
        rebuild_rows();
        update_header();
    }
    const char *query = getenv("CLIP_UI_QUERY");
    if (query)
        gif_search(query);
    const char *copy = getenv("CLIP_UI_COPY_GIF");
    if (copy)
        copy_gif(copy);
    const char *sel = getenv("CLIP_UI_SEL");
    if (sel) {
        app.sel = atoi(sel);
        rebuild_rows();
    }
    const char *shot = getenv("CLIP_UI_SHOT");
    if (shot) {
        for (int i = 0; i < 12; i++) {
            drain_thumb_results();
            Rdraw_frame();
        }
        if (getenv("CLIP_UI_TREE"))
            fprintf(stderr, "%s\n", Rtest_dump_tree(app.window));
        Rtest_save_png(app.window, shot);
        Rquit(0);
    }
    Rset_frame_callback(on_frame, NULL);
    while (Rwait_frame(
        (app.gif_pid > 0 || app.copy_pid > 0 || g_thumb_inflight > 0 ||
         app.status_until > 0.0)
            ? 0.05
            : -1.0)) {
    }
    thumb_workers_stop();
    dims_save();
    free(g_dims);
    flush_deferred_tex();
    if (app.preview_tex != R_INVALID_ID)
        Rtexture_destroy(app.preview_tex);
    for (int i = 0; i < app.ngifs; i++) {
        if (app.gifs[i].tex != R_INVALID_ID)
            Rtexture_destroy(app.gifs[i].tex);
        free(app.gifs[i].url);
    }
    free(app.gifs);
    for (int i = 0; i < g_nfavs; i++) {
        if (g_favs[i].tex != R_INVALID_ID)
            Rtexture_destroy(g_favs[i].tex);
        free(g_favs[i].payload);
    }
    free(g_favs);
    for (int i = 0; i < g_nthumbs; i++)
        if (g_thumbs[i].tex != R_INVALID_ID)
            Rtexture_destroy(g_thumbs[i].tex);
    free(g_thumbs);
    free_entries();
    free(app.filtered);
    free(app.dir);
    Rshutdown();
    return 0;
}
