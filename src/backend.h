#ifndef CLIP_BACKEND_H
#define CLIP_BACKEND_H

#include <stddef.h>

/* One clipboard payload, delivered on a worker thread or from an event loop. */
typedef void (*ClipDataCallback)(const char *mime, const void *data, size_t len,
                                 void *user);

typedef struct ClipBackend ClipBackend;

struct ClipBackend {
    int (*init)(ClipBackend *b);
    int (*fd)(ClipBackend *b);
    /* readable: the fd has events to read now. Without it, only what is
     * already queued is dispatched (never blocks). */
    int (*dispatch)(ClipBackend *b, int readable);
    void (*set_capture_primary)(ClipBackend *b, int enabled);
    void (*destroy)(ClipBackend *b);
};

ClipBackend *clip_backend_wayland(ClipDataCallback cb, void *user);
ClipBackend *clip_backend_x11(ClipDataCallback cb, void *user);

#endif
