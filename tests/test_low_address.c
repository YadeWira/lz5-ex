/*
 * The level 0 compressor keeps pointers in its hash table on 32-bit builds, and
 * an empty entry is NULL. With an input below MAX_DISTANCE (4 MB) the window
 * check does not reject such an entry, and it used to be read: a crash, seen on
 * 32-bit Windows, where buffers often sit that low.
 *
 * Put the input at a low address and compress it through every API that reaches
 * that table. Needs mmap(); elsewhere the test only reports that it was skipped.
 */
#define _DEFAULT_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lz5.h"
#include "lz5frame.h"

#if defined(__unix__) || defined(__APPLE__)
#include <sys/mman.h>

int main(void)
{
    size_t const size = 300 * 1024;
    void* const wanted = (void*)(size_t)0x100000;   /* 1 MB */
    unsigned char* src = (unsigned char*)mmap(wanted, size, PROT_READ | PROT_WRITE,
                                              MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    int const bound = LZ5_compressBound((int)size);
    size_t const frameBound = LZ5F_compressFrameBound(size, NULL);
    char* dst = (char*)malloc(frameBound > (size_t)bound ? frameBound : (size_t)bound);
    char* dec = (char*)malloc(size);
    unsigned x = 2654435761U;
    size_t i, fsize;
    int c, taken;

    if (src == MAP_FAILED || src != wanted) {
        printf("low address: SKIPPED (cannot map at 1 MB)\n");
        return 0;
    }
    if (!dst || !dec) return 1;
    for (i = 0; i < size; i++) {
        x = x * 1664525U + 1013904223U;
        src[i] = (i % 7 == 0) ? (unsigned char)(x >> 24) : (unsigned char)"lz5-ex selftest "[i % 16];
    }

    c = LZ5_compress_default((const char*)src, dst, (int)size, bound);
    if (c <= 0 || LZ5_decompress_safe(dst, dec, c, (int)size) != (int)size || memcmp(src, dec, size)) {
        printf("low address: FAIL compress_default\n");
        return 1;
    }
    taken = (int)size;
    c = LZ5_compress_destSize((const char*)src, dst, &taken, bound / 4);
    if (c <= 0 || LZ5_decompress_safe(dst, dec, c, taken) != taken || memcmp(src, dec, (size_t)taken)) {
        printf("low address: FAIL compress_destSize\n");
        return 1;
    }
    fsize = LZ5F_compressFrame(dst, frameBound, src, size, NULL);
    if (LZ5F_isError(fsize)) {
        printf("low address: FAIL compressFrame\n");
        return 1;
    }
    free(dst);
    free(dec);
    munmap(src, size);
    printf("low address: OK\n");
    return 0;
}
#else
int main(void)
{
    printf("low address: SKIPPED (no mmap)\n");
    return 0;
}
#endif
