#include "backend.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <wayland-client.h>

#include "ext-data-control-v1.h"
#include "wlr-data-control-unstable-v1.h"

#define MAX_READ (64ull << 20)

typedef struct Offer {
    void *proxy;
    int is_wlr;
    char **mimes;
    size_t n;
    struct Offer *next;
} Offer;

typedef struct {
    ClipBackend base;
    ClipDataCallback cb;
    void *user;
    struct wl_display *dpy;
    struct wl_registry *registry;
    struct wl_seat *seat;
    struct ext_data_control_manager_v1 *ext_manager;
    struct ext_data_control_device_v1 *ext_device;
    struct zwlr_data_control_manager_v1 *wlr_manager;
    struct zwlr_data_control_device_v1 *wlr_device;
    uint32_t wlr_version;
    int use_wlr;
    int capture_primary;
    Offer *offers;
    Offer *sel_offer;
    Offer *pri_offer;
    pthread_mutex_t readers_lock;
    pthread_cond_t readers_cond;
    int active_readers;
} Wayland;

typedef struct {
    Wayland *w;
    int fd;
    char *mime;
    ClipDataCallback cb;
    void *user;
} ReadJob;

static void *reader_thread(void *arg)
{
    ReadJob *j = arg;
    Wayland *w = j->w;
    size_t cap = 1 << 16, len = 0;
    char *buf = malloc(cap);
    if (buf) {
        for (;;) {
            if (len == cap) {
                if (cap >= MAX_READ)
                    break;
                cap *= 2;
                char *nb = realloc(buf, cap);
                if (!nb)
                    break;
                buf = nb;
            }
            ssize_t r = read(j->fd, buf + len, cap - len);
            if (r > 0)
                len += (size_t)r;
            else if (r == 0)
                break;
            else if (errno != EINTR)
                break;
        }
    }
    close(j->fd);
    if (buf && len)
        j->cb(j->mime, buf, len, j->user);
    free(buf);
    free(j->mime);
    free(j);
    pthread_mutex_lock(&w->readers_lock);
    w->active_readers--;
    if (w->active_readers == 0)
        pthread_cond_broadcast(&w->readers_cond);
    pthread_mutex_unlock(&w->readers_lock);
    return NULL;
}

static void receive_data(Wayland *w, Offer *o, const char *mime)
{
    int fds[2];
    if (pipe2(fds, O_CLOEXEC) < 0)
        return;
    if (o->is_wlr)
        zwlr_data_control_offer_v1_receive(o->proxy, mime, fds[1]);
    else
        ext_data_control_offer_v1_receive(o->proxy, mime, fds[1]);
    close(fds[1]);
    wl_display_flush(w->dpy);

    ReadJob *j = malloc(sizeof *j);
    if (!j) {
        close(fds[0]);
        return;
    }
    j->w = w;
    j->fd = fds[0];
    j->mime = strdup(mime);
    if (!j->mime) {
        close(fds[0]);
        free(j);
        return;
    }
    j->cb = w->cb;
    j->user = w->user;
    pthread_mutex_lock(&w->readers_lock);
    w->active_readers++;
    pthread_mutex_unlock(&w->readers_lock);
    pthread_t t;
    if (pthread_create(&t, NULL, reader_thread, j) == 0) {
        pthread_detach(t);
    } else {
        pthread_mutex_lock(&w->readers_lock);
        w->active_readers--;
        if (w->active_readers == 0)
            pthread_cond_broadcast(&w->readers_cond);
        pthread_mutex_unlock(&w->readers_lock);
        close(fds[0]);
        free(j->mime);
        free(j);
    }
}

static int mime_score(const char *m)
{
    if (!strcmp(m, "image/png"))
        return 100;
    if (!strncmp(m, "text/plain", 10))
        return 90;
    if (!strcmp(m, "UTF8_STRING"))
        return 89;
    if (!strcmp(m, "text/html"))
        return 70;
    if (!strncmp(m, "image/", 6))
        return 60;
    if (!strcmp(m, "TEXT") || !strcmp(m, "STRING"))
        return 50;
    return 10;
}

static const char *choose_mime(Offer *o)
{
    const char *best = NULL;
    int bs = -1;
    for (size_t i = 0; i < o->n; i++) {
        int s = mime_score(o->mimes[i]);
        if (s > bs) {
            bs = s;
            best = o->mimes[i];
        }
    }
    return best;
}

static Offer *find_offer(Wayland *w, void *proxy)
{
    for (Offer *o = w->offers; o; o = o->next)
        if (o->proxy == proxy)
            return o;
    return NULL;
}

static void add_offer_mime(Offer *o, const char *mime)
{
    char **m = realloc(o->mimes, (o->n + 1) * sizeof *m);
    if (!m)
        return;
    o->mimes = m;
    o->mimes[o->n] = strdup(mime);
    if (o->mimes[o->n])
        o->n++;
}

static void destroy_offer(Offer *o)
{
    for (size_t i = 0; i < o->n; i++)
        free(o->mimes[i]);
    free(o->mimes);
    if (o->proxy) {
        if (o->is_wlr)
            zwlr_data_control_offer_v1_destroy(o->proxy);
        else
            ext_data_control_offer_v1_destroy(o->proxy);
    }
    free(o);
}

/* Free every offer not referenced by sel_offer or pri_offer. */
static void drop_stale_offers(Wayland *w)
{
    Offer **pp = &w->offers;
    while (*pp) {
        Offer *o = *pp;
        if (o == w->sel_offer || o == w->pri_offer) {
            pp = &o->next;
            continue;
        }
        *pp = o->next;
        destroy_offer(o);
    }
}

static void handle_selection(Wayland *w, void *id, int is_primary)
{
    if (!id) {
        if (is_primary)
            w->pri_offer = NULL;
        else
            w->sel_offer = NULL;
        drop_stale_offers(w);
        return;
    }
    Offer *o = find_offer(w, id);
    if (!o)
        return;
    if (is_primary) {
        w->pri_offer = o;
        if (w->capture_primary) {
            const char *mime = choose_mime(o);
            if (mime)
                receive_data(w, o, mime);
        }
    } else {
        w->sel_offer = o;
        const char *mime = choose_mime(o);
        if (mime)
            receive_data(w, o, mime);
    }
    drop_stale_offers(w);
}

/* ------------------------------------------- ext-data-control-v1 */

static void ext_offer_mime(void *data, struct ext_data_control_offer_v1 *id,
                           const char *mime)
{
    (void)id;
    add_offer_mime(data, mime);
}

static const struct ext_data_control_offer_v1_listener ext_offer_listener = {
    .offer = ext_offer_mime,
};

static void ext_dev_data_offer(void *data,
                               struct ext_data_control_device_v1 *dev,
                               struct ext_data_control_offer_v1 *id)
{
    (void)dev;
    Wayland *w = data;
    Offer *o = calloc(1, sizeof *o);
    if (!o)
        return;
    o->proxy = id;
    o->is_wlr = 0;
    o->next = w->offers;
    w->offers = o;
    ext_data_control_offer_v1_add_listener(id, &ext_offer_listener, o);
}

static void ext_dev_selection(void *data,
                              struct ext_data_control_device_v1 *dev,
                              struct ext_data_control_offer_v1 *id)
{
    (void)dev;
    handle_selection(data, id, 0);
}

static void ext_dev_finished(void *data, struct ext_data_control_device_v1 *dev)
{
    (void)data;
    (void)dev;
}

static void ext_dev_primary_selection(void *data,
                                      struct ext_data_control_device_v1 *dev,
                                      struct ext_data_control_offer_v1 *id)
{
    (void)dev;
    handle_selection(data, id, 1);
}

static const struct ext_data_control_device_v1_listener ext_dev_listener = {
    .data_offer = ext_dev_data_offer,
    .selection = ext_dev_selection,
    .finished = ext_dev_finished,
    .primary_selection = ext_dev_primary_selection,
};

/* ---------------------------------- wlr-data-control-unstable-v1 */

static void wlr_offer_mime(void *data, struct zwlr_data_control_offer_v1 *id,
                           const char *mime)
{
    (void)id;
    add_offer_mime(data, mime);
}

static const struct zwlr_data_control_offer_v1_listener wlr_offer_listener = {
    .offer = wlr_offer_mime,
};

static void wlr_dev_data_offer(void *data,
                               struct zwlr_data_control_device_v1 *dev,
                               struct zwlr_data_control_offer_v1 *id)
{
    (void)dev;
    Wayland *w = data;
    Offer *o = calloc(1, sizeof *o);
    if (!o)
        return;
    o->proxy = id;
    o->is_wlr = 1;
    o->next = w->offers;
    w->offers = o;
    zwlr_data_control_offer_v1_add_listener(id, &wlr_offer_listener, o);
}

static void wlr_dev_selection(void *data,
                              struct zwlr_data_control_device_v1 *dev,
                              struct zwlr_data_control_offer_v1 *id)
{
    (void)dev;
    handle_selection(data, id, 0);
}

static void wlr_dev_finished(void *data,
                             struct zwlr_data_control_device_v1 *dev)
{
    (void)data;
    (void)dev;
}

static void wlr_dev_primary_selection(void *data,
                                      struct zwlr_data_control_device_v1 *dev,
                                      struct zwlr_data_control_offer_v1 *id)
{
    (void)dev;
    handle_selection(data, id, 1);
}

static const struct zwlr_data_control_device_v1_listener wlr_dev_listener = {
    .data_offer = wlr_dev_data_offer,
    .selection = wlr_dev_selection,
    .finished = wlr_dev_finished,
    .primary_selection = wlr_dev_primary_selection,
};

/* ------------------------------------------------------ registry */

static void reg_global(void *data, struct wl_registry *reg, uint32_t name,
                       const char *iface, uint32_t version)
{
    Wayland *w = data;
    if (!strcmp(iface, ext_data_control_manager_v1_interface.name) &&
        !w->ext_manager) {
        w->ext_manager = wl_registry_bind(
            reg, name, &ext_data_control_manager_v1_interface, 1);
    } else if (!strcmp(iface, zwlr_data_control_manager_v1_interface.name) &&
               !w->wlr_manager) {
        uint32_t v = version >= 2 ? 2 : 1;
        w->wlr_version = v;
        w->wlr_manager = wl_registry_bind(
            reg, name, &zwlr_data_control_manager_v1_interface, v);
    } else if (!strcmp(iface, wl_seat_interface.name) && !w->seat) {
        w->seat = wl_registry_bind(reg, name, &wl_seat_interface, 1);
    }
}

static void reg_global_remove(void *data, struct wl_registry *reg,
                              uint32_t name)
{
    (void)data;
    (void)reg;
    (void)name;
}

static const struct wl_registry_listener reg_listener = {
    .global = reg_global,
    .global_remove = reg_global_remove,
};

static int wl_init(ClipBackend *b)
{
    Wayland *w = (Wayland *)b;
    w->dpy = wl_display_connect(NULL);
    if (!w->dpy) {
        fprintf(stderr, "clipboard-no-bs-daemon: cannot connect to Wayland display\n");
        return -1;
    }
    w->registry = wl_display_get_registry(w->dpy);
    wl_registry_add_listener(w->registry, &reg_listener, w);
    wl_display_roundtrip(w->dpy);
    if (!w->seat || (!w->ext_manager && !w->wlr_manager)) {
        fprintf(stderr,
                "clipboard-no-bs-daemon: no ext-data-control-v1, wlr-data-control-unstable-v1, "
                "or seat on this compositor\n");
        return -1;
    }
    if (w->ext_manager) {
        w->use_wlr = 0;
        w->ext_device =
            ext_data_control_manager_v1_get_data_device(w->ext_manager,
                                                        w->seat);
        ext_data_control_device_v1_add_listener(w->ext_device,
                                                &ext_dev_listener, w);
        fprintf(stderr, "clipboard-no-bs-daemon: wayland protocol ext-data-control-v1\n");
    } else {
        w->use_wlr = 1;
        w->wlr_device =
            zwlr_data_control_manager_v1_get_data_device(w->wlr_manager,
                                                         w->seat);
        zwlr_data_control_device_v1_add_listener(w->wlr_device,
                                                 &wlr_dev_listener, w);
        fprintf(stderr,
                "clipboard-no-bs-daemon: wayland protocol wlr-data-control-unstable-v1 v%u\n",
                w->wlr_version);
    }
    wl_display_flush(w->dpy);
    return 0;
}

static int wl_fd(ClipBackend *b)
{
    return wl_display_get_fd(((Wayland *)b)->dpy);
}

static int wl_dispatch(ClipBackend *b, int readable)
{
    Wayland *w = (Wayland *)b;
    if (readable) {
        if (wl_display_dispatch(w->dpy) < 0)
            return -1;
    } else if (wl_display_dispatch_pending(w->dpy) < 0) {
        return -1;
    }
    if (wl_display_get_error(w->dpy))
        return -1;
    if (wl_display_flush(w->dpy) < 0 && errno != EAGAIN)
        return -1;
    return 0;
}

static void wl_set_capture_primary(ClipBackend *b, int enabled)
{
    ((Wayland *)b)->capture_primary = enabled ? 1 : 0;
}

static void wl_destroy(ClipBackend *b)
{
    Wayland *w = (Wayland *)b;
    pthread_mutex_lock(&w->readers_lock);
    while (w->active_readers > 0)
        pthread_cond_wait(&w->readers_cond, &w->readers_lock);
    pthread_mutex_unlock(&w->readers_lock);
    w->sel_offer = NULL;
    w->pri_offer = NULL;
    drop_stale_offers(w);
    if (w->ext_device)
        ext_data_control_device_v1_destroy(w->ext_device);
    if (w->ext_manager)
        ext_data_control_manager_v1_destroy(w->ext_manager);
    if (w->wlr_device)
        zwlr_data_control_device_v1_destroy(w->wlr_device);
    if (w->wlr_manager)
        zwlr_data_control_manager_v1_destroy(w->wlr_manager);
    if (w->seat)
        wl_seat_destroy(w->seat);
    if (w->registry)
        wl_registry_destroy(w->registry);
    if (w->dpy)
        wl_display_disconnect(w->dpy);
    pthread_cond_destroy(&w->readers_cond);
    pthread_mutex_destroy(&w->readers_lock);
    free(w);
}

ClipBackend *clip_backend_wayland(ClipDataCallback cb, void *user)
{
    Wayland *w = calloc(1, sizeof *w);
    if (!w)
        return NULL;
    w->base.init = wl_init;
    w->base.fd = wl_fd;
    w->base.dispatch = wl_dispatch;
    w->base.set_capture_primary = wl_set_capture_primary;
    w->base.destroy = wl_destroy;
    w->cb = cb;
    w->user = user;
    pthread_mutex_init(&w->readers_lock, NULL);
    pthread_cond_init(&w->readers_cond, NULL);
    return (ClipBackend *)w;
}
