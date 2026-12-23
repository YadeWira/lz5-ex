/*
 * Decoder offset validation with external dictionaries, and two frame-library
 * edge cases.
 *
 * Upstream disabled the offset check of the safe decoder when the dictionary
 * was LZ5_DICT_SIZE or larger (with 16-bit offsets it can never be violated).
 * An LZ5 offset is larger, so with such a dictionary a block could name
 * offset 0, or an offset reaching before the dictionary, and the decoder
 * copied from there. Every safe decode now validates the offset; a match that
 * points into a dictionary of any size still decodes.
 *
 * LZ5F_compressEnd() used to flush the buffered block before noticing that the
 * destination was too small: the call failed, the block was gone, and a retry
 * with a larger buffer lost it. LZ5F_compressUpdate() with a NULL source of
 * size 0 must be accepted after buffered data.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lz5.h"
#include "lz5frame.h"

static int fails = 0;
#define CHECK(cond, ...) do { if (!(cond)) { fails++; printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void test_offsets(void)
{
    /* token 0x00: no literals, a 3-byte match, 16-bit offset 0; then 5 last literals */
    static const unsigned char off0[] = { 0x00, 0x00, 0x00, 0x28, 'h', 'e', 'l', 'l', 'o' };
    /* token 0x40: no literals, a 3-byte match, 24-bit offset 0xFFFFFF; then 5 last literals */
    static const unsigned char far[]  = { 0x40, 0xFF, 0xFF, 0xFF, 0x28, 'h', 'e', 'l', 'l', 'o' };
    const size_t dictSize = (size_t)1 << 22;   /* LZ5_DICT_SIZE, defined in the private lz5common.h */
    unsigned char* dict = (unsigned char*)malloc(dictSize);
    char out[64];
    int r;

    if (dict == NULL) { printf("FAIL: no memory for the dictionary\n"); fails++; return; }
    memset(dict, 'A', dictSize);
    memcpy(dict + dictSize - 4, "6789", 4);   /* what a match at the last dictionary byte copies */

    /* offset 0, with and without a dictionary */
    r = LZ5_decompress_safe((const char*)off0, out, (int)sizeof(off0), (int)sizeof(out));
    CHECK(r < 0, "offset 0 accepted without a dictionary (r=%d)", r);
    r = LZ5_decompress_safe_usingDict((const char*)off0, out, (int)sizeof(off0), (int)sizeof(out), (const char*)dict, (int)dictSize);
    CHECK(r < 0, "offset 0 accepted with a %u-byte dictionary (r=%d)", (unsigned)dictSize, r);
    r = LZ5_decompress_safe_usingDict((const char*)off0, out, (int)sizeof(off0), (int)sizeof(out), (const char*)dict, 10);
    CHECK(r < 0, "offset 0 accepted with a small dictionary (r=%d)", r);

    /* an offset reaching before the dictionary: must not read there */
    r = LZ5_decompress_safe_usingDict((const char*)far, out, (int)sizeof(far), (int)sizeof(out), (const char*)dict, (int)dictSize);
    CHECK(r < 0, "offset 0xFFFFFF accepted with a %u-byte dictionary (r=%d)", (unsigned)dictSize, r);

    /* a match that points into the dictionary still decodes, at any dictionary size:
     * token 0x51: 2 literals, a 4-byte match, 24-bit offset; then a token with 6 literals
     * that end exactly at the end of the input (the last literals).
     * The distance from the output to a dictionary byte does not depend on the dictionary
     * size: 6 reaches the last four bytes, and the largest distance the check allows
     * (2 + dictSize, the first dictionary byte) is accepted too. */
    {   static const char smallDict[] = "0123456789";
        static const struct { int big; unsigned offset; char const* expect; } cases[] = {
            { 0, 6u,                        "xy6789......" },   /* the last four bytes of a 10-byte dictionary */
            { 1, 6u,                        "xy6789......" },   /* the same, with a 4 MB dictionary */
            { 1, 2u + (unsigned)dictSize,   "xyAAAA......" },   /* the first bytes: the largest valid offset */
        };
        int i;
        for (i = 0; i < 3; i++) {
            int const ds = cases[i].big ? (int)dictSize : 10;
            char const* const d = cases[i].big ? (const char*)dict : smallDict;
            unsigned const offset = cases[i].offset;
            unsigned char block[13];
            block[0] = 0x51; block[1] = 'x'; block[2] = 'y';
            block[3] = (unsigned char)(offset & 0xFF);
            block[4] = (unsigned char)((offset >> 8) & 0xFF);
            block[5] = (unsigned char)((offset >> 16) & 0xFF);
            block[6] = 6 << 3;   /* 6 last literals */
            memset(block + 7, '.', 6);
            memset(out, 0, sizeof(out));
            r = LZ5_decompress_safe_usingDict((const char*)block, out, (int)sizeof(block), (int)sizeof(out), d, ds);
            CHECK(r == 12 && memcmp(out, cases[i].expect, 12) == 0, "offset %u into a %d-byte dictionary decoded %d bytes \"%.*s\"",
                  offset, ds, r, (r > 0 && r < (int)sizeof(out)) ? r : 0, out);
        }
    }

    /* an ordinary block still decodes with a large dictionary */
    {   char src[4096], cmp[8192], dec[4096];
        int i, c, d;
        for (i = 0; i < (int)sizeof(src); i++) src[i] = "abcdefghij"[i % 10];
        c = LZ5_compress_default(src, cmp, (int)sizeof(src), (int)sizeof(cmp));
        CHECK(c > 0, "compress_default failed (%d)", c);
        d = LZ5_decompress_safe_usingDict(cmp, dec, c, (int)sizeof(dec), (const char*)dict, (int)dictSize);
        CHECK(d == (int)sizeof(src) && memcmp(dec, src, sizeof(src)) == 0, "a normal block with a large dictionary decoded %d bytes", d);
    }
    free(dict);
}

static void test_frame_edges(void)
{
    LZ5F_compressionContext_t ctx = NULL;
    LZ5F_decompressionContext_t dctx = NULL;
    LZ5F_preferences_t prefs;
    unsigned char dst[70000];   /* a full 64 KB block: what the bound asks for without autoFlush */
    char src[10] = { '0', '1', '2', '3', '4', '5', '6', '7', '8', '9' };
    char out[64];
    size_t h, u, z, e1, e2, total;

    memset(&prefs, 0, sizeof(prefs));
    prefs.frameInfo.blockSizeID = LZ5F_max64KB;
    prefs.frameInfo.contentChecksumFlag = LZ5F_contentChecksumEnabled;
    prefs.autoFlush = 0;
    CHECK(!LZ5F_isError(LZ5F_createCompressionContext(&ctx, LZ5F_VERSION)), "createCompressionContext");
    h = LZ5F_compressBegin(ctx, dst, sizeof(dst), &prefs);
    CHECK(!LZ5F_isError(h), "compressBegin");
    u = LZ5F_compressUpdate(ctx, dst + h, sizeof(dst) - h, src, sizeof(src), NULL);
    CHECK(!LZ5F_isError(u), "compressUpdate");
    /* a zero-size update with no source, after buffered data */
    z = LZ5F_compressUpdate(ctx, dst + h + u, sizeof(dst) - h - u, NULL, 0, NULL);
    CHECK(!LZ5F_isError(z), "compressUpdate(NULL, 0) after buffered data");
    u += z;
    /* too small for the block and the end mark: refused, and the block is still there */
    e1 = LZ5F_compressEnd(ctx, dst + h + u, 20, NULL);
    CHECK(LZ5F_isError(e1) && !strcmp(LZ5F_getErrorName(e1), "ERROR_dstMaxSize_tooSmall"),
          "compressEnd with 20 bytes should fail with dstMaxSize_tooSmall (%s)", LZ5F_getErrorName(e1));
    e2 = LZ5F_compressEnd(ctx, dst + h + u, sizeof(dst) - h - u, NULL);
    CHECK(!LZ5F_isError(e2), "compressEnd retried with room (%zu)", e2);
    total = h + u + e2;

    CHECK(!LZ5F_isError(LZ5F_createDecompressionContext(&dctx, LZ5F_VERSION)), "createDecompressionContext");
    {   size_t pos = 0, outPos = 0, next = 1;
        int ok = 1;
        while (next != 0 && pos < total) {
            size_t inSize = total - pos, outSize = sizeof(out) - outPos;
            next = LZ5F_decompress(dctx, out + outPos, &outSize, dst + pos, &inSize, NULL);
            if (LZ5F_isError(next)) { ok = 0; break; }
            pos += inSize; outPos += outSize;
        }
        CHECK(ok && next == 0 && outPos == sizeof(src) && memcmp(out, src, sizeof(src)) == 0,
              "the retried frame decodes to the source (%zu bytes)", outPos);
    }
    LZ5F_freeCompressionContext(ctx);
    LZ5F_freeDecompressionContext(dctx);
}

static void test_get_frame_info(void)
{
    /* LZ5F_getFrameInfo() decodes the header with no destination. On a frame whose
     * first block is stored, the decoder used to reach the copy stage with NULL
     * pointers. It must return the frame information, and the frame must then
     * decode from where it stopped. */
    LZ5F_compressionContext_t ctx = NULL;
    LZ5F_decompressionContext_t dctx = NULL;
    LZ5F_preferences_t prefs;
    unsigned char src[20000], frame[40000], out[20000];
    unsigned x = 0x2545F491u;
    size_t i, fsize, pos, outPos, next;
    LZ5F_frameInfo_t info;

    for (i = 0; i < sizeof(src); i++) { x ^= x << 13; x ^= x >> 17; x ^= x << 5; src[i] = (unsigned char)x; }
    memset(&prefs, 0, sizeof(prefs));
    prefs.frameInfo.blockSizeID = LZ5F_max64KB;
    prefs.frameInfo.contentChecksumFlag = LZ5F_contentChecksumEnabled;
    prefs.autoFlush = 1;
    CHECK(!LZ5F_isError(LZ5F_createCompressionContext(&ctx, LZ5F_VERSION)), "createCompressionContext");
    fsize = LZ5F_compressFrame(frame, sizeof(frame), src, sizeof(src), &prefs);
    CHECK(!LZ5F_isError(fsize), "compressFrame");
    LZ5F_freeCompressionContext(ctx);
    /* 4 magic + 2 flags + 1 checksum, then the block header: bit 31 marks a stored block */
    CHECK(fsize > 11 && (frame[10] & 0x80), "the first block of random data should be stored");

    CHECK(!LZ5F_isError(LZ5F_createDecompressionContext(&dctx, LZ5F_VERSION)), "createDecompressionContext");
    pos = fsize;
    next = LZ5F_getFrameInfo(dctx, &info, frame, &pos);
    CHECK(!LZ5F_isError(next), "getFrameInfo on a frame with a stored block (%s)", LZ5F_getErrorName(next));
    CHECK(info.blockSizeID == LZ5F_max64KB && info.contentChecksumFlag == LZ5F_contentChecksumEnabled, "frame information");
    outPos = 0;
    while (next != 0 && pos < fsize) {
        size_t inSize = fsize - pos, outSize = sizeof(out) - outPos;
        next = LZ5F_decompress(dctx, out + outPos, &outSize, frame + pos, &inSize, NULL);
        if (LZ5F_isError(next)) break;
        pos += inSize; outPos += outSize;
    }
    CHECK(!LZ5F_isError(next) && next == 0 && outPos == sizeof(src) && memcmp(out, src, sizeof(src)) == 0,
          "the frame decodes after getFrameInfo (%zu bytes)", outPos);
    LZ5F_freeDecompressionContext(dctx);
}

int main(void)
{
    test_offsets();
    test_frame_edges();
    test_get_frame_info();
    if (fails) { printf("dict offsets and frame edges: %d failure(s)\n", fails); return 1; }
    printf("dict offsets and frame edges: OK\n");
    return 0;
}
