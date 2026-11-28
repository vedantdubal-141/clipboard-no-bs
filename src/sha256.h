#ifndef CLIP_SHA256_H
#define CLIP_SHA256_H

#include <stddef.h>

/* Lowercase hex SHA-256 of data, written to out (65 bytes, NUL included). */
void sha256_hex(const void *data, size_t len, char out[65]);

#endif
