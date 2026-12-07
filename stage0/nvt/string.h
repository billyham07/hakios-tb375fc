/* Freestanding shim for the copied NvtProtocol.c; implementations in stage0/touch_probe.c. */
#ifndef TB375FC_STAGE0_STRING_H
#define TB375FC_STAGE0_STRING_H
#include <stddef.h>
void *memcpy(void *d, const void *s, size_t n);
void *memset(void *d, int c, size_t n);
int memcmp(const void *a, const void *b, size_t n);
#endif
