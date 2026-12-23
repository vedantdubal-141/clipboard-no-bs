#include "store.h"

#include "sha256.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define MAX_ENTRIES 1000
#define MAX_TOTAL_BYTES (512ull << 20)
#define MAX_ENTRY_BYTES (64ull << 20)

struct ClipStore {
    char *dir;
    char *blobdir;
    char *indexpath;
    ClipEntry *entries;
    size_t n;
    size_t cap;
    pthread_mutex_t lock;
};

static int mkdir_p(const char *path, mode_t mode)
{
    char *p = strdup(path);
    if (!p)
        return -1;
    for (char *q = p + 1; *q; q++) {
        if (*q != '/')
            continue;
        *q = '\0';
        if (mkdir(p, mode) != 0 && errno != EEXIST) {
            free(p);
            return -1;
        }
        *q = '/';
    }
    int r = mkdir(p, mode);
    free(p);
    return (r == 0 || errno == EEXIST) ? 0 : -1;
}

static char *join(const char *a, const char *b)
{
    size_t n = strlen(a) + 1 + strlen(b) + 1;
    char *p = malloc(n);
    if (p)
        snprintf(p, n, "%s/%s", a, b);
    return p;
}

static void entry_free(ClipEntry *e)
{
    free(e->mime);
    e->mime = NULL;
}

static int load_index(ClipStore *s)
{
    FILE *f = fopen(s->indexpath, "r");
    if (!f)
        return 0;
    char *line = NULL;
    size_t linecap = 0;
    ssize_t len;
    while ((len = getline(&line, &linecap, f)) > 0) {
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r'))
            line[--len] = '\0';
        char *save = NULL;
        char *hash = strtok_r(line, "\t", &save);
        char *mime = strtok_r(NULL, "\t", &save);
        char *size = strtok_r(NULL, "\t", &save);
        char *time = strtok_r(NULL, "\t", &save);
        char *pinned = strtok_r(NULL, "\t", &save);
        if (!hash || !mime || strlen(hash) != 64)
            continue;
        if (s->n == s->cap) {
            size_t ncap = s->cap ? s->cap * 2 : 64;
            ClipEntry *ne = realloc(s->entries, ncap * sizeof *ne);
            if (!ne) {
                free(line);
                fclose(f);
                return -1;
            }
            s->entries = ne;
            s->cap = ncap;
        }
        ClipEntry *e = &s->entries[s->n++];
        memcpy(e->hash, hash, 65);
        e->mime = strdup(mime);
        e->size = size ? strtoull(size, NULL, 10) : 0;
        e->time = time ? strtoll(time, NULL, 10) : 0;
        e->pinned = pinned ? atoi(pinned) : 0;
    }
    free(line);
    fclose(f);
    return 0;
}

static int save_index(ClipStore *s)
{
    size_t plen = strlen(s->indexpath) + 5;
    char *tmp = malloc(plen);
    if (!tmp)
        return -1;
    snprintf(tmp, plen, "%s.tmp", s->indexpath);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) {
        free(tmp);
        return -1;
    }
    FILE *f = fdopen(fd, "w");
    if (!f) {
        close(fd);
        unlink(tmp);
        free(tmp);
        return -1;
    }
    for (size_t i = 0; i < s->n; i++) {
        ClipEntry *e = &s->entries[i];
        fprintf(f, "%s\t%s\t%llu\t%lld\t%d\n", e->hash, e->mime,
                (unsigned long long)e->size, (long long)e->time, e->pinned);
    }
    int write_err = ferror(f);
    if (fclose(f) != 0 || write_err || rename(tmp, s->indexpath) != 0) {
        unlink(tmp);
        free(tmp);
        return -1;
    }
    free(tmp);
    return 0;
}

ClipStore *clip_store_open(const char *dir)
{
    ClipStore *s = calloc(1, sizeof *s);
    if (!s)
        return NULL;
    s->dir = strdup(dir);
    s->blobdir = join(dir, "blobs");
    s->indexpath = join(dir, "index.tsv");
    pthread_mutex_init(&s->lock, NULL);
    if (!s->dir || !s->blobdir || !s->indexpath || mkdir_p(s->dir, 0700) != 0 ||
        mkdir_p(s->blobdir, 0700) != 0) {
        clip_store_close(s);
        return NULL;
    }
    if (load_index(s) != 0) {
        clip_store_close(s);
        return NULL;
    }
    return s;
}

void clip_store_close(ClipStore *s)
{
    if (!s)
        return;
    for (size_t i = 0; i < s->n; i++)
        entry_free(&s->entries[i]);
    free(s->entries);
    pthread_mutex_destroy(&s->lock);
    free(s->dir);
    free(s->blobdir);
    free(s->indexpath);
    free(s);
}

static int write_blob(ClipStore *s, const char *hash, const void *data, size_t len)
{
    char *path = join(s->blobdir, hash);
    if (!path)
        return -1;
    struct stat st;
    if (stat(path, &st) == 0 && (uint64_t)st.st_size == len) {
        free(path);
        return 0;
    }
    char *tmp = malloc(strlen(path) + 32);
    if (!tmp) {
        free(path);
        return -1;
    }
    sprintf(tmp, "%s.tmp.%d", path, (int)getpid());
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) {
        free(tmp);
        free(path);
        return -1;
    }
    const char *p = data;
    size_t left = len;
    int ok = 1;
    while (left > 0) {
        ssize_t w = write(fd, p, left);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            ok = 0;
            break;
        }
        p += w;
        left -= (size_t)w;
    }
    if (close(fd) != 0)
        ok = 0;
    if (!ok || rename(tmp, path) != 0) {
        unlink(tmp);
        free(tmp);
        free(path);
        return -1;
    }
    free(tmp);
    free(path);
    return 0;
}

static uint64_t total_bytes(ClipStore *s)
{
    uint64_t t = 0;
    for (size_t i = 0; i < s->n; i++)
        t += s->entries[i].size;
    return t;
}

static void prune(ClipStore *s)
{
    while (s->n > 0 &&
           (s->n > MAX_ENTRIES || total_bytes(s) > MAX_TOTAL_BYTES)) {
        size_t victim = s->n;
        for (size_t i = s->n; i-- > 0;) {
            if (!s->entries[i].pinned) {
                victim = i;
                break;
            }
        }
        if (victim == s->n)
            break;
        char *path = join(s->blobdir, s->entries[victim].hash);
        if (path) {
            unlink(path);
            free(path);
        }
        entry_free(&s->entries[victim]);
        memmove(&s->entries[victim], &s->entries[victim + 1],
                (s->n - victim - 1) * sizeof *s->entries);
        s->n--;
    }
}

static const char *normalize_mime(const char *m)
{
    if (!strncmp(m, "text/plain", 10))
        return "text/plain";
    if (!strcmp(m, "UTF8_STRING") || !strcmp(m, "TEXT") || !strcmp(m, "STRING"))
        return "text/plain";
    return m;
}

int clip_store_add(ClipStore *s, const char *mime, const void *data, size_t len)
{
    if (!s || !mime || !data || len == 0 || len > MAX_ENTRY_BYTES)
        return 0;
    mime = normalize_mime(mime);
    char hash[65];
    sha256_hex(data, len, hash);

    pthread_mutex_lock(&s->lock);
    size_t found = s->n;
    for (size_t i = 0; i < s->n; i++) {
        if (!strcmp(s->entries[i].hash, hash)) {
            found = i;
            break;
        }
    }
    int64_t now = (int64_t)time(NULL);
    if (found < s->n) {
        s->entries[found].time = now;
        if (found > 0) {
            ClipEntry e = s->entries[found];
            memmove(&s->entries[1], &s->entries[0],
                    found * sizeof *s->entries);
            s->entries[0] = e;
        }
        save_index(s);
        pthread_mutex_unlock(&s->lock);
        return 0;
    }

    if (write_blob(s, hash, data, len) != 0) {
        pthread_mutex_unlock(&s->lock);
        return 0;
    }
    if (s->n == s->cap) {
        size_t cap = s->cap ? s->cap * 2 : 64;
        ClipEntry *e = realloc(s->entries, cap * sizeof *e);
        if (!e) {
            pthread_mutex_unlock(&s->lock);
            return 0;
        }
        s->entries = e;
        s->cap = cap;
    }
    memmove(&s->entries[1], &s->entries[0], s->n * sizeof *s->entries);
    ClipEntry *e = &s->entries[0];
    memset(e, 0, sizeof *e);
    memcpy(e->hash, hash, sizeof hash);
    e->mime = strdup(mime);
    e->size = len;
    e->time = now;
    e->pinned = 0;
    s->n++;
    prune(s);
    save_index(s);
    pthread_mutex_unlock(&s->lock);
    return 1;
}

size_t clip_store_count(ClipStore *s)
{
    if (!s)
        return 0;
    pthread_mutex_lock(&s->lock);
    size_t n = s->n;
    pthread_mutex_unlock(&s->lock);
    return n;
}

const ClipEntry *clip_store_entry(ClipStore *s, size_t i)
{
    if (!s || i >= s->n)
        return NULL;
    return &s->entries[i];
}

int clip_store_read(ClipStore *s, const char *hash, char **mime, void **data,
                    size_t *len)
{
    if (!s || !hash)
        return 0;
    pthread_mutex_lock(&s->lock);
    ClipEntry *e = NULL;
    for (size_t i = 0; i < s->n; i++) {
        if (!strcmp(s->entries[i].hash, hash)) {
            e = &s->entries[i];
            break;
        }
    }
    if (!e) {
        pthread_mutex_unlock(&s->lock);
        return 0;
    }
    char *path = join(s->blobdir, e->hash);
    char *m = strdup(e->mime);
    uint64_t size = e->size;
    pthread_mutex_unlock(&s->lock);
    if (!path || !m) {
        free(path);
        free(m);
        return 0;
    }

    int fd = open(path, O_RDONLY);
    free(path);
    if (fd < 0) {
        free(m);
        return 0;
    }
    char *buf = malloc(size ? size : 1);
    size_t got = 0;
    int ok = buf != NULL;
    while (ok && got < size) {
        ssize_t r = read(fd, buf + got, size - got);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            ok = 0;
        } else if (r == 0) {
            break;
        } else {
            got += (size_t)r;
        }
    }
    close(fd);
    if (!ok) {
        free(buf);
        free(m);
        return 0;
    }
    *mime = m;
    *data = buf;
    *len = got;
    return 1;
}

int clip_store_remove(ClipStore *s, const char *hash)
{
    if (!s || !hash)
        return 0;
    pthread_mutex_lock(&s->lock);
    for (size_t i = 0; i < s->n; i++) {
        if (strcmp(s->entries[i].hash, hash))
            continue;
        char *path = join(s->blobdir, hash);
        if (path) {
            unlink(path);
            free(path);
        }
        entry_free(&s->entries[i]);
        memmove(&s->entries[i], &s->entries[i + 1],
                (s->n - i - 1) * sizeof *s->entries);
        s->n--;
        save_index(s);
        pthread_mutex_unlock(&s->lock);
        return 1;
    }
    pthread_mutex_unlock(&s->lock);
    return 0;
}

int clip_store_set_pinned(ClipStore *s, const char *hash, int pinned)
{
    if (!s || !hash)
        return 0;
    pthread_mutex_lock(&s->lock);
    for (size_t i = 0; i < s->n; i++) {
        if (strcmp(s->entries[i].hash, hash))
            continue;
        s->entries[i].pinned = pinned ? 1 : 0;
        save_index(s);
        pthread_mutex_unlock(&s->lock);
        return 1;
    }
    pthread_mutex_unlock(&s->lock);
    return 0;
}

char *clip_store_list(ClipStore *s)
{
    if (!s)
        return NULL;
    pthread_mutex_lock(&s->lock);
    size_t cap = 256, len = 0;
    char *out = malloc(cap);
    for (size_t i = 0; out && i < s->n; i++) {
        ClipEntry *e = &s->entries[i];
        size_t need = strlen(e->hash) + strlen(e->mime) + 64;
        if (len + need > cap) {
            while (len + need > cap)
                cap *= 2;
            char *nb = realloc(out, cap);
            if (!nb) {
                free(out);
                out = NULL;
                break;
            }
            out = nb;
        }
        len += sprintf(out + len, "%s\t%s\t%llu\t%lld\t%d\n", e->hash, e->mime,
                       (unsigned long long)e->size, (long long)e->time,
                       e->pinned);
    }
    if (out)
        out[len] = '\0';
    pthread_mutex_unlock(&s->lock);
    return out;
}

void clip_store_clear(ClipStore *s, int keep_pinned)
{
    if (!s)
        return;
    pthread_mutex_lock(&s->lock);
    size_t keep = 0;
    for (size_t i = 0; i < s->n; i++) {
        if (keep_pinned && s->entries[i].pinned) {
            if (keep != i)
                s->entries[keep] = s->entries[i];
            keep++;
            continue;
        }
        char *path = join(s->blobdir, s->entries[i].hash);
        if (path) {
            unlink(path);
            free(path);
        }
        entry_free(&s->entries[i]);
    }
    s->n = keep;
    save_index(s);
    pthread_mutex_unlock(&s->lock);
}

int clip_store_expire(ClipStore *s, int64_t unpinned_ttl_sec,
                      int64_t pinned_ttl_sec)
{
    if (!s || (unpinned_ttl_sec <= 0 && pinned_ttl_sec <= 0))
        return 0;
    int64_t now = (int64_t)time(NULL);
    pthread_mutex_lock(&s->lock);
    size_t keep = 0;
    int removed = 0;
    for (size_t i = 0; i < s->n; i++) {
        ClipEntry *e = &s->entries[i];
        int64_t ttl = e->pinned ? pinned_ttl_sec : unpinned_ttl_sec;
        int expired = (ttl > 0 && e->time > 0 && (now - e->time) > ttl);
        if (!expired) {
            if (keep != i)
                s->entries[keep] = *e;
            keep++;
            continue;
        }
        char *path = join(s->blobdir, e->hash);
        if (path) {
            unlink(path);
            free(path);
        }
        entry_free(e);
        removed++;
    }
    if (removed > 0) {
        s->n = keep;
        save_index(s);
    }
    pthread_mutex_unlock(&s->lock);
    return removed;
}
