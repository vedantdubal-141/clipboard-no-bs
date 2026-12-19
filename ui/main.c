/*
 * clip-ui - the clipboard picker: search, browse, preview, copy back.
 *
 * Reads the history the clipd daemon keeps in $CLIP_DIR (default
 * ~/.local/share/clip): index.tsv, newest first, and blobs/<sha256>.
 * Copying hands the payload to a small holder (wl-copy / xclip) that keeps
 * serving the clipboard after this window quits.
 */
#include <Raven.h>

#include "emoji_data.h"

#include <errno.h>
#include <fcntl.h>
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

#define PREVIEW_LIMIT (256 * 1024)
#define MAX_ROWS 60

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
    "(ง'̀-'́)ง", "(⌒⃒ε⃒)⌒",
    "←(≧ᴥ≦)←", "(お･ω･お)",
    "(つ｡◕‿◕｡)つ", "(ง•ᴥ•)ง",
    "(≧▽≦)", "(≧Θ≦)",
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
    char preview_hash[65];
    Rid pending_tex;

    Tab tab;
    Rid tab_btn[TAB_COUNT];
    Rid search_row, clear_btn;
    Rid clip_scroll, chip_view, chip_scroll, chip_box, chip_pager, chip_page_label;
    int chip_page;
    Rid gif_view, gif_search, gif_grid, gif_status, gif_panel, gif_source_input, gif_sources_box;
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

static int load_entries(void)
{
    if (!app.dir)
        app.dir = store_dir();
    if (!app.dir)
        return 0;
    free_entries();
    char *list = daemon_cmd("LIST");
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

/* 1 on a long press release, 0 otherwise. ctx tells the sources apart. */
static int press_track(int ctx, int idx, const REvent *ev)
{
    if (ev->type == R_EVENT_MOUSE_DOWN && ev->button == R_MOUSE_LEFT) {
        g_press_ctx = ctx;
        g_press_idx = idx;
        g_press_time = Rget_time();
        return 0;
    }
    if (ev->type == R_EVENT_MOUSE_UP && ev->button == R_MOUSE_LEFT) {
        int lp = (g_press_ctx == ctx && g_press_idx == idx &&
                  Rget_time() - g_press_time > LONG_PRESS);
        g_press_ctx = -1;
        g_press_idx = -1;
        return lp;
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

static char *ensure_thumb(Entry *e)
{
    char *dir = thumb_dir();
    if (!dir)
        return NULL;
    size_t n = strlen(dir) + strlen(e->hash) + 8;
    char *path = malloc(n);
    if (!path) {
        free(dir);
        return NULL;
    }
    snprintf(path, n, "%s/%s.png", dir, e->hash);
    free(dir);
    if (access(path, R_OK) == 0)
        return path;
    char *blob = blob_path(e->hash);
    if (!blob) {
        free(path);
        return NULL;
    }
    char *argv[] = {"magick", blob, "-thumbnail", "96x96", path, NULL};
    int ok = run_cmd(argv);
    if (!ok) {
        char *argv2[] = {"convert", blob, "-thumbnail", "96x96", path, NULL};
        ok = run_cmd(argv2);
    }
    free(blob);
    if (!ok) {
        free(path);
        return NULL;
    }
    return path;
}

static Rid thumb_for(Entry *e)
{
    for (int i = 0; i < g_nthumbs; i++)
        if (!strcmp(g_thumbs[i].hash, e->hash))
            return g_thumbs[i].tex;
    char *p = ensure_thumb(e);
    Rid tex = p ? Rtexture_create_from_file(p) : R_INVALID_ID;
    free(p);
    Thumb *t = realloc(g_thumbs, (g_nthumbs + 1) * sizeof *t);
    if (!t) {
        if (tex != R_INVALID_ID)
            Rtexture_destroy(tex);
        return R_INVALID_ID;
    }
    g_thumbs = t;
    memcpy(t[g_nthumbs].hash, e->hash, 65);
    t[g_nthumbs].tex = tex;
    g_nthumbs++;
    return tex;
}

/* Ask ImageMagick for the natural size once per image. */
static void ensure_dims(Entry *e)
{
    if (e->iw || !is_image(e->mime))
        return;
    char *blob = blob_path(e->hash);
    if (!blob)
        return;
    int fds[2];
    if (pipe(fds) != 0) {
        free(blob);
        return;
    }
    pid_t p = fork();
    if (p == 0) {
        dup2(fds[1], 1);
        close(fds[0]);
        close(fds[1]);
        execlp("identify", "identify", "-format", "%w %h", blob, (char *)NULL);
        _exit(127);
    }
    close(fds[1]);
    if (p > 0) {
        char buf[64] = "";
        ssize_t r = read(fds[0], buf, sizeof buf - 1);
        if (r > 0) {
            buf[r] = '\0';
            sscanf(buf, "%d %d", &e->iw, &e->ih);
        }
        waitpid(p, NULL, 0);
    }
    close(fds[0]);
    free(blob);
}

/* ---------------------------------------------------------------- filter */

static int matches(Entry *e, const char *q)
{
    if (strcasestr(e->mime, q))
        return 1;
    return e->snippet && strcasestr(e->snippet, q);
}

static void filter(void)
{
    app.nf = 0;
    if (app.tab == TAB_FAV) {
        for (int i = 0; i < app.n; i++)
            if (app.entries[i].pinned)
                app.filtered[app.nf++] = i;
    } else {
        const char *q = Rtext_input_get_text(app.search);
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

static void rebuild_rows(void)
{
    if (app.pending_tex != R_INVALID_ID) {
        Rtexture_destroy(app.pending_tex);
        app.pending_tex = R_INVALID_ID;
    }
    Rwidget_clear_children(app.listbox);
    if (app.preview_tex != R_INVALID_ID) {
        app.pending_tex = app.preview_tex;
        app.preview_tex = R_INVALID_ID;
    }
    app.preview_hash[0] = '\0';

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

    for (int fi = 0; fi < app.nf && fi < MAX_ROWS; fi++) {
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
            }
        } else {
            Rid icon = Rwidget_add_child(top, Rwidget_create(R_WIDGET_IMAGE));
            Rimage_set_texture(icon, Ricon_get("file-text"));
            Rimage_set_tint_text(icon, 1);
            Rwidget_set_size(icon, 20, 20);
            Rslot_set_valign(icon, R_VALIGN_CENTER);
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
        if (is_image(e->mime) && e->iw)
            snprintf(sub, sizeof sub, "%s  ·  %.1f KB", e->mime,
                     (double)e->size / 1024.0);
        else
            snprintf(sub, sizeof sub, "%s  ·  %.1f KB", e->mime,
                     (double)e->size / 1024.0);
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
        if (g_nfavs > 0) {
            Rid ttl = Rwidget_add_child(app.listbox, Rlabel_create("Saved"));
            Rlabel_set_text_size(ttl, 12);
            Rwidget_set_opacity(ttl, 0.6f);
            Rid wrap = Rwidget_add_child(app.listbox,
                                         Rwidget_create(R_WIDGET_WRAP_BOX));
            Rpanel_set_spacing(wrap, 8);
            for (int i = 0; i < g_nfavs; i++) {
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
        float y = 0, view = 480;
        for (int i = 0; i < app.sel && i < MAX_ROWS; i++)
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

static void copy_selected(void)
{
    if (app.sel >= 0 && app.sel < app.nf) {
        Entry *e = &app.entries[app.filtered[app.sel]];
        char *bp = blob_path(e->hash);
        size_t len = 0;
        char *data = bp ? read_file(bp, (size_t)-1, &len) : NULL;
        if (data)
            spawn_holder(e->mime, data, len);
        free(data);
        free(bp);
    }
    Rquit(0);
}

static void refresh_all(void)
{
    int keep = app.sel;
    load_entries();
    filter();
    app.sel = keep < app.nf ? keep : (app.nf ? app.nf - 1 : 0);
    char h[64];
    snprintf(h, sizeof h, "Clipboard history  ·  %d", app.nf);
    Rlabel_set_text(app.header, h);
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
    app.sel = 0;
    filter();
    rebuild_rows();
    char h[64];
    snprintf(h, sizeof h, "Clipboard history  ·  %d", app.nf);
    Rlabel_set_text(app.header, h);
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
}

/* The search field keeps the focus, so Up/Down would go to its caret:
 * take them before any widget does, on the tabs that show a list. */
static int on_window_event(Rid window, const REvent *ev, void *ud)
{
    (void)window;
    (void)ud;
    if (ev->type != R_EVENT_KEY_DOWN)
        return 0;
    if (app.tab != TAB_CLIP && app.tab != TAB_FAV)
        return 0;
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
    default:
        h[0] = '\0';
    }
    if (!g_daemon)
        snprintf(h + strlen(h), sizeof h - strlen(h), "   ·   clipd off");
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
    if (!press_track(0, idx, ev))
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

static char *str_trim_dup(const char *s);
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

static void save_gif_source(const char *tpl)
{
    char *path = gif_sources_path();
    FILE *f = path ? fopen(path, "a") : NULL;
    if (f) {
        fprintf(f, "%s\n", tpl);
        fclose(f);
    }
    free(path);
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
static void spawn_holder_file(const char *mime, const char *path)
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
        Rlabel_set_text(app.gif_status, "Download failed");
        return;
    }
    spawn_holder_file("image/gif", g_copy_path);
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
    if (press_track(2, idx, ev)) {
        fav_toggle(g_favs[idx].kind, g_favs[idx].payload);
        rebuild_rows();
        return 1;
    }
    if (ev->type == R_EVENT_MOUSE_UP && ev->button == R_MOUSE_LEFT &&
        g_favs[idx].kind == 1) {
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
    if (press_track(1, idx, ev)) {
        fav_toggle(1, app.gifs[idx].url);
        rebuild_gif_grid();
        return 1;
    }
    if (ev->type == R_EVENT_MOUSE_UP && ev->button == R_MOUSE_LEFT) {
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
    for (int i = 0; i < app.ngifs; i++)
        free(app.gifs[i].url);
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
    if (app.copy_pid > 0) {
        int st;
        pid_t r = waitpid(app.copy_pid, &st, WNOHANG);
        if (r == app.copy_pid)
            copy_gif_done();
        return;
    }
    if (app.gif_pid <= 0)
        return;
    int st;
    pid_t r = waitpid(app.gif_pid, &st, WNOHANG);
    if (r != app.gif_pid)
        return;
    app.gif_pid = -1;
    gif_fetch_done();
}

static void gif_search(const char *q)
{
    if (!q || !*q)
        return;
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

static void rebuild_sources_panel(void)
{
    Rwidget_clear_children(app.gif_sources_box);
    char **src = NULL;
    int n = load_gif_sources(&src);
    for (int i = 0; i < n; i++) {
        char buf[320];
        snprintf(buf, sizeof buf, "%d. %s", i + 1, src[i]);
        label(app.gif_sources_box, buf, 10, 0.55f);
        free(src[i]);
    }
    free(src);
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

static void on_gif_menu(Rid b, void *ud)
{
    (void)b;
    (void)ud;
    static int shown;
    shown = !shown;
    rebuild_sources_panel();
    Rwidget_set_visibility(app.gif_panel, shown ? R_VISIBLE : R_COLLAPSED);
}

static void set_tab(Tab t)
{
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
    Rwidget_set_visibility(app.clear_btn, t == TAB_CLIP ? R_VISIBLE : R_COLLAPSED);
    if (chips)
        rebuild_chips();
    filter();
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
    app.window = Rwindow_create("Clipboard", 760, 620,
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

    Rid pill = border(top, 100, 6);
    Rborder_set_background(pill, 1, 1, 1, 0.06f);
    Rwidget_set_size(pill, -1, 32);
    Rid ph = hbox(pill, 6, 0);
    Rid pill_icon = Rwidget_add_child(ph, Rwidget_create(R_WIDGET_IMAGE));
    Rimage_set_texture(pill_icon, Ricon_get("paste"));
    Rimage_set_tint_text(pill_icon, 1);
    Rwidget_set_size(pill_icon, 14, 14);
    Rslot_set_valign(pill_icon, R_VALIGN_CENTER);
    label(ph, "Clipboard", 12, 0.8f);
    Rslot_set_valign(pill, R_VALIGN_CENTER);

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

    Rid foot = hbox(root, 14, 0);
    label(foot, "↑↓ move", 11, 0.45f);
    label(foot, "Enter copy", 11, 0.45f);
    label(foot, "Esc quit", 11, 0.45f);

    Rwindow_register_shortcut(app.window, R_KEY_ESCAPE, 0, "app.quit");
    Rwindow_register_shortcut(app.window, R_KEY_DOWN, 0, "clip.down");
    Rwindow_register_shortcut(app.window, R_KEY_UP, 0, "clip.up");
    Rwindow_register_shortcut(app.window, R_KEY_P, R_MOD_CTRL, "clip.pin");
    Raction_bind("clip.down", on_action, &app);
    Raction_bind("clip.up", on_action, &app);
    Raction_bind("clip.pin", on_action, &app);
    Raction_bind("clip.copy", on_action, &app);

    Rwindow_set_event_hook(app.window, on_window_event, NULL);
    Rwidget_focus(app.search);
    set_tab(TAB_CLIP);
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    if (!Rinit(R_BACKEND_DEFAULT))
        return 1;
    const char *theme = getenv("CLIP_UI_THEME");
    Rtheme_apply(theme && !strcmp(theme, "dark") ? R_THEME_DARK
                                                 : R_THEME_GLASS_DARK);
    app.preview_tex = R_INVALID_ID;
    app.pending_tex = R_INVALID_ID;
    app.gif_pid = -1;
    app.copy_pid = -1;
    app.sel = 0;
    if (!load_entries()) {
        fprintf(stderr, "clip-ui: no clipboard store found\n");
        Rshutdown();
        return 1;
    }
    build_ui();
    const char *tab = getenv("CLIP_UI_TAB");
    if (tab) {
        static const char *const names[] = {"clip", "fav", "emoji",
                                           "gif", "kaomoji", "symbols"};
        for (int i = 0; i < TAB_COUNT; i++)
            if (!strcmp(tab, names[i]))
                set_tab((Tab)i);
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
        for (int i = 0; i < 12; i++)
            Rdraw_frame();
        if (getenv("CLIP_UI_TREE"))
            fprintf(stderr, "%s\n", Rtest_dump_tree(app.window));
        Rtest_save_png(app.window, shot);
        Rquit(0);
    }
    Rset_frame_callback(on_frame, NULL);
    while (Rwait_frame((app.gif_pid > 0 || app.copy_pid > 0) ? 0.05 : -1.0)) {
    }
    for (int i = 0; i < g_nthumbs; i++)
        if (g_thumbs[i].tex != R_INVALID_ID)
            Rtexture_destroy(g_thumbs[i].tex);
    free(g_thumbs);
    Rshutdown();
    return 0;
}
