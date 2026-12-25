#include "backend.h"

#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <xcb/xcb.h>
#include <xcb/xfixes.h>

#define MAX_ENTRY (64ull << 20)

typedef struct {
    ClipBackend base;
    ClipDataCallback cb;
    void *user;
    xcb_connection_t *c;
    xcb_screen_t *screen;
    xcb_window_t win;
    int xfixes_event;
    xcb_atom_t a_clipboard, a_primary, a_targets, a_incr, a_prop, a_ts;
    xcb_atom_t a_utf8, a_text, a_plain, a_plain_utf8, a_html, a_png;
    int capture_primary;
    int busy;
    xcb_atom_t cur_selection;
    xcb_atom_t target;
    unsigned char *buf;
    size_t len, cap;
    int incr;
    time_t busy_since;
} X11;

static xcb_atom_t intern(xcb_connection_t *c, const char *name)
{
    xcb_intern_atom_reply_t *r =
        xcb_intern_atom_reply(c, xcb_intern_atom(c, 0, strlen(name), name), NULL);
    xcb_atom_t a = r ? r->atom : XCB_ATOM_NONE;
    free(r);
    return a;
}

/* Real server timestamp: an empty property change comes back as a
 * PropertyNotify carrying the current server time. */
static xcb_timestamp_t server_time(X11 *x)
{
    xcb_change_property(x->c, XCB_PROP_MODE_APPEND, x->win, x->a_ts,
                        XCB_ATOM_STRING, 8, 1, "a");
    xcb_flush(x->c);
    for (;;) {
        xcb_generic_event_t *ev = xcb_wait_for_event(x->c);
        if (!ev)
            return XCB_CURRENT_TIME;
        if ((ev->response_type & ~0x80) == XCB_PROPERTY_NOTIFY) {
            xcb_property_notify_event_t *p = (void *)ev;
            if (p->atom == x->a_ts) {
                xcb_timestamp_t t = p->time;
                free(ev);
                return t;
            }
        }
        free(ev);
    }
}

static int append(X11 *x, const void *data, size_t len)
{
    if (x->len + len > MAX_ENTRY)
        return 0;
    if (x->len + len > x->cap) {
        size_t cap = x->cap ? x->cap : 65536;
        while (cap < x->len + len)
            cap *= 2;
        unsigned char *nb = realloc(x->buf, cap);
        if (!nb)
            return 0;
        x->buf = nb;
        x->cap = cap;
    }
    memcpy(x->buf + x->len, data, len);
    x->len += len;
    return 1;
}

static int read_prop(X11 *x, xcb_atom_t prop, xcb_atom_t *type,
                     unsigned char **data, size_t *len)
{
    xcb_get_property_reply_t *r = xcb_get_property_reply(
        x->c, xcb_get_property(x->c, 0, x->win, prop, XCB_ATOM_ANY, 0, 0x1fffffff),
        NULL);
    if (!r)
        return 0;
    *type = r->type;
    *len = (size_t)xcb_get_property_value_length(r);
    *data = NULL;
    if (*len) {
        *data = malloc(*len);
        if (*data)
            memcpy(*data, xcb_get_property_value(r), *len);
        else
            *len = 0;
    }
    free(r);
    xcb_delete_property(x->c, x->win, prop);
    xcb_flush(x->c);
    return 1;
}

static char *mime_for_target(X11 *x, xcb_atom_t t)
{
    if (t == x->a_png)
        return strdup("image/png");
    if (t == x->a_utf8 || t == x->a_text || t == x->a_plain ||
        t == x->a_plain_utf8)
        return strdup("text/plain");
    if (t == x->a_html)
        return strdup("text/html");
    xcb_get_atom_name_reply_t *r =
        xcb_get_atom_name_reply(x->c, xcb_get_atom_name(x->c, t), NULL);
    char *s = strdup("application/octet-stream");
    if (r) {
        free(s);
        s = strndup(xcb_get_atom_name_name(r), xcb_get_atom_name_name_length(r));
        free(r);
    }
    return s;
}

static xcb_atom_t choose_target(X11 *x, const xcb_atom_t *atoms, size_t n)
{
    xcb_atom_t best = XCB_ATOM_NONE;
    int bs = -1;
    for (size_t i = 0; i < n; i++) {
        int s;
        if (atoms[i] == x->a_png)
            s = 100;
        else if (atoms[i] == x->a_utf8)
            s = 95;
        else if (atoms[i] == x->a_plain_utf8)
            s = 94;
        else if (atoms[i] == x->a_plain)
            s = 90;
        else if (atoms[i] == x->a_text)
            s = 80;
        else if (atoms[i] == x->a_html)
            s = 70;
        else
            s = 10;
        if (s > bs) {
            bs = s;
            best = atoms[i];
        }
    }
    return best;
}

static void deliver(X11 *x)
{
    char *mime = mime_for_target(x, x->target);
    if (mime && x->len)
        x->cb(mime, x->buf, x->len, x->user);
    free(mime);
    x->busy = 0;
    x->incr = 0;
    x->len = 0;
}

static void start_fetch(X11 *x, xcb_atom_t selection, xcb_timestamp_t t)
{
    x->busy = 1;
    x->incr = 0;
    x->len = 0;
    x->cur_selection = selection;
    x->target = x->a_targets;
    x->busy_since = time(NULL);
    xcb_convert_selection(x->c, x->win, selection, x->a_targets, x->a_prop, t);
    xcb_flush(x->c);
}

static void on_selection_notify(X11 *x, xcb_selection_notify_event_t *e)
{
    if (!x->busy || e->selection != x->cur_selection ||
        e->property == XCB_ATOM_NONE) {
        x->busy = 0;
        return;
    }
    xcb_atom_t type;
    unsigned char *data = NULL;
    size_t len = 0;
    if (!read_prop(x, e->property, &type, &data, &len)) {
        x->busy = 0;
        return;
    }
    if (x->target == x->a_targets) {
        xcb_atom_t t = choose_target(x, (xcb_atom_t *)data,
                                    len / sizeof(xcb_atom_t));
        free(data);
        if (t == XCB_ATOM_NONE) {
            x->busy = 0;
            return;
        }
        x->target = t;
        xcb_convert_selection(x->c, x->win, x->cur_selection, t, x->a_prop,
                              e->time);
        xcb_flush(x->c);
        return;
    }
    if (type == x->a_incr) {
        /* the big payload follows as property chunks; the INCR property
         * itself was already deleted by read_prop */
        free(data);
        x->incr = 1;
        return;
    }
    append(x, data, len);
    free(data);
    deliver(x);
}

static void on_property_notify(X11 *x, xcb_property_notify_event_t *e)
{
    if (e->atom != x->a_prop || e->state != XCB_PROPERTY_NEW_VALUE || !x->busy ||
        !x->incr)
        return;
    xcb_atom_t type;
    unsigned char *data = NULL;
    size_t len = 0;
    if (!read_prop(x, x->a_prop, &type, &data, &len))
        return;
    if (len == 0) {
        free(data);
        x->incr = 0;
        deliver(x);
    } else {
        append(x, data, len);
        free(data);
    }
}

static void handle(X11 *x, xcb_generic_event_t *ev)
{
    int type = ev->response_type & ~0x80;
    if (getenv("CLIP_DEBUG"))
        fprintf(stderr, "x11: event type %d\n", type);
    if (type == x->xfixes_event + XCB_XFIXES_SELECTION_NOTIFY) {
        xcb_xfixes_selection_notify_event_t *e = (void *)ev;
        if (getenv("CLIP_DEBUG"))
            fprintf(stderr, "x11: xfixes sel=%u owner=%u win=%u\n",
                    e->selection, e->owner, e->window);
        int wanted = (e->selection == x->a_clipboard) ||
                     (x->capture_primary && e->selection == x->a_primary);
        if (wanted && e->owner != x->win && !x->busy)
            start_fetch(x, e->selection, e->timestamp);
    } else if (type == XCB_SELECTION_NOTIFY) {
        xcb_selection_notify_event_t *e = (void *)ev;
        if (getenv("CLIP_DEBUG"))
            fprintf(stderr, "x11: selection notify target=%u prop=%u\n",
                    e->target, e->property);
        on_selection_notify(x, e);
    } else if (type == XCB_PROPERTY_NOTIFY) {
        on_property_notify(x, (void *)ev);
    }
}

static int x11_init(ClipBackend *b)
{
    X11 *x = (X11 *)b;
    x->c = xcb_connect(NULL, NULL);
    if (xcb_connection_has_error(x->c)) {
        fprintf(stderr, "clipboard-no-bs-daemon: cannot connect to X display\n");
        return 1;
    }
    x->screen = xcb_setup_roots_iterator(xcb_get_setup(x->c)).data;

    x->a_clipboard = intern(x->c, "CLIPBOARD");
    x->a_primary = intern(x->c, "PRIMARY");
    x->a_targets = intern(x->c, "TARGETS");
    x->a_incr = intern(x->c, "INCR");
    x->a_prop = intern(x->c, "CLIP_SELECTION");
    x->a_ts = intern(x->c, "CLIP_TIMESTAMP");
    x->a_utf8 = intern(x->c, "UTF8_STRING");
    x->a_text = intern(x->c, "TEXT");
    x->a_plain = intern(x->c, "text/plain");
    x->a_plain_utf8 = intern(x->c, "text/plain;charset=utf-8");
    x->a_html = intern(x->c, "text/html");
    x->a_png = intern(x->c, "image/png");

    x->win = xcb_generate_id(x->c);
    uint32_t mask = XCB_EVENT_MASK_PROPERTY_CHANGE;
    xcb_create_window(x->c, 0, x->win, x->screen->root, 0, 0, 1, 1, 0,
                      XCB_WINDOW_CLASS_INPUT_ONLY, XCB_COPY_FROM_PARENT,
                      XCB_CW_EVENT_MASK, &mask);
    if (getenv("CLIP_DEBUG"))
        fprintf(stderr, "x11: window %u created\n", x->win);

    const xcb_query_extension_reply_t *ext =
        xcb_get_extension_data(x->c, &xcb_xfixes_id);
    if (!ext || !ext->present) {
        fprintf(stderr, "clipboard-no-bs-daemon: XFIXES missing on this X server\n");
        return 1;
    }
    x->xfixes_event = ext->first_event;
    free(xcb_xfixes_query_version_reply(x->c,
                                       xcb_xfixes_query_version(x->c, 5, 0),
                                       NULL));
    xcb_generic_error_t *err = xcb_request_check(
        x->c,
        xcb_xfixes_select_selection_input(
            x->c, x->win, x->a_clipboard,
            XCB_XFIXES_SELECTION_EVENT_MASK_SET_SELECTION_OWNER |
                XCB_XFIXES_SELECTION_EVENT_MASK_SELECTION_WINDOW_DESTROY |
                XCB_XFIXES_SELECTION_EVENT_MASK_SELECTION_CLIENT_CLOSE));
    if (err) {
        fprintf(stderr, "clipboard-no-bs-daemon: XFIXES select input failed: error %d\n",
                err->error_code);
        free(err);
    }
    xcb_flush(x->c);
    if (getenv("CLIP_DEBUG"))
        fprintf(stderr, "x11: xfixes input selected\n");

    xcb_timestamp_t now = server_time(x);
    if (getenv("CLIP_DEBUG"))
        fprintf(stderr, "x11: server time %u, xfixes event base %d\n", now,
                x->xfixes_event);
    xcb_get_selection_owner_reply_t *own = xcb_get_selection_owner_reply(
        x->c, xcb_get_selection_owner(x->c, x->a_clipboard), NULL);
    if (getenv("CLIP_DEBUG"))
        fprintf(stderr, "x11: initial owner %u\n", own ? own->owner : 0);
    if (own && own->owner != XCB_ATOM_NONE && own->owner != x->win)
        start_fetch(x, x->a_clipboard, now);
    free(own);

    return 0;
}

static void x11_set_capture_primary(ClipBackend *b, int enabled)
{
    X11 *x = (X11 *)b;
    int en = enabled ? 1 : 0;
    if (en == x->capture_primary)
        return;
    x->capture_primary = en;
    if (!x->c || !x->win || !x->a_primary)
        return;
    uint32_t mask = en ? (XCB_XFIXES_SELECTION_EVENT_MASK_SET_SELECTION_OWNER |
                          XCB_XFIXES_SELECTION_EVENT_MASK_SELECTION_WINDOW_DESTROY |
                          XCB_XFIXES_SELECTION_EVENT_MASK_SELECTION_CLIENT_CLOSE)
                       : 0;
    xcb_xfixes_select_selection_input(x->c, x->win, x->a_primary, mask);
    xcb_flush(x->c);
}

static int x11_fd(ClipBackend *b)
{
    return xcb_get_file_descriptor(((X11 *)b)->c);
}

static int x11_dispatch(ClipBackend *b, int readable)
{
    (void)readable;
    X11 *x = (X11 *)b;
    if (xcb_connection_has_error(x->c))
        return -1;
    xcb_generic_event_t *ev;
    while ((ev = xcb_poll_for_event(x->c))) {
        handle(x, ev);
        free(ev);
    }
    if (x->busy && time(NULL) - x->busy_since > 5) {
        x->busy = 0;
        x->incr = 0;
        x->len = 0;
    }
    xcb_flush(x->c);
    return 0;
}

static void x11_destroy(ClipBackend *b)
{
    X11 *x = (X11 *)b;
    if (x->win && x->c)
        xcb_destroy_window(x->c, x->win);
    if (x->c)
        xcb_disconnect(x->c);
    free(x->buf);
    free(x);
}

ClipBackend *clip_backend_x11(ClipDataCallback cb, void *user)
{
    X11 *x = calloc(1, sizeof *x);
    if (!x)
        return NULL;
    x->base.init = x11_init;
    x->base.fd = x11_fd;
    x->base.dispatch = x11_dispatch;
    x->base.set_capture_primary = x11_set_capture_primary;
    x->base.destroy = x11_destroy;
    x->cb = cb;
    x->user = user;
    return (ClipBackend *)x;
}
