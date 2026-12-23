#ifndef CLIP_STORE_H
#define CLIP_STORE_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    char hash[65];
    char *mime;
    uint64_t size;
    int64_t time;
    int pinned;
} ClipEntry;

typedef struct ClipStore ClipStore;

/* Opens (creating if needed) a store rooted at dir. NULL on failure. */
ClipStore *clip_store_open(const char *dir);
void clip_store_close(ClipStore *s);

/* Adds one payload. Returns 1 when it is new, 0 when it was a duplicate
 * (the existing entry is then moved to the front) or could not be stored. */
int clip_store_add(ClipStore *s, const char *mime, const void *data, size_t len);

/* Number of entries, newest first. */
size_t clip_store_count(ClipStore *s);
/* Borrowed pointer to entry i; the store must not be modified while used. */
const ClipEntry *clip_store_entry(ClipStore *s, size_t i);

/* Reads entry hash back: *mime and *data are allocated (free with free),
 * *len is its size. Returns 1 on success. */
int clip_store_read(ClipStore *s, const char *hash, char **mime, void **data,
                    size_t *len);

int clip_store_remove(ClipStore *s, const char *hash);
int clip_store_set_pinned(ClipStore *s, const char *hash, int pinned);

/* Everything in the index as "hash\tmime\tsize\ttime\tpinned\n" lines,
 * newest first. Allocated; free with free. NULL on failure. */
char *clip_store_list(ClipStore *s);
/* Removes every entry (and blob), except the pinned ones when keep_pinned. */
void clip_store_clear(ClipStore *s, int keep_pinned);

/* Removes entries older than the given TTLs in seconds (0 = never expire).
 * Returns the number of entries removed. */
int clip_store_expire(ClipStore *s, int64_t unpinned_ttl_sec,
                      int64_t pinned_ttl_sec);

#endif
