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

#define MAX_READ (64ull << 20)

typedef struct Offer {
    struct ext_data_control_offer_v1 *offer;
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
    struct ext_data_control_manager_v1 *manager;
    struct ext_data_control_device_v1 *device;
    Offer *offers;
} Wayland;

typedef struct {
    int fd;
    char *mime;
    ClipDataCallback cb;
    void *user;
} ReadJob;

static void *reader_thread(void *arg)
{
    ReadJob *j = arg;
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
    return NULL;
}

static void receive_data(Wayland *w, Offer *o, const char *mime)
{
    int fds[2];
    if (pipe2(fds, O_CLOEXEC) < 0)
        return;
    ext_data_control_offer_v1_receive(o->offer, mime, fds[1]);
    close(fds[1]);
    wl_display_flush(w->dpy);

    ReadJob *j = malloc(sizeof *j);
    if (!j) {
        close(fds[0]);
        return;
    }
    j->fd = fds[0];
    j->mime = strdup(mime);
    j->cb = w->cb;
    j->user = w->user;
    pthread_t t;
    if (pthread_create(&t, NULL, reader_thread, j) == 0) {
        pthread_detach(t);
    } else {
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

static Offer *find_offer(Wayland *w, struct ext_data_control_offer_v1 *id)
{
    for (Offer *o = w->offers; o; o = o->next)
        if (o->offer == id)
            return o;
    return NULL;
}

static void offer_mime(void *data, struct ext_data_control_offer_v1 *id,
                       const char *mime)
{
    (void)id;
    Offer *o = data;
    char **m = realloc(o->mimes, (o->n + 1) * sizeof *m);
    if (!m)
        return;
    o->mimes = m;
    o->mimes[o->n] = strdup(mime);
    if (o->mimes[o->n])
        o->n++;
}

static const struct ext_data_control_offer_v1_listener offer_listener = {
    .offer = offer_mime,
};

static void dev_data_offer(void *data, struct ext_data_control_device_v1 *dev,
                           struct ext_data_control_offer_v1 *id)
{
    (void)dev;
    Wayland *w = data;
    Offer *o = calloc(1, sizeof *o);
    if (!o)
        return;
    o->offer = id;
    o->next = w->offers;
    w->offers = o;
    ext_data_control_offer_v1_add_listener(id, &offer_listener, o);
}

/* Keep only the offer the current selection refers to. */
static void drop_offers_except(Wayland *w, Offer *keep)
{
    Offer **pp = &w->offers;
    while (*pp) {
        Offer *o = *pp;
        if (o == keep) {
            pp = &o->next;
            continue;
        }
        *pp = o->next;
        for (size_t i = 0; i < o->n; i++)
            free(o->mimes[i]);
        free(o->mimes);
        ext_data_control_offer_v1_destroy(o->offer);
        free(o);
    }
}

static void dev_selection(void *data, struct ext_data_control_device_v1 *dev,
                          struct ext_data_control_offer_v1 *id)
{
    (void)dev;
    Wayland *w = data;
    if (!id)
        return;
    Offer *o = find_offer(w, id);
    if (!o)
        return;
    const char *mime = choose_mime(o);
    if (mime)
        receive_data(w, o, mime);
    drop_offers_except(w, o);
}

static void dev_finished(void *data, struct ext_data_control_device_v1 *dev)
{
    (void)data;
    (void)dev;
}

static void dev_primary_selection(void *data,
                                  struct ext_data_control_device_v1 *dev,
                                  struct ext_data_control_offer_v1 *id)
{
    (void)data;
    (void)dev;
    (void)id;
}

static const struct ext_data_control_device_v1_listener dev_listener = {
    .data_offer = dev_data_offer,
    .selection = dev_selection,
    .finished = dev_finished,
    .primary_selection = dev_primary_selection,
};

static void reg_global(void *data, struct wl_registry *reg, uint32_t name,
                       const char *iface, uint32_t version)
{
    (void)version;
    Wayland *w = data;
    if (!strcmp(iface, ext_data_control_manager_v1_interface.name) && !w->manager)
        w->manager = wl_registry_bind(reg, name,
                                     &ext_data_control_manager_v1_interface, 1);
    else if (!strcmp(iface, wl_seat_interface.name) && !w->seat)
        w->seat = wl_registry_bind(reg, name, &wl_seat_interface, 1);
}

static void reg_global_remove(void *data, struct wl_registry *reg, uint32_t name)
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
        fprintf(stderr, "clipd: cannot connect to Wayland display\n");
        return -1;
    }
    w->registry = wl_display_get_registry(w->dpy);
    wl_registry_add_listener(w->registry, &reg_listener, w);
    wl_display_roundtrip(w->dpy);
    if (!w->manager || !w->seat) {
        fprintf(stderr,
                "clipd: no ext-data-control-v1 or seat on this compositor\n");
        return -1;
    }
    w->device = ext_data_control_manager_v1_get_data_device(w->manager, w->seat);
    ext_data_control_device_v1_add_listener(w->device, &dev_listener, w);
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
    /* a compositor that went away leaves poll() readable forever: without
     * this the loop would spin at 100% of a core until the session ends */
    if (wl_display_get_error(w->dpy))
        return -1;
    if (wl_display_flush(w->dpy) < 0 && errno != EAGAIN)
        return -1;
    return 0;
}
static void wl_destroy(ClipBackend *b)
{
    Wayland *w = (Wayland *)b;
    drop_offers_except(w, NULL);
    if (w->device)
        ext_data_control_device_v1_destroy(w->device);
    if (w->manager)
        ext_data_control_manager_v1_destroy(w->manager);
    if (w->seat)
        wl_seat_destroy(w->seat);
    if (w->registry)
        wl_registry_destroy(w->registry);
    if (w->dpy)
        wl_display_disconnect(w->dpy);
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
    w->base.destroy = wl_destroy;
    w->cb = cb;
    w->user = user;
    return (ClipBackend *)w;
}
