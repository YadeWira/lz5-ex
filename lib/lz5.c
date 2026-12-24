/*
   LZ5 - Fast LZ compression algorithm
   Copyright (C) 2011-2015, Yann Collet.
   Copyright (C) 2015, Przemyslaw Skibinski <inikep@gmail.com>

   BSD 2-Clause License (http://www.opensource.org/licenses/bsd-license.php)

   Redistribution and use in source and binary forms, with or without
   modification, are permitted provided that the following conditions are
   met:

       * Redistributions of source code must retain the above copyright
   notice, this list of conditions and the following disclaimer.
       * Redistributions in binary form must reproduce the above
   copyright notice, this list of conditions and the following disclaimer
   in the documentation and/or other materials provided with the
   distribution.

   THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
   "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
   LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
   A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
   OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
   SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
   LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
   DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
   THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
   (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
   OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

   You can contact the author at :
   - LZ5 source repository : https://github.com/inikep/lz5
   - LZ5 public forum : https://groups.google.com/forum/#!forum/lz5c
*/



/**************************************
*  Includes
**************************************/
#include "lz5common.h"
#include "lz5.h"
#include <stdio.h>


/**************************************
*  Local Constants
**************************************/
#define LZ5_HASHLOG   (LZ5_MEMORY_USAGE-2)
#define HASH_SIZE_U32 (1 << LZ5_HASHLOG)       /* required as macro for static allocation */

static const int LZ5_64Klimit = ((64 KB) + (MFLIMIT-1));
static const U32 LZ5_skipTrigger = 6;  /* Increase this value ==> compression run slower on incompressible data */


/**************************************
*  Local Structures and types
**************************************/
typedef struct {
    U32 hashTable[HASH_SIZE_U32];
    U32 currentOffset;
    U32 initCheck;
    const BYTE* dictionary;
    BYTE* bufferStart;   /* obsolete, used for slideInputBuffer */
    U32 dictSize;
} LZ5_stream_t_internal;

typedef enum { notLimited = 0, limitedOutput = 1 } limitedOutput_directive;
typedef enum { byPtr, byU32, byU16 } tableType_t;

typedef enum { noDict = 0, withPrefix64k, usingExtDict } dict_directive;
typedef enum { noDictIssue = 0, dictSmall } dictIssue_directive;

typedef enum { endOnOutputSize = 0, endOnInputSize = 1 } endCondition_directive;
typedef enum { full = 0, partial = 1 } earlyEnd_directive;


/**************************************
*  Local Utils
**************************************/
int LZ5_versionNumber (void) { return LZ5_VERSION_NUMBER; }
int LZ5_compressBound(int isize)  { return LZ5_COMPRESSBOUND(isize); }
int LZ5_sizeofState(void) { return LZ5_STREAMSIZE; }



/********************************
*  Compression functions
********************************/

static U32 LZ5_hashSequence(U32 sequence, tableType_t const tableType)
{
    if (tableType == byU16)
        return (((sequence) * prime4bytes) >> ((32)-(LZ5_HASHLOG+1)));
    else
        return (((sequence) * prime4bytes) >> ((32)-LZ5_HASHLOG));
}

static U32 LZ5_hashSequence64(size_t sequence, tableType_t const tableType)
{
    const U32 hashLog = (tableType == byU16) ? LZ5_HASHLOG+1 : LZ5_HASHLOG;
    const U32 hashMask = (1<<hashLog) - 1;
    return ((sequence * prime5bytes) >> (40 - hashLog)) & hashMask;
}

static U32 LZ5_hashSequenceT(size_t sequence, tableType_t const tableType)
{
    if (MEM_64bits())
        return LZ5_hashSequence64(sequence, tableType);
    return LZ5_hashSequence((U32)sequence, tableType);
}

static U32 LZ5_hashPosition(const void* p, tableType_t tableType) { return LZ5_hashSequenceT(MEM_read_ARCH(p), tableType); }

static void LZ5_putPositionOnHash(const BYTE* p, U32 h, void* tableBase, tableType_t const tableType, const BYTE* srcBase)
{
    switch (tableType)
    {
    case byPtr: { const BYTE** hashTable = (const BYTE**)tableBase; hashTable[h] = p; return; }
    case byU32: { U32* hashTable = (U32*) tableBase; hashTable[h] = (U32)(p-srcBase); return; }
    case byU16: { U16* hashTable = (U16*) tableBase; hashTable[h] = (U16)(p-srcBase); return; }
    }
}

static void LZ5_putPosition(const BYTE* p, void* tableBase, tableType_t tableType, const BYTE* srcBase)
{
    U32 h = LZ5_hashPosition(p, tableType);
    LZ5_putPositionOnHash(p, h, tableBase, tableType, srcBase);
}

/* byPtr (32-bit builds): an empty entry is NULL and must not be read. The window
 * check does not reject it when the input lies below MAX_DISTANCE (4 MB), which
 * happens on 32-bit Windows. Never true for the index tables, whose empty
 * entries are srcBase. */
#define LZ5_EMPTY_ENTRY(match, tableType)  (((tableType) == byPtr) && ((match) == NULL))

static const BYTE* LZ5_getPositionOnHash(U32 h, void* tableBase, tableType_t tableType, const BYTE* srcBase)
{
    if (tableType == byPtr) { const BYTE** hashTable = (const BYTE**) tableBase; return hashTable[h]; }
    if (tableType == byU32) { U32* hashTable = (U32*) tableBase; return hashTable[h] + srcBase; }
    { U16* hashTable = (U16*) tableBase; return hashTable[h] + srcBase; }   /* default, to ensure a return */
}

static const BYTE* LZ5_getPosition(const BYTE* p, void* tableBase, tableType_t tableType, const BYTE* srcBase)
{
    U32 h = LZ5_hashPosition(p, tableType);
    return LZ5_getPositionOnHash(h, tableBase, tableType, srcBase);
}

FORCE_INLINE int LZ5_compress_generic(
                 void* const ctx,
                 const char* const source,
                 char* const dest,
                 const int inputSize,
                 const int maxOutputSize,
                 const limitedOutput_directive outputLimited,
                 const tableType_t tableType,
                 const dict_directive dict,
                 const dictIssue_directive dictIssue,
                 const U32 acceleration)
{
    LZ5_stream_t_internal* const dictPtr = (LZ5_stream_t_internal*)ctx;

    const BYTE* ip = (const BYTE*) source;
    const BYTE* base;
    const BYTE* lowLimit;
    const BYTE* const lowRefLimit = ip - dictPtr->dictSize;
    const BYTE* const dictionary = dictPtr->dictionary;
    /* dictionary is NULL in the noDict case : adding dictSize (0) to it, and
     * subtracting it from source below, are both undefined behaviour. Both
     * values are only ever read on the usingExtDict path, where dictionary is
     * guaranteed non-NULL by the caller. */
    const BYTE* const dictEnd = (dictionary == NULL) ? NULL : dictionary + dictPtr->dictSize;
    const size_t dictDelta = (dictionary == NULL) ? 0 : (size_t)(dictEnd - (const BYTE*)source);
    const BYTE* anchor = (const BYTE*) source;
    const BYTE* const iend = ip + inputSize;
    const BYTE* const mflimit = iend - MFLIMIT;
    const BYTE* const matchlimit = iend - LASTLITERALS;

    BYTE* op = (BYTE*) dest;
    BYTE* const olimit = op + maxOutputSize;

    U32 forwardH, last_off=1;
    size_t refDelta=0;

    /* Init conditions */
    if ((U32)inputSize > (U32)LZ5_MAX_INPUT_SIZE) return 0;   /* Unsupported input size, too large (or negative) */
    switch(dict)
    {
    case noDict:
    default:
        base = (const BYTE*)source;
        lowLimit = (const BYTE*)source;
        break;
    case withPrefix64k:
        base = (const BYTE*)source - dictPtr->currentOffset;
        lowLimit = (const BYTE*)source - dictPtr->dictSize;
        break;
    case usingExtDict:
        base = (const BYTE*)source - dictPtr->currentOffset;
        lowLimit = (const BYTE*)source;
        break;
    }
    if ((tableType == byU16) && (inputSize>=LZ5_64Klimit)) return 0;   /* Size too large (not within 64K limit) */
    if (inputSize<LZ5_minLength) goto _last_literals;                  /* Input too small, no compression (all literals) */

    /* First Byte */
    LZ5_putPosition(ip, ctx, tableType, base);
    ip++; forwardH = LZ5_hashPosition(ip, tableType);

    /* Main Loop */
    for ( ; ; )
    {
        const BYTE* match;
        BYTE* token;
        {
            /* Same probe sequence as the classic loop (step 1 once, then
             * acceleration for 64 probes, acceleration+1 for 64, ...), but the
             * step is constant inside a chunk and the chunk end is folded into
             * the mflimit test, so the inner loop does no step bookkeeping.
             * The first probe is peeled: on dense data it usually hits. */
            const BYTE* forwardIp = ip;
            U32 h = forwardH;
            size_t step;
            /* Without a dictionary the candidate is always inside the input, so
             * it can be read before its distance is checked: a data mismatch is
             * the common case, and predicting that one is cheaper than
             * predicting the window check first (measured +2-3% at level 0 on
             * Silesia, same output). With a dictionary the order is kept: the
             * candidate may sit outside the current input. byPtr is excluded
             * too: its empty entries are NULL, not source+0 as the index
             * tables' are, so they cannot be read before the window check. */
#define LZ5_PROBE(missAction) {                                               \
                    match = LZ5_getPositionOnHash(h, ctx, tableType, base);   \
                    if (dict==usingExtDict) {                                 \
                        if (match<(const BYTE*)source) { refDelta = dictDelta; lowLimit = dictionary; } \
                        else { refDelta = 0; lowLimit = (const BYTE*)source; } \
                    }                                                         \
                    {   U32 const hNext = LZ5_hashPosition(forwardIp, tableType); \
                        LZ5_putPositionOnHash(ip, h, ctx, tableType, base);   \
                        h = hNext; }                                          \
                    if ((dict==noDict) && (tableType!=byPtr)) {               \
                        if (likely(MEM_read32(match) != MEM_read32(ip))) missAction; \
                        if ((tableType!=byU16) && (match + MAX_DISTANCE < ip)) missAction; \
                    } else {                                                  \
                        if (LZ5_EMPTY_ENTRY(match, tableType)) missAction;    \
                        if ((dictIssue==dictSmall) && (match < lowRefLimit)) missAction; \
                        if ((tableType!=byU16) && (match + MAX_DISTANCE < ip)) missAction; \
                        if (likely(MEM_read32(match+refDelta) != MEM_read32(ip))) missAction; \
                    }                                                         \
                    goto _match_found; }

            ip = forwardIp;
            forwardIp += 1;
            if (unlikely(forwardIp > mflimit)) goto _last_literals;
            do LZ5_PROBE(break) while (0);

            step = acceleration;
            for (;;)
            {
                const BYTE* const chunkEnd = ((size_t)(mflimit - forwardIp) > (step << LZ5_skipTrigger)) ? forwardIp + (step << LZ5_skipTrigger) : mflimit;
                for (;;)
                {
                    ip = forwardIp;
                    forwardIp += step;
                    if (unlikely(forwardIp > chunkEnd)) break;
                    LZ5_PROBE(continue)
                }
                if (forwardIp > mflimit) goto _last_literals;
                forwardIp = ip;                       /* undo: next probe uses the next step */
                step++;
            }
#undef LZ5_PROBE
        }
_match_found:

        /* Catch up */
        /* refDelta is size_t : writing match[refDelta-1] would underflow it to
         * SIZE_MAX when refDelta is 0. Offset the pointer first instead. */
        while ((ip>anchor) && (match+refDelta > lowLimit) && (unlikely(ip[-1]==(match+refDelta)[-1]))) { ip--; match--; }

        {
            /* Encode Literal length */
            unsigned litLength = (unsigned)(ip - anchor);
            token = op++;
            /* litLength>>7 >= litLength/255 : the cheap test passing implies the exact one */
            if ((outputLimited) && (unlikely(op + litLength + (2 + 1 + LASTLITERALS) + (litLength>>7) > olimit))
                                && (op + litLength + (2 + 1 + LASTLITERALS) + (litLength/255) > olimit))
                return 0;   /* Check output limit */

            if (ip-match >= LZ5_SHORT_OFFSET_DISTANCE && ip-match < LZ5_MID_OFFSET_DISTANCE && (U32)(ip-match) != last_off)
            {
                if (litLength>=RUN_MASK)
                {
                    int len = (int)litLength-RUN_MASK;
                    *token=(RUN_MASK<<ML_BITS);
                    for(; len >= 255 ; len-=255) *op++ = 255;
                    *op++ = (BYTE)len;
                }
                else *token = (BYTE)(litLength<<ML_BITS);
            }
            else
            {
                if (litLength>=RUN_MASK2)
                {
                    int len = (int)litLength-RUN_MASK2;
                    *token=(RUN_MASK2<<ML_BITS);
                    for(; len >= 255 ; len-=255) *op++ = 255;
                    *op++ = (BYTE)len;
                }
                else *token = (BYTE)(litLength<<ML_BITS);
            }

            /* Copy Literals */
            MEM_wildCopy(op, anchor, op+litLength);
            op+=litLength;
        }

_next_match:
		{
			/* Encode Offset */
			U32 offset = (U32)(ip-match);
			if (offset == last_off)
			{
				*token+=(3<<ML_RUN_BITS2);
			}
			else
			if (ip-match < LZ5_SHORT_OFFSET_DISTANCE)
			{
				*token+=(BYTE)((4+(offset>>8))<<ML_RUN_BITS2);
				*op++=(BYTE)offset;
			}
			else
			if (ip-match < LZ5_MID_OFFSET_DISTANCE)
			{
				MEM_writeLE16(op, (U16)offset); op+=2;
			}
			else
			{
				*token+=(2<<ML_RUN_BITS2);
				MEM_writeLE24(op, (U32)offset); op+=3;
			}
			last_off = offset;
		}

        /* Encode MatchLength */
        {
            size_t matchLength;

            if ((dict==usingExtDict) && (lowLimit==dictionary))
            {
                const BYTE* limit;
                match += refDelta;
                limit = ip + (dictEnd-match);
                if (limit > matchlimit) limit = matchlimit;
                matchLength = MEM_count(ip+MINMATCH, match+MINMATCH, limit);
                ip += MINMATCH + matchLength;
                if (ip==limit)
                {
                    size_t more = MEM_count(ip, (const BYTE*)source, matchlimit);
                    matchLength += more;
                    ip += more;
                }
            }
            else
            {
                matchLength = MEM_count(ip+MINMATCH, match+MINMATCH, matchlimit);
                ip += MINMATCH + matchLength;
            }

            /* The match length is emitted as a run of 0xFF bytes followed by a
             * final byte. Checking olimit before each write is exact; the
             * historical (matchLength>>8) estimate could underestimate the
             * byte count by up to 5 on very long matches, overflowing dst when
             * the caller sized it exactly. */
            if (matchLength>=ML_MASK)
            {
                *token += ML_MASK;
                matchLength -= ML_MASK;
                /* exactly matchLength/255 + 1 bytes follow : one exact check */
                if ((outputLimited) && (unlikely((size_t)(olimit - op) < matchLength/255 + 1))) return 0;
                for (; matchLength >= 510 ; matchLength-=510) { *op++ = 255; *op++ = 255; }
                if (matchLength >= 255) { matchLength-=255; *op++ = 255; }
                *op++ = (BYTE)matchLength;
            }
            else *token += (BYTE)(matchLength);
        }

        anchor = ip;

        /* Test end of chunk */
        if (ip > mflimit) break;

        /* Fill table */
        LZ5_putPosition(ip-2, ctx, tableType, base);

        /* Test next position */
        match = LZ5_getPosition(ip, ctx, tableType, base);
        if (dict==usingExtDict)
        {
            if (match<(const BYTE*)source)
            {
                refDelta = dictDelta;
                lowLimit = dictionary;
            }
            else
            {
                refDelta = 0;
                lowLimit = (const BYTE*)source;
            }
        }
        LZ5_putPosition(ip, ctx, tableType, base);
        /* The data compare before the window check, as in the probe above:
         * without a dictionary the candidate is inside the input, and the
         * common case is a mismatch. byPtr is excluded there too. */
        if ( ((dict==noDict) && (tableType!=byPtr))
             ? ((MEM_read32(match)==MEM_read32(ip)) && (match+MAX_DISTANCE>=ip))
             : ( !LZ5_EMPTY_ENTRY(match, tableType)
              && ((dictIssue==dictSmall) ? (match>=lowRefLimit) : 1)
              && (match+MAX_DISTANCE>=ip)
              && (MEM_read32(match+refDelta)==MEM_read32(ip)) ) )
        {
            /* this path skips the literal-run check, which is the one that
             * reserves room for the token and offset: check them here (the
             * destSize variant is covered by its oMaxSeq test) */
            if ((outputLimited) && (unlikely(op + 1 + 3 > olimit))) return 0;
            token=op++; *token=0; goto _next_match;
        }

        /* Prepare next loop */
        forwardH = LZ5_hashPosition(++ip, tableType);
    }

_last_literals:
    /* Encode Last Literals */
    {
        const size_t lastRun = (size_t)(iend - anchor);
        if ((outputLimited) && ((op - (BYTE*)dest) + lastRun + 1 + ((lastRun+255-RUN_MASK)/255) > (U32)maxOutputSize))
            return 0;   /* Check output limit */
        if (lastRun >= RUN_MASK)
        {
            size_t accumulator = lastRun - RUN_MASK;
            *op++ = RUN_MASK << ML_BITS;
            for(; accumulator >= 255 ; accumulator-=255) *op++ = 255;
            *op++ = (BYTE) accumulator;
        }
        else
        {
            *op++ = (BYTE)(lastRun<<ML_BITS);
        }
        memcpy(op, anchor, lastRun);
        op += lastRun;
    }

    /* End */
    return (int) (((char*)op)-dest);
}


int LZ5_compress_fast_extState(void* state, const char* source, char* dest, int inputSize, int maxOutputSize, int acceleration)
{
    LZ5_resetStream((LZ5_stream_t*)state);
    if (acceleration < 1) acceleration = ACCELERATION_DEFAULT;

    /* Reject negative sizes explicitly. LZ5_compress_generic() computes
     * iend = ip + inputSize and olimit = op + maxOutputSize, so a negative
     * value would place both limits before the start of the buffer. */
    if (inputSize < 0) return 0;
    if (maxOutputSize < 0) return 0;

    if ((size_t)maxOutputSize >= LZ5_WORST_OUTPUT(inputSize))   /* not LZ5_compressBound: see LZ5_WORST_OUTPUT */
    {
        if (inputSize < LZ5_64Klimit)
            return LZ5_compress_generic(state, source, dest, inputSize, 0, notLimited, byU16,                        noDict, noDictIssue, acceleration);
        else
            return LZ5_compress_generic(state, source, dest, inputSize, 0, notLimited, MEM_64bits() ? byU32 : byPtr, noDict, noDictIssue, acceleration);
    }
    else
    {
        int result;
        if (inputSize < LZ5_64Klimit)
            result = LZ5_compress_generic(state, source, dest, inputSize, maxOutputSize, limitedOutput, byU16,                        noDict, noDictIssue, acceleration);
        else
            result = LZ5_compress_generic(state, source, dest, inputSize, maxOutputSize, limitedOutput, MEM_64bits() ? byU32 : byPtr, noDict, noDictIssue, acceleration);
        /* did not fit, but the caller gave LZ5_compressBound(): store the block
         * as literals, which always fits that (see LZ5_encodeLiteralBlock) */
        if (result == 0 && inputSize > 0 && maxOutputSize >= LZ5_compressBound(inputSize))
            result = LZ5_encodeLiteralBlock(source, inputSize, dest, maxOutputSize);
        return result;
    }
}


int LZ5_compress_fast(const char* source, char* dest, int inputSize, int maxOutputSize, int acceleration)
{
#if (HEAPMODE)
    void* ctxPtr = ALLOCATOR(1, sizeof(LZ5_stream_t));   /* malloc-calloc always properly aligned */
#else
    LZ5_stream_t ctx;
    void* ctxPtr = &ctx;
#endif

    int result = LZ5_compress_fast_extState(ctxPtr, source, dest, inputSize, maxOutputSize, acceleration);

#if (HEAPMODE)
    FREEMEM(ctxPtr);
#endif
    return result;
}


int LZ5_compress_default(const char* source, char* dest, int inputSize, int maxOutputSize)
{
    return LZ5_compress_fast(source, dest, inputSize, maxOutputSize, 1);
}


/* hidden debug function */
/* strangely enough, gcc generates faster code when this function is uncommented, even if unused */
int LZ5_compress_fast_force(const char* source, char* dest, int inputSize, int maxOutputSize, int acceleration)
{
    LZ5_stream_t ctx;

    LZ5_resetStream(&ctx);

    if (inputSize < LZ5_64Klimit)
        return LZ5_compress_generic(&ctx, source, dest, inputSize, maxOutputSize, limitedOutput, byU16,                        noDict, noDictIssue, acceleration);
    else
        return LZ5_compress_generic(&ctx, source, dest, inputSize, maxOutputSize, limitedOutput, MEM_64bits() ? byU32 : byPtr, noDict, noDictIssue, acceleration);
}


/********************************
*  destSize variant
********************************/

static int LZ5_compress_destSize_generic(
                       void* const ctx,
                 const char* const src,
                       char* const dst,
                       int*  const srcSizePtr,
                 const int targetDstSize,
                 const tableType_t tableType)
{
    const BYTE* ip = (const BYTE*) src;
    const BYTE* base = (const BYTE*) src;
    const BYTE* lowLimit = (const BYTE*) src;
    const BYTE* anchor = ip;
    const BYTE* const iend = ip + *srcSizePtr;
    const BYTE* const mflimit = iend - MFLIMIT;
    const BYTE* const matchlimit = iend - LASTLITERALS;

    BYTE* op = (BYTE*) dst;
    BYTE* const oend = op + targetDstSize;
    BYTE* const oMaxLit = op + targetDstSize - 2 /* offset */ - 8 /* because 8+MINMATCH==MFLIMIT */ - 1 /* token */;
    BYTE* const oMaxMatch = op + targetDstSize - (LASTLITERALS + 1 /* token */);
    BYTE* const oMaxSeq = oMaxLit - 1 /* token */;

    U32 forwardH, last_off=1;


    /* Init conditions */
    if (targetDstSize < 1) return 0;                                     /* Impossible to store anything */
    if ((U32)*srcSizePtr > (U32)LZ5_MAX_INPUT_SIZE) return 0;            /* Unsupported input size, too large (or negative) */
    if ((tableType == byU16) && (*srcSizePtr>=LZ5_64Klimit)) return 0;   /* Size too large (not within 64K limit) */
    if (*srcSizePtr<LZ5_minLength) goto _last_literals;                  /* Input too small, no compression (all literals) */

    /* First Byte */
    *srcSizePtr = 0;
    LZ5_putPosition(ip, ctx, tableType, base);
    ip++; forwardH = LZ5_hashPosition(ip, tableType);

    /* Main Loop */
    for ( ; ; )
    {
        const BYTE* match;
        BYTE* token;
        {
            const BYTE* forwardIp = ip;
            unsigned step = 1;
            unsigned searchMatchNb = 1 << LZ5_skipTrigger;

            /* Find a match */
            do {
                U32 h = forwardH;
                ip = forwardIp;
                forwardIp += step;
                step = (searchMatchNb++ >> LZ5_skipTrigger);

                if (unlikely(forwardIp > mflimit))
                    goto _last_literals;

                match = LZ5_getPositionOnHash(h, ctx, tableType, base);
                forwardH = LZ5_hashPosition(forwardIp, tableType);
                LZ5_putPositionOnHash(ip, h, ctx, tableType, base);

            } while ( LZ5_EMPTY_ENTRY(match, tableType)
                || ((tableType==byU16) ? 0 : (match + MAX_DISTANCE < ip))
                || (MEM_read32(match) != MEM_read32(ip)) );
        }

        /* Catch up */
        while ((ip>anchor) && (match > lowLimit) && (unlikely(ip[-1]==match[-1]))) { ip--; match--; }

        {
            /* Encode Literal length */
            unsigned litLength = (unsigned)(ip - anchor);
            token = op++;
            /* (litLength+252)/255 run-length bytes cover both literal fields of LZ5:
             * RUN_MASK2 (3) and RUN_MASK (7). The LZ4-derived +240 assumed a 15 */
            if (op + ((litLength+252)/255) + litLength > oMaxLit)
            {
                /* Not enough space for a last match */
                op--;
                goto _last_literals;
            }

            if ((U32)(ip-match) >= LZ5_SHORT_OFFSET_DISTANCE && (U32)(ip-match) < LZ5_MID_OFFSET_DISTANCE && (U32)(ip-match) != last_off)
            {
                if (litLength>=RUN_MASK)
                {
                    int len = (int)litLength-RUN_MASK;
                    *token=(RUN_MASK<<ML_BITS);
                    for(; len >= 255 ; len-=255) *op++ = 255;
                    *op++ = (BYTE)len;
                }
                else *token = (BYTE)(litLength<<ML_BITS);
            }
            else
            {
                if (litLength>=RUN_MASK2)
                {
                    int len = (int)litLength-RUN_MASK2;
                    *token=(RUN_MASK2<<ML_BITS);
                    for(; len >= 255 ; len-=255) *op++ = 255;
                    *op++ = (BYTE)len;
                }
                else *token = (BYTE)(litLength<<ML_BITS);
            }

            /* Copy Literals */
            MEM_wildCopy(op, anchor, op+litLength);
            op += litLength;
        }

_next_match:
		{
			U32 offset = (U32)(ip-match);
			/* Encode Offset */
			if (offset == last_off)
			{
				*token+=(3<<ML_RUN_BITS2);          
			}
			else
			if (ip-match < LZ5_SHORT_OFFSET_DISTANCE)
			{
				*token+=(BYTE)((4+(offset>>8))<<ML_RUN_BITS2);
				*op++=(BYTE)offset;
			}
			else
			if (ip-match < LZ5_MID_OFFSET_DISTANCE)
			{
				MEM_writeLE16(op, (U16)offset); op+=2;
			}
			else
			{
				*token+=(2<<ML_RUN_BITS2);
				MEM_writeLE24(op, (U32)offset); op+=3;
			}
			last_off = offset;
		}

        /* Encode MatchLength */
        {
            size_t matchLength;

            matchLength = MEM_count(ip+MINMATCH, match+MINMATCH, matchlimit);

            /* ML_MASK is 7 in LZ5 (15 in LZ4, where these constants came from):
             * a length needs (matchLength+248)/255 extra bytes, and with k bytes
             * left the longest encodable one is ML_MASK-1 + k*255 */
            if (op + ((matchLength+248)/255) > oMaxMatch)
            {
                /* Match description too long : reduce it */
                matchLength = (ML_MASK-1) + (size_t)(oMaxMatch-op) * 255;
            }
            ip += MINMATCH + matchLength;

            if (matchLength>=ML_MASK)
            {
                *token += ML_MASK;
                matchLength -= ML_MASK;
                while (matchLength >= 255) { matchLength-=255; *op++ = 255; }
                *op++ = (BYTE)matchLength;
            }
            else *token += (BYTE)(matchLength);
        }

        anchor = ip;

        /* Test end of block */
        if (ip > mflimit) break;
        if (op > oMaxSeq) break;

        /* Fill table */
        LZ5_putPosition(ip-2, ctx, tableType, base);

        /* Test next position */
        match = LZ5_getPosition(ip, ctx, tableType, base);
        LZ5_putPosition(ip, ctx, tableType, base);
        if ( !LZ5_EMPTY_ENTRY(match, tableType)
            && (match+MAX_DISTANCE>=ip)
            && (MEM_read32(match)==MEM_read32(ip)) )
        { token=op++; *token=0; goto _next_match; }

        /* Prepare next loop */
        forwardH = LZ5_hashPosition(++ip, tableType);
    }

_last_literals:
    /* Encode Last Literals */
    {
        size_t lastRunSize = (size_t)(iend - anchor);
        /* the last run uses the RUN_MASK (7) field: (L+248)/255 extra bytes */
        if (op + 1 /* token */ + ((lastRunSize+248)/255) /* litLength */ + lastRunSize /* literals */ > oend)
        {
            /* adapt lastRunSize to fill 'dst' */
            if (op >= oend) return 0;   /* not even room for the token */
            lastRunSize  = (size_t)(oend-op) - 1;
            lastRunSize -= (lastRunSize+248)/255;
        }
        ip = anchor + lastRunSize;

        if (lastRunSize >= RUN_MASK)
        {
            size_t accumulator = lastRunSize - RUN_MASK;
            *op++ = RUN_MASK << ML_BITS;
            for(; accumulator >= 255 ; accumulator-=255) *op++ = 255;
            *op++ = (BYTE) accumulator;
        }
        else
        {
            *op++ = (BYTE)(lastRunSize<<ML_BITS);
        }
        memcpy(op, anchor, lastRunSize);
        op += lastRunSize;
    }

    /* End */
    *srcSizePtr = (int) (((const char*)ip)-src);
    return (int) (((char*)op)-dst);
}


static int LZ5_compress_destSize_extState (void* state, const char* src, char* dst, int* srcSizePtr, int targetDstSize)
{
    LZ5_resetStream((LZ5_stream_t*)state);

    if ((*srcSizePtr) < 0) return 0;
    if (targetDstSize < 0) return 0;

    if ((size_t)targetDstSize >= LZ5_WORST_OUTPUT(*srcSizePtr))   /* compression success is guaranteed */
    {
        return LZ5_compress_fast_extState(state, src, dst, *srcSizePtr, targetDstSize, 1);
    }
    else
    {
        if (*srcSizePtr < LZ5_64Klimit)
            return LZ5_compress_destSize_generic(state, src, dst, srcSizePtr, targetDstSize, byU16);
        else
            return LZ5_compress_destSize_generic(state, src, dst, srcSizePtr, targetDstSize, MEM_64bits() ? byU32 : byPtr);
    }
}


int LZ5_compress_destSize(const char* src, char* dst, int* srcSizePtr, int targetDstSize)
{
#if (HEAPMODE)
    void* ctx = ALLOCATOR(1, sizeof(LZ5_stream_t));   /* malloc-calloc always properly aligned */
#else
    LZ5_stream_t ctxBody;
    void* ctx = &ctxBody;
#endif

    int result = LZ5_compress_destSize_extState(ctx, src, dst, srcSizePtr, targetDstSize);

#if (HEAPMODE)
    FREEMEM(ctx);
#endif
    return result;
}



/********************************
*  Streaming functions
********************************/

LZ5_stream_t* LZ5_createStream(void)
{
    LZ5_stream_t* lz5s = (LZ5_stream_t*)ALLOCATOR(8, LZ5_STREAMSIZE_U64);
    LZ5_STATIC_ASSERT(LZ5_STREAMSIZE >= sizeof(LZ5_stream_t_internal));    /* A compilation error here means LZ5_STREAMSIZE is not large enough */
    LZ5_resetStream(lz5s);
    return lz5s;
}

void LZ5_resetStream (LZ5_stream_t* LZ5_stream)
{
    MEM_INIT(LZ5_stream, 0, sizeof(LZ5_stream_t));
}

int LZ5_freeStream (LZ5_stream_t* LZ5_stream)
{
    FREEMEM(LZ5_stream);
    return (0);
}


#define HASH_UNIT sizeof(size_t)
int LZ5_loadDict (LZ5_stream_t* LZ5_dict, const char* dictionary, int dictSize)
{
    LZ5_stream_t_internal* dict = (LZ5_stream_t_internal*) LZ5_dict;
    const BYTE* p = (const BYTE*)dictionary;
    const BYTE* const dictEnd = p + dictSize;
    const BYTE* base;

    if ((dict->initCheck) || (dict->currentOffset > 1 GB))  /* Uninitialized structure, or reuse overflow */
        LZ5_resetStream(LZ5_dict);

 /*   if (dictSize < (int)HASH_UNIT)
    {
        dict->dictionary = NULL;
        dict->dictSize = 0;
        return 0;
    }*/

    if ((dictEnd - p) > LZ5_DICT_SIZE) p = dictEnd - LZ5_DICT_SIZE;
    dict->currentOffset += LZ5_DICT_SIZE;
    base = p - dict->currentOffset;
    dict->dictionary = p;
    dict->dictSize = (U32)(dictEnd - p);
    dict->currentOffset += dict->dictSize;

    while (p <= dictEnd-HASH_UNIT)
    {
        LZ5_putPosition(p, dict->hashTable, byU32, base);
        p+=3;
    }

    return dict->dictSize;
}


static void LZ5_renormDictT(LZ5_stream_t_internal* LZ5_dict, const BYTE* src)
{
    if ((LZ5_dict->currentOffset > 0x80000000) ||
        ((size_t)LZ5_dict->currentOffset > (size_t)src))   /* address space overflow */
    {
        /* rescale hash table */
        U32 delta = LZ5_dict->currentOffset - LZ5_DICT_SIZE;
        const BYTE* dictEnd = LZ5_dict->dictionary + LZ5_dict->dictSize;
        int i;
        for (i=0; i<HASH_SIZE_U32; i++)
        {
            if (LZ5_dict->hashTable[i] < delta) LZ5_dict->hashTable[i]=0;
            else LZ5_dict->hashTable[i] -= delta;
        }
        LZ5_dict->currentOffset = LZ5_DICT_SIZE;
        if (LZ5_dict->dictSize > LZ5_DICT_SIZE) LZ5_dict->dictSize = LZ5_DICT_SIZE;
        LZ5_dict->dictionary = dictEnd - LZ5_dict->dictSize;
    }
}


int LZ5_compress_fast_continue (LZ5_stream_t* LZ5_stream, const char* source, char* dest, int inputSize, int maxOutputSize, int acceleration)
{
    LZ5_stream_t_internal* streamPtr = (LZ5_stream_t_internal*)LZ5_stream;
    /* dictionary is NULL before the first block, and NULL + 0 is undefined
     * behaviour (UBSan reports it). Every use below compares the same way
     * against NULL as it did against NULL + 0. */
    const BYTE* const dictEnd = (streamPtr->dictionary == NULL) ? NULL : streamPtr->dictionary + streamPtr->dictSize;

    const BYTE* smallest = (const BYTE*) source;
    if (inputSize < 0) return 0;
    if (maxOutputSize < 0) return 0;
    if (streamPtr->initCheck) return 0;   /* Uninitialized structure detected */
    if ((streamPtr->dictSize>0) && (smallest>dictEnd)) smallest = dictEnd;
    LZ5_renormDictT(streamPtr, smallest);
    if (acceleration < 1) acceleration = ACCELERATION_DEFAULT;

    /* Check overlapping input/dictionary space */
    {
        const BYTE* sourceEnd = (const BYTE*) source + inputSize;
        if ((sourceEnd > streamPtr->dictionary) && (sourceEnd < dictEnd))
        {
            streamPtr->dictSize = (U32)(dictEnd - sourceEnd);
            if (streamPtr->dictSize > LZ5_DICT_SIZE) streamPtr->dictSize = LZ5_DICT_SIZE;
            if (streamPtr->dictSize < 4) streamPtr->dictSize = 0;
            streamPtr->dictionary = dictEnd - streamPtr->dictSize;
        }
    }

    /* prefix mode : source data follows dictionary */
    if (dictEnd == (const BYTE*)source)
    {
        int result;
        if ((streamPtr->dictSize < LZ5_DICT_SIZE) && (streamPtr->dictSize < streamPtr->currentOffset))
            result = LZ5_compress_generic(LZ5_stream, source, dest, inputSize, maxOutputSize, limitedOutput, byU32, withPrefix64k, dictSmall, acceleration);
        else
            result = LZ5_compress_generic(LZ5_stream, source, dest, inputSize, maxOutputSize, limitedOutput, byU32, withPrefix64k, noDictIssue, acceleration);
        if (result == 0 && inputSize > 0 && maxOutputSize >= LZ5_compressBound(inputSize))   /* see LZ5_encodeLiteralBlock */
            result = LZ5_encodeLiteralBlock(source, inputSize, dest, maxOutputSize);
        streamPtr->dictSize += (U32)inputSize;
        streamPtr->currentOffset += (U32)inputSize;
        return result;
    }

    /* external dictionary mode */
    {
        int result;
        if ((streamPtr->dictSize < LZ5_DICT_SIZE) && (streamPtr->dictSize < streamPtr->currentOffset))
            result = LZ5_compress_generic(LZ5_stream, source, dest, inputSize, maxOutputSize, limitedOutput, byU32, usingExtDict, dictSmall, acceleration);
        else
            result = LZ5_compress_generic(LZ5_stream, source, dest, inputSize, maxOutputSize, limitedOutput, byU32, usingExtDict, noDictIssue, acceleration);
        if (result == 0 && inputSize > 0 && maxOutputSize >= LZ5_compressBound(inputSize))   /* see LZ5_encodeLiteralBlock */
            result = LZ5_encodeLiteralBlock(source, inputSize, dest, maxOutputSize);
        streamPtr->dictionary = (const BYTE*)source;
        streamPtr->dictSize = (U32)inputSize;
        streamPtr->currentOffset += (U32)inputSize;
        return result;
    }
}


/* Hidden debug function, to force external dictionary mode */
int LZ5_compress_forceExtDict (LZ5_stream_t* LZ5_dict, const char* source, char* dest, int inputSize)
{
    LZ5_stream_t_internal* streamPtr = (LZ5_stream_t_internal*)LZ5_dict;
    int result;
    const BYTE* const dictEnd = (streamPtr->dictionary == NULL) ? NULL : streamPtr->dictionary + streamPtr->dictSize;   /* NULL + 0 is UB */

    const BYTE* smallest = dictEnd;
    if (smallest > (const BYTE*) source) smallest = (const BYTE*) source;
    LZ5_renormDictT((LZ5_stream_t_internal*)LZ5_dict, smallest);

    result = LZ5_compress_generic(LZ5_dict, source, dest, inputSize, 0, notLimited, byU32, usingExtDict, noDictIssue, 1);

    streamPtr->dictionary = (const BYTE*)source;
    streamPtr->dictSize = (U32)inputSize;
    streamPtr->currentOffset += (U32)inputSize;

    return result;
}


int LZ5_saveDict (LZ5_stream_t* LZ5_dict, char* safeBuffer, int dictSize)
{
    LZ5_stream_t_internal* dict = (LZ5_stream_t_internal*) LZ5_dict;
    const BYTE* previousDictEnd;
    if (!dict->dictionary)
        return 0;
    previousDictEnd = dict->dictionary + dict->dictSize;   /* only once it is known not to be NULL */

    if ((U32)dictSize > LZ5_DICT_SIZE) dictSize = LZ5_DICT_SIZE;   /* useless to define a dictionary > LZ5_DICT_SIZE */
    if ((U32)dictSize > dict->dictSize) dictSize = dict->dictSize;

    memmove(safeBuffer, previousDictEnd - dictSize, dictSize);

    dict->dictionary = (const BYTE*)safeBuffer;
    dict->dictSize = (U32)dictSize;

    return dictSize;
}



/*******************************
*  Decompression functions
*******************************/
/*
 * This generic decompression function cover all use cases.
 * It shall be instantiated several times, using different sets of directives
 * Note that it is essential this generic function is really inlined,
 * in order to remove useless branches during compilation optimization.
 */
FORCE_INLINE int LZ5_decompress_generic(
                 const char* const source,
                 char* const dest,
                 int inputSize,
                 int outputSize,         /* If endOnInput==endOnInputSize, this value is the max size of Output Buffer. */

                 int endOnInput,         /* endOnOutputSize, endOnInputSize */
                 int partialDecoding,    /* full, partial */
                 int targetOutputSize,   /* only used if partialDecoding==partial */
                 int dict,               /* noDict, withPrefix64k, usingExtDict */
                 const BYTE* const lowPrefix,  /* == dest if dict == noDict */
                 const BYTE* const dictStart,  /* only if dict==usingExtDict */
                 const size_t dictSize         /* note : = 0 if noDict */
                 )
{
    /* Local Variables */
    const BYTE* ip = (const BYTE*) source;
    const BYTE* const iend = ip + inputSize;

    BYTE* op = (BYTE*) dest;
    BYTE* const oend = op + outputSize;
    BYTE* cpy;
    BYTE* oexit = op + targetOutputSize;
    const BYTE* const lowLimit = lowPrefix - dictSize;
    /* Fast-path limits: far enough from both ends that fixed-size copies are safe.
     * Input: a token, at most 6 literals and at most 3 offset bytes, read as
     * 8 + 4 bytes - 16 ahead covers it. Output: at most 6 literals written as 8,
     * and a match of at most 9 bytes written as 16 - 32 ahead covers it. */
    const BYTE* const iFast = (inputSize  > 16) ? iend - 16 : (const BYTE*)source;
    BYTE* const oFast       = (outputSize > 32) ? oend - 32 : (BYTE*)dest;

    /* dictStart is NULL when there is no dictionary (noDict) : adding 0 to a
     * null pointer is undefined behaviour, even though the result is unused. */
    const BYTE* const dictEnd = (dictStart == NULL) ? NULL : (const BYTE*)dictStart + dictSize;
    const unsigned dec32table[] = {4, 1, 2, 1, 4, 4, 4, 4};
    const int dec64table[] = {0, 0, 0, -1, 0, 1, 2, 3};

    const int safeDecode = (endOnInput==endOnInputSize);
    /* Every safe decode validates the offset, whatever the dictionary size.
     * Upstream skipped the check for a dictionary of LZ5_DICT_SIZE or more,
     * which is redundant when offsets are 16-bit (they can never reach past
     * such a dictionary) but not here: an LZ5 offset is larger, so without the
     * check a match could read before the dictionary, or at offset 0. */
    const int checkOffset = safeDecode;

    size_t last_off = 1;

    /* Special cases */
    if ((partialDecoding) && (oexit> oend-MFLIMIT)) oexit = oend-MFLIMIT;                         /* targetOutputSize too high => decode everything */
    if ((endOnInput) && (unlikely(inputSize<=0))) return -1;   /* no token to read: an empty or negative input is an error */
    if ((endOnInput) && (unlikely(outputSize==0))) return ((inputSize==1) && (*ip==0)) ? 0 : -1;  /* Empty output buffer */
    if ((!endOnInput) && (unlikely(outputSize==0))) return (*ip==0?1:-1);


    /* Main Loop */
    while (1)
    {
        unsigned token;
        size_t length;
        const BYTE* match;
        size_t offset;

        /* get literal length */
        token = *ip++;

        /* Fast path for the common short sequence: literal run that fits its
         * token field (at most 6 bytes), a match length that fits too, offset
         * >= 8 and inside the prefix, and both pointers far from the ends.
         * Literals and match are moved with fixed 8- and 16-byte copies; with
         * offset >= 8 the 8-byte steps respect the overlap. Anything else falls
         * into the general code below, with all of its checks. */
        if ((endOnInput) && (!partialDecoding) && likely(ip < iFast) && likely(op < oFast))
        {
            const unsigned lmask = (token >> 6) ? RUN_MASK2 : RUN_MASK;
            const size_t ll = (token >> ML_BITS) & lmask;
            if (likely(ll != lmask))
            {
                MEM_copy8(op, ip);
                op += ll; ip += ll;
                if (token >> 7) { offset = *ip + (((token>>ML_RUN_BITS2)&3)<<8); ip++; }
                else {
                    const unsigned c2 = (token >> 5) & 3;
                    const unsigned adv = 2u + (c2 == 2) - 2u * (c2 == 3);
                    offset = MEM_readLE32(ip) & ((1u << (8*adv)) - 1u);
                    ip += adv;
                    if (c2 == 3) offset = last_off;
                }
                last_off = offset;
                /* compare distances, not pointers: see the general path below */
                if ((checkOffset) && (unlikely(offset == 0 || offset > (size_t)(op - lowLimit)))) goto _output_error;   /* offset 0 is invalid: lz5_Block_format.md */   /* Error : offset outside buffers */
                match = op - offset;
                if (likely(offset >= 8) && likely((token & ML_MASK) != ML_MASK) && ((dict!=usingExtDict) || (match >= lowPrefix)))
                {
                    MEM_copy8(op, match);
                    MEM_copy8(op+8, match+8);
                    op += (token & ML_MASK) + MINMATCH;
                    continue;
                }
                length = token & ML_MASK;
                goto _have_matchlength;
            }
        }

        if (token>>6)
        {
            if ((length=(token>>ML_BITS)&RUN_MASK2) == RUN_MASK2)
            {
                unsigned s;
                /* the loop condition guards every byte but the first */
                if ((endOnInput) && unlikely(ip >= iend)) goto _output_error;
                do
                {
                    s = *ip++;
                    length += s;
                }
                while (likely((endOnInput)?ip<iend-RUN_MASK2:1) && (s==255));
                if ((safeDecode) && unlikely((size_t)(op+length)<(size_t)(op))) goto _output_error;   /* overflow detection */
                if ((safeDecode) && unlikely((size_t)(ip+length)<(size_t)(ip))) goto _output_error;   /* overflow detection */
            }
        }
        else
        {
            if ((length=(token>>ML_BITS)&RUN_MASK) == RUN_MASK)
            {
                unsigned s;
                /* the loop condition guards every byte but the first */
                if ((endOnInput) && unlikely(ip >= iend)) goto _output_error;
                do
                {
                    s = *ip++;
                    length += s;
                }
                while (likely((endOnInput)?ip<iend-RUN_MASK:1) && (s==255));
                if ((safeDecode) && unlikely((size_t)(op+length)<(size_t)(op))) goto _output_error;   /* overflow detection */
                if ((safeDecode) && unlikely((size_t)(ip+length)<(size_t)(ip))) goto _output_error;   /* overflow detection */
            }
        }

        /* copy literals */
        cpy = op+length;
        /* MEM_wildCopy moves 8 bytes at a time, so it reads up to 7 bytes past the
         * literals (8 when there are none). The end-of-block test used to leave only
         * 1+LASTLITERALS input bytes after them, so near the end of the input the
         * wide copy read past it - by up to 2 bytes, on valid streams too (a
         * literal-free repeat-offset sequence right before the final 6-byte tail).
         * The test now reserves WILDCOPYLENGTH bytes, which keeps a single compare
         * on the hot path; inside it, literals that are not the last ones of the
         * block get an exact copy and decoding carries on. */
        if (((endOnInput) && ((cpy>(partialDecoding?oexit:oend-WILDCOPYLENGTH)) || (ip+length>iend-WILDCOPYLENGTH)) )
            || ((!endOnInput) && (cpy>oend-WILDCOPYLENGTH)))
        {
            if (likely((endOnInput) && (cpy <= (partialDecoding?oexit:oend-WILDCOPYLENGTH)) && (ip+length <= iend-(0+1+LASTLITERALS))))
            {
                while (op < cpy) *op++ = *ip++;   /* close to the input end, but not the last literals */
            }
            else
            {
                if (partialDecoding)
                {
                    if (cpy > oend) goto _output_error;                           /* Error : write attempt beyond end of output buffer */
                    if ((endOnInput) && (ip+length > iend)) goto _output_error;   /* Error : read attempt beyond end of input buffer */
                }
                else
                {
                    if ((!endOnInput) && (cpy != oend)) goto _output_error;       /* Error : block decoding must stop exactly there */
                    if ((endOnInput) && ((ip+length != iend) || (cpy > oend))) goto _output_error;   /* Error : input must be consumed */
                }
                memcpy(op, ip, length);
                ip += length;
                op += length;
                break;     /* Necessarily EOF, due to parsing restrictions */
            }
        }
        else
        {
            MEM_wildCopy(op, ip, cpy);
            ip += length; op = cpy;
        }

        /* get offset */
#if 0
        switch (token>>6)
        {
            default: offset = *ip + (((token>>ML_RUN_BITS2)&3)<<8); ip++; break;
            case 0: offset = MEM_readLE16(ip); ip+=2; break;
            case 1:
                if ((token>>5) == 3)
                    offset = last_off;
                else // (token>>ML_RUN_BITS2) == 2
                {    offset = MEM_readLE24(ip); ip+=3; }
                break;
        }
#else
        if (token >> 7)
        {
            /* 10-bit offset: the most common class on the fast levels and well
             * predicted, so it keeps a branch - an indexed table load here only
             * adds latency to the input pointer. */
            offset = *ip + (((token>>ML_RUN_BITS2)&3)<<8); ip++;
        }
        else
        {
            /* 16-bit, 24-bit and last-offset: branch-free. One 32-bit load covers
             * the widest offset, and the number of bytes consumed (2, 3 or 0) is
             * computed rather than looked up. The literal-copy check above leaves
             * at least 1+LASTLITERALS input bytes, so reading 4 at ip is in bounds. */
            const unsigned c2 = (token >> 5) & 3;
            const unsigned adv = 2u + (c2 == 2) - 2u * (c2 == 3);
            offset = MEM_readLE32(ip) & ((1u << (8*adv)) - 1u);
            ip += adv;
            if (c2 == 3) offset = last_off;
        }
#endif

        last_off = offset;
        /* Compare distances, not pointers. op - offset for an offset larger than
         * the output so far is outside the buffer and, when the buffer sits at a
         * low address (32-bit systems; qemu-user on ARM64 showed it), wraps around
         * to a huge pointer that passed the old "match < lowLimit" test - the
         * decoder then copied from a wild address. Inherited from LZ5 1.5.0. */
        if ((checkOffset) && (unlikely(offset == 0 || offset > (size_t)(op - lowLimit)))) goto _output_error;   /* offset 0 is invalid: lz5_Block_format.md */   /* Error : offset outside buffers */
        match = op - offset;

        /* get matchlength */
        length = token & ML_MASK;
_have_matchlength:
        if (length == ML_MASK)
        {
            unsigned s;
            do
            {
                if ((endOnInput) && (ip > iend-LASTLITERALS)) goto _output_error;
                s = *ip++;
                length += s;
            } while (s==255);
            if ((safeDecode) && unlikely((size_t)(op+length)<(size_t)op)) goto _output_error;   /* overflow detection */
        }
        length += MINMATCH;

        /* check external dictionary */
        if ((dict==usingExtDict) && (match < lowPrefix))
        {
            if (unlikely(op+length > oend-LASTLITERALS)) goto _output_error;   /* doesn't respect parsing restriction */

            if (length <= (size_t)(lowPrefix-match))
            {
                /* match can be copied as a single segment from external dictionary */
                match = dictEnd - (lowPrefix-match);
                memmove(op, match, length); op += length;
            }
            else
            {
                /* match encompass external dictionary and current block */
                size_t copySize = (size_t)(lowPrefix-match);
                memcpy(op, dictEnd - copySize, copySize);
                op += copySize;
                copySize = length - copySize;
                if (copySize > (size_t)(op-lowPrefix))   /* overlap copy */
                {
                    BYTE* const endOfMatch = op + copySize;
                    const BYTE* copyFrom = lowPrefix;
                    while (op < endOfMatch) *op++ = *copyFrom++;
                }
                else
                {
                    memcpy(op, lowPrefix, copySize);
                    op += copySize;
                }
            }
            continue;
        }

        /* copy match within block */
        cpy = op + length;
        if (unlikely(offset<8))
        {
            const int dec64 = dec64table[offset];
            op[0] = match[0];
            op[1] = match[1];
            op[2] = match[2];
            op[3] = match[3];
            match += dec32table[offset];
            memcpy(op+4, match, 4);
            match -= dec64;
        } else { MEM_copy8(op, match); match+=8; }
        op += 8;

        if (unlikely(cpy>oend-(16-MINMATCH)))
        {
            BYTE* const oCopyLimit = oend-(WILDCOPYLENGTH-1);
            if (cpy > oend-LASTLITERALS) goto _output_error;    /* Error : last LASTLITERALS bytes must be literals (uncompressed) */
            if (op < oCopyLimit)
            {
                MEM_wildCopy(op, match, oCopyLimit);
                match += oCopyLimit - op;
                op = oCopyLimit;
            }
            while (op<cpy) *op++ = *match++;
        }
        else
            MEM_wildCopy(op, match, cpy);
        op=cpy;   /* correction */
    }

    /* end of decoding */
    if (endOnInput)
       return (int) (((char*)op)-dest);     /* Nb of output bytes decoded */
    else
       return (int) (((const char*)ip)-source);   /* Nb of input bytes read */

    /* Overflow error detected */
_output_error:
    return (int) (-(((const char*)ip)-source))-1;
}


int LZ5_decompress_safe(const char* source, char* dest, int compressedSize, int maxDecompressedSize)
{
    if (compressedSize < 0) return -1;
    if (maxDecompressedSize < 0) return -1;
    return LZ5_decompress_generic(source, dest, compressedSize, maxDecompressedSize, endOnInputSize, full, 0, noDict, (BYTE*)dest, NULL, 0);
}

int LZ5_decompress_safe_partial(const char* source, char* dest, int compressedSize, int targetOutputSize, int maxDecompressedSize)
{
    if (compressedSize < 0) return -1;
    if (targetOutputSize < 0) return -1;
    if (maxDecompressedSize < 0) return -1;
    return LZ5_decompress_generic(source, dest, compressedSize, maxDecompressedSize, endOnInputSize, partial, targetOutputSize, noDict, (BYTE*)dest, NULL, 0);
}

int LZ5_decompress_fast(const char* source, char* dest, int originalSize)
{
    return LZ5_decompress_generic(source, dest, 0, originalSize, endOnOutputSize, full, 0, withPrefix64k, (BYTE*)(dest - LZ5_DICT_SIZE), NULL, LZ5_DICT_SIZE);
}


/* streaming decompression functions */

typedef struct
{
    const BYTE* externalDict;
    size_t extDictSize;
    const BYTE* prefixEnd;
    size_t prefixSize;
} LZ5_streamDecode_t_internal;

/*
 * If you prefer dynamic allocation methods,
 * LZ5_createStreamDecode()
 * provides a pointer (void*) towards an initialized LZ5_streamDecode_t structure.
 */
LZ5_streamDecode_t* LZ5_createStreamDecode(void)
{
    LZ5_streamDecode_t* lz5s = (LZ5_streamDecode_t*) ALLOCATOR(1, sizeof(LZ5_streamDecode_t));
    return lz5s;
}

int LZ5_freeStreamDecode (LZ5_streamDecode_t* LZ5_stream)
{
    FREEMEM(LZ5_stream);
    return 0;
}

/*
 * LZ5_setStreamDecode
 * Use this function to instruct where to find the dictionary
 * This function is not necessary if previous data is still available where it was decoded.
 * Loading a size of 0 is allowed (same effect as no dictionary).
 * Return : 1 if OK, 0 if error
 */
int LZ5_setStreamDecode (LZ5_streamDecode_t* LZ5_streamDecode, const char* dictionary, int dictSize)
{
    LZ5_streamDecode_t_internal* lz5sd = (LZ5_streamDecode_t_internal*) LZ5_streamDecode;
    lz5sd->prefixSize = (size_t) dictSize;
    /* (NULL, 0) is the usual way to reset a decoder, and NULL + 0 is UB */
    lz5sd->prefixEnd = (dictionary == NULL) ? NULL : (const BYTE*) dictionary + dictSize;
    lz5sd->externalDict = NULL;
    lz5sd->extDictSize  = 0;
    return 1;
}

/*
*_continue() :
    These decoding functions allow decompression of multiple blocks in "streaming" mode.
    Previously decoded blocks must still be available at the memory position where they were decoded.
    If it's not possible, save the relevant part of decoded data into a safe buffer,
    and indicate where it stands using LZ5_setStreamDecode()
*/
int LZ5_decompress_safe_continue (LZ5_streamDecode_t* LZ5_streamDecode, const char* source, char* dest, int compressedSize, int maxOutputSize)
{
    LZ5_streamDecode_t_internal* lz5sd = (LZ5_streamDecode_t_internal*) LZ5_streamDecode;
    int result;

    if (compressedSize < 0) return -1;
    if (maxOutputSize < 0) return -1;

    if (lz5sd->prefixEnd == (BYTE*)dest)
    {
        result = LZ5_decompress_generic(source, dest, compressedSize, maxOutputSize,
                                        endOnInputSize, full, 0,
                                        usingExtDict, lz5sd->prefixEnd - lz5sd->prefixSize, lz5sd->externalDict, lz5sd->extDictSize);
        if (result <= 0) return result;
        lz5sd->prefixSize += result;
        lz5sd->prefixEnd  += result;
    }
    else
    {
        lz5sd->extDictSize = lz5sd->prefixSize;
        /* prefixEnd is NULL on the first block of a fresh decoder (size 0), and
         * NULL - 0 is UB; the decoder accepts a NULL dictionary of size 0 */
        lz5sd->externalDict = (lz5sd->prefixEnd == NULL) ? NULL : lz5sd->prefixEnd - lz5sd->extDictSize;
        result = LZ5_decompress_generic(source, dest, compressedSize, maxOutputSize,
                                        endOnInputSize, full, 0,
                                        usingExtDict, (BYTE*)dest, lz5sd->externalDict, lz5sd->extDictSize);
        if (result <= 0) return result;
        lz5sd->prefixSize = result;
        lz5sd->prefixEnd  = (BYTE*)dest + result;
    }

    return result;
}

int LZ5_decompress_fast_continue (LZ5_streamDecode_t* LZ5_streamDecode, const char* source, char* dest, int originalSize)
{
    LZ5_streamDecode_t_internal* lz5sd = (LZ5_streamDecode_t_internal*) LZ5_streamDecode;
    int result;

    if (lz5sd->prefixEnd == (BYTE*)dest)
    {
        result = LZ5_decompress_generic(source, dest, 0, originalSize,
                                        endOnOutputSize, full, 0,
                                        usingExtDict, lz5sd->prefixEnd - lz5sd->prefixSize, lz5sd->externalDict, lz5sd->extDictSize);
        if (result <= 0) return result;
        lz5sd->prefixSize += originalSize;
        lz5sd->prefixEnd  += originalSize;
    }
    else
    {
        lz5sd->extDictSize = lz5sd->prefixSize;
        lz5sd->externalDict = (BYTE*)dest - lz5sd->extDictSize;
        result = LZ5_decompress_generic(source, dest, 0, originalSize,
                                        endOnOutputSize, full, 0,
                                        usingExtDict, (BYTE*)dest, lz5sd->externalDict, lz5sd->extDictSize);
        if (result <= 0) return result;
        lz5sd->prefixSize = originalSize;
        lz5sd->prefixEnd  = (BYTE*)dest + originalSize;
    }

    return result;
}


/*
Advanced decoding functions :
*_usingDict() :
    These decoding functions work the same as "_continue" ones,
    the dictionary must be explicitly provided within parameters
*/

FORCE_INLINE int LZ5_decompress_usingDict_generic(const char* source, char* dest, int compressedSize, int maxOutputSize, int safe, const char* dictStart, int dictSize)
{
    if (dictSize==0)
        return LZ5_decompress_generic(source, dest, compressedSize, maxOutputSize, safe, full, 0, noDict, (BYTE*)dest, NULL, 0);
    if (dictStart+dictSize == dest)
    {
        if (dictSize >= (int)(LZ5_DICT_SIZE - 1))
            return LZ5_decompress_generic(source, dest, compressedSize, maxOutputSize, safe, full, 0, withPrefix64k, (BYTE*)dest-LZ5_DICT_SIZE, NULL, 0);
        return LZ5_decompress_generic(source, dest, compressedSize, maxOutputSize, safe, full, 0, noDict, (BYTE*)dest-dictSize, NULL, 0);
    }
    return LZ5_decompress_generic(source, dest, compressedSize, maxOutputSize, safe, full, 0, usingExtDict, (BYTE*)dest, (const BYTE*)dictStart, dictSize);
}

int LZ5_decompress_safe_usingDict(const char* source, char* dest, int compressedSize, int maxOutputSize, const char* dictStart, int dictSize)
{
    return LZ5_decompress_usingDict_generic(source, dest, compressedSize, maxOutputSize, 1, dictStart, dictSize);
}

int LZ5_decompress_fast_usingDict(const char* source, char* dest, int originalSize, const char* dictStart, int dictSize)
{
    return LZ5_decompress_usingDict_generic(source, dest, 0, originalSize, 0, dictStart, dictSize);
}

/* debug function */
int LZ5_decompress_safe_forceExtDict(const char* source, char* dest, int compressedSize, int maxOutputSize, const char* dictStart, int dictSize)
{
    return LZ5_decompress_generic(source, dest, compressedSize, maxOutputSize, endOnInputSize, full, 0, usingExtDict, (BYTE*)dest, (const BYTE*)dictStart, dictSize);
}


/***************************************************
*  Obsolete Functions
***************************************************/
/* obsolete compression functions */
int LZ5_compress_limitedOutput(const char* source, char* dest, int inputSize, int maxOutputSize) { return LZ5_compress_default(source, dest, inputSize, maxOutputSize); }
int LZ5_compress(const char* source, char* dest, int inputSize) { return LZ5_compress_default(source, dest, inputSize, LZ5_compressBound(inputSize)); }
int LZ5_compress_limitedOutput_withState (void* state, const char* src, char* dst, int srcSize, int dstSize) { return LZ5_compress_fast_extState(state, src, dst, srcSize, dstSize, 1); }
int LZ5_compress_withState (void* state, const char* src, char* dst, int srcSize) { return LZ5_compress_fast_extState(state, src, dst, srcSize, LZ5_compressBound(srcSize), 1); }
int LZ5_compress_limitedOutput_continue (LZ5_stream_t* LZ5_stream, const char* src, char* dst, int srcSize, int maxDstSize) { return LZ5_compress_fast_continue(LZ5_stream, src, dst, srcSize, maxDstSize, 1); }
int LZ5_compress_continue (LZ5_stream_t* LZ5_stream, const char* source, char* dest, int inputSize) { return LZ5_compress_fast_continue(LZ5_stream, source, dest, inputSize, LZ5_compressBound(inputSize), 1); }

/*
These function names are deprecated and should no longer be used.
They are only provided here for compatibility with older user programs.
- LZ5_uncompress is totally equivalent to LZ5_decompress_fast
- LZ5_uncompress_unknownOutputSize is totally equivalent to LZ5_decompress_safe
*/
int LZ5_uncompress (const char* source, char* dest, int outputSize) { return LZ5_decompress_fast(source, dest, outputSize); }
int LZ5_uncompress_unknownOutputSize (const char* source, char* dest, int isize, int maxOutputSize) { return LZ5_decompress_safe(source, dest, isize, maxOutputSize); }


/* Obsolete Streaming functions */

int LZ5_sizeofStreamState(void) { return LZ5_STREAMSIZE; }

static void LZ5_init(LZ5_stream_t_internal* lz5ds, BYTE* base)
{
    MEM_INIT(lz5ds, 0, LZ5_STREAMSIZE);
    lz5ds->bufferStart = base;
}

int LZ5_resetStreamState(void* state, char* inputBuffer)
{
    if ((((size_t)state) & 3) != 0) return 1;   /* Error : pointer is not aligned on 4-bytes boundary */
    LZ5_init((LZ5_stream_t_internal*)state, (BYTE*)inputBuffer);
    return 0;
}

void* LZ5_create (char* inputBuffer)
{
    void* lz5ds = ALLOCATOR(8, LZ5_STREAMSIZE_U64);
    LZ5_init ((LZ5_stream_t_internal*)lz5ds, (BYTE*)inputBuffer);
    return lz5ds;
}

char* LZ5_slideInputBuffer (void* LZ5_Data)
{
    LZ5_stream_t_internal* ctx = (LZ5_stream_t_internal*)LZ5_Data;
    int dictSize = LZ5_saveDict((LZ5_stream_t*)LZ5_Data, (char*)ctx->bufferStart, LZ5_DICT_SIZE);
    return (char*)(ctx->bufferStart + dictSize);
}

/* Obsolete streaming decompression functions */

int LZ5_decompress_safe_withPrefix64k(const char* source, char* dest, int compressedSize, int maxOutputSize)
{
    return LZ5_decompress_generic(source, dest, compressedSize, maxOutputSize, endOnInputSize, full, 0, withPrefix64k, (BYTE*)dest - LZ5_DICT_SIZE, NULL, LZ5_DICT_SIZE);
}

int LZ5_decompress_fast_withPrefix64k(const char* source, char* dest, int originalSize)
{
    return LZ5_decompress_generic(source, dest, 0, originalSize, endOnOutputSize, full, 0, withPrefix64k, (BYTE*)dest - LZ5_DICT_SIZE, NULL, LZ5_DICT_SIZE);
}
