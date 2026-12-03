/*
  LZ5io.c - LZ5 File/Stream Interface
  Copyright (C) Yann Collet 2011-2015

  GPL v2 License

  This program is free software; you can redistribute it and/or modify
  it under the terms of the GNU General Public License as published by
  the Free Software Foundation; either version 2 of the License, or
  (at your option) any later version.

  This program is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
  GNU General Public License for more details.

  You should have received a copy of the GNU General Public License along
  with this program; if not, write to the Free Software Foundation, Inc.,
  51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.

  You can contact the author at :
  - LZ5 source repository : https://github.com/inikep/lz5
  - LZ5 public forum : https://groups.google.com/forum/#!forum/lz5c
*/
/*
  Note : this is stand-alone program.
  It is not part of LZ5 compression library, it is a user code of the LZ5 library.
  - The license of LZ5 library is BSD.
  - The license of xxHash library is BSD.
  - The license of this source file is GPLv2.
*/

/**************************************
*  Compiler Options
**************************************/
#ifdef _MSC_VER    /* Visual Studio */
#  define _CRT_SECURE_NO_WARNINGS
#  define _CRT_SECURE_NO_DEPRECATE     /* VS2005 */
#  pragma warning(disable : 4127)      /* disable: C4127: conditional expression is constant */
#endif

#define _LARGE_FILES           /* Large file support on 32-bits AIX */
#define _FILE_OFFSET_BITS 64   /* Large file support on 32-bits unix */


/******************************
*  OS-specific Includes
******************************/
#if defined(MSDOS) || defined(OS2) || defined(WIN32) || defined(_WIN32)
#  if !defined(_MSC_VER)
#    define _POSIX_SOURCE 1          /* enable %llu with MinGW on Windows */
#  endif
#  include <fcntl.h>   /* _O_BINARY */
#  include <io.h>      /* _setmode, _fileno, _get_osfhandle */
#  include <windows.h> /* DeviceIoControl, HANDLE, FSCTL_SET_SPARSE */
#  define SET_BINARY_MODE(file) { int unused=_setmode(_fileno(file), _O_BINARY); (void)unused; }
#  define SET_SPARSE_FILE_MODE(file) { DWORD dw; DeviceIoControl((HANDLE) _get_osfhandle(_fileno(file)), FSCTL_SET_SPARSE, 0, 0, 0, 0, &dw, 0); }
#else
#  define SET_BINARY_MODE(file)
#  define SET_SPARSE_FILE_MODE(file)
#endif


/*****************************
*  Includes
*****************************/
#include <stdio.h>     /* fprintf, fopen, fread, stdin, stdout, fflush, getchar */
#include <stdlib.h>    /* malloc, free */
#include <string.h>    /* strcmp, strlen */
#include <signal.h>    /* signal, raise */
#include <setjmp.h>    /* setjmp, longjmp */
#include <ctype.h>     /* isalnum */
#include <time.h>      /* clock */
#include <sys/types.h> /* stat64 */
#include <sys/stat.h>  /* stat64 */
#include "lz5io.h"
#include "lz5.h"       /* still required for legacy format */
#include "lz5hc.h"     /* still required for legacy format */
#include "lz5frame.h"

#if defined(_WIN32)
#  include <windows.h>   /* MoveFileExA, GetFileInformationByHandle */
#  include <io.h>        /* _commit, _fileno */
#else
#  include <unistd.h>    /* fsync, close */
#  include <fcntl.h>     /* open */
#  include <dirent.h>    /* --clean-temps */
#endif



#if !defined(S_ISREG)
#  define S_ISREG(x) (((x) & S_IFMT) == S_IFREG)
#endif


/*****************************
*  Constants
*****************************/
#define KB *(1 <<10)
#define MB *(1 <<20)
#define GB *(1U<<30)

#define _1BIT  0x01
#define _2BITS 0x03
#define _3BITS 0x07
#define _4BITS 0x0F
#define _8BITS 0xFF

#define MAGICNUMBER_SIZE    4
#define LZ5IO_MAGICNUMBER   0x184D2205U
#define LZ5IO_SKIPPABLE0    0x184D2A50U
#define LZ5IO_SKIPPABLEMASK 0xFFFFFFF0U

#define CACHELINE 64
#define MIN_STREAM_BUFSIZE (192 KB)
#define LZ5IO_BLOCKSIZEID_DEFAULT 4

#define sizeT sizeof(size_t)
#define maskT (sizeT - 1)


/**************************************
*  Macros
**************************************/
#define DISPLAY(...)         fprintf(stderr, __VA_ARGS__)
#define DISPLAYLEVEL(l, ...) if (g_displayLevel>=l) { DISPLAY(__VA_ARGS__); }
static int g_displayLevel = 0;   /* 0 : no display  ; 1: errors  ; 2 : + result + interaction + warnings ; 3 : + progression; 4 : + information */

#define DISPLAYUPDATE(l, ...) if (g_displayLevel>=l && LZ5IO_progressEnabled()) { \
            if ((LZ5IO_GetMilliSpan(g_time) > refreshRate) || (g_displayLevel>=4)) \
            { g_time = clock(); DISPLAY(__VA_ARGS__); \
            if (g_displayLevel>=4) fflush(stdout); } }
static const unsigned refreshRate = 150;
static clock_t g_time = 0;


/**************************************
*  Local Parameters
**************************************/
static int g_overwrite = 1;
static int g_blockSizeId = LZ5IO_BLOCKSIZEID_DEFAULT;
static int g_blockChecksum = 0;
static int g_streamChecksum = 1;
static int g_blockIndependence = 1;
static int g_sparseFileSupport = 1;
static int g_contentSizeFlag = 0;
static int g_testOnly = 0;   /* output is nulmark: -t, or 'null' */

static const int minBlockSizeID = 1;
static const int maxBlockSizeID = 7;

/* c-ex common CLI settings */
static const char* g_outputDir = NULL;
static int g_dryRun = 0;
static int g_noSync = 0;
static int g_verifyEnabled = 1;
static int g_verifyStdout = 0;
static unsigned long long g_verifyMax = 64 MB;
static FILE* g_verifyStdoutFile = NULL;
static const char* g_verifySource = NULL;
static unsigned long long g_maxOutput = 0;
static unsigned long long g_maxMemory = 0;
static int g_colorMode = 0;     /* 0 auto, 1 always, 2 never */
static int g_progressMode = 0;  /* 0 auto, 1 always, 2 never */
static int g_verifyNotified = 0;

static unsigned LZ5IO_readLE32 (const void* s);            /* defined below */
static int LZ5IO_verifyAgainstSource(FILE* fcmp, const char* srcName);   /* defined below */

/* Name of the pending temporary output, if any. File outputs are written to
 * a temporary in the same directory and renamed into place only on success,
 * so an interrupted or failed run never leaves a truncated final file. */
static char* g_tempFileName = NULL;
static FILE* g_tempOutputFile = NULL;   /* open handle of the temporary, if any */
static jmp_buf g_fileErrorJmp;          /* per-file recovery in multiple mode */
static int g_catchFileErrors = 0;

static void LZ5IO_discardTempFile(void)
{
    if (g_tempOutputFile != NULL) {
        /* Windows cannot remove an open file: close it first. */
        fclose(g_tempOutputFile);
        g_tempOutputFile = NULL;
    }
    if (g_tempFileName != NULL) {
        remove(g_tempFileName);
        free(g_tempFileName);
        g_tempFileName = NULL;
    }
}

/* Remove the pending temporary before dying, then let the signal do its
 * normal job: SIGPIPE still ends with 141, Ctrl+C with 130, and so on. */
static void LZ5IO_signalHandler(int sig)
{
    if (g_tempFileName != NULL) {
#if defined(_WIN32)
        DeleteFileA(g_tempFileName);
#else
        unlink(g_tempFileName);
#endif
    }
    signal(sig, SIG_DFL);
    raise(sig);
}

static void LZ5IO_installSignalHandlers(void)
{
#if defined(_WIN32)
    static const int signals[] = { SIGINT, SIGTERM };
#else
    static const int signals[] = { SIGINT, SIGTERM, SIGHUP, SIGPIPE };
#endif
    static int done = 0;
    size_t i;
    if (done) return;
    done = 1;
    for (i = 0; i < sizeof(signals) / sizeof(signals[0]); i++)
        (void)signal(signals[i], LZ5IO_signalHandler);
    (void)atexit(LZ5IO_discardTempFile);
}


/**************************************
*  Presentation and common options
***************************************/
static int LZ5IO_streamIsTTY(FILE* f)
{
#if defined(_WIN32)
    return _isatty(_fileno(f));
#else
    return isatty(fileno(f));
#endif
}

static int LZ5IO_colorEnabled(void)
{
    if (g_colorMode == 2) return 0;
    if (g_colorMode == 0) {
        const char* noColor = getenv("NO_COLOR");
        const char* term = getenv("TERM");
        if (noColor != NULL && noColor[0] != 0) return 0;
        if (term != NULL && !strcmp(term, "dumb")) return 0;
        if (!LZ5IO_streamIsTTY(stderr)) return 0;
    }
#if defined(_WIN32)
    {
        HANDLE const h = (HANDLE)_get_osfhandle(_fileno(stderr));
        DWORD mode;
        if (h == INVALID_HANDLE_VALUE || !GetConsoleMode(h, &mode)) return 0;
        if (!(mode & ENABLE_VIRTUAL_TERMINAL_PROCESSING)
            && !SetConsoleMode(h, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING)) return 0;
    }
#endif
    return 1;
}

static int LZ5IO_progressEnabled(void)
{
    const char* term;
    if (g_progressMode == 2) return 0;
    if (g_displayLevel <= 1) return 0;
    if (g_progressMode == 1) return 1;
    term = getenv("TERM");
    if (term != NULL && !strcmp(term, "dumb")) return 0;
    return LZ5IO_streamIsTTY(stderr);
}

static const char* LZ5IO_colorError(void)  { return (g_displayLevel >= 1 && LZ5IO_colorEnabled()) ? "\033[31m" : ""; }
static const char* LZ5IO_colorResult(void) { return (g_displayLevel >= 2 && LZ5IO_colorEnabled()) ? "\033[32m" : ""; }
static const char* LZ5IO_colorReset(void)  { return (g_displayLevel >= 1 && LZ5IO_colorEnabled()) ? "\033[0m" : ""; }

int LZ5IO_setOutputDir(const char* dir) { g_outputDir = dir; return dir != NULL; }
int LZ5IO_setDryRun(int enable) { g_dryRun = (enable != 0); return g_dryRun; }
int LZ5IO_setNoSync(int enable) { g_noSync = (enable != 0); return g_noSync; }
int LZ5IO_setMaxOutput(unsigned long long bytes) { g_maxOutput = bytes; return 0; }
int LZ5IO_setMaxMemory(unsigned long long bytes) { g_maxMemory = bytes; return 0; }
int LZ5IO_setVerify(int enable) { g_verifyEnabled = (enable != 0); return g_verifyEnabled; }
int LZ5IO_setVerifyStdout(int enable) { g_verifyStdout = (enable != 0); return g_verifyStdout; }
int LZ5IO_setVerifyMax(unsigned long long bytes) { g_verifyMax = bytes; return 0; }
int LZ5IO_setColorMode(int mode) { g_colorMode = mode; return mode; }
int LZ5IO_setProgressMode(int mode) { g_progressMode = mode; return mode; }

static const char* LZ5IO_basename(const char* path)
{
    const char* base = path;
    const char* p;
    for (p = path; *p; p++)
        if (*p == '/' || *p == '\\') base = p + 1;
    return base;
}

static char* LZ5IO_joinDirPath(const char* dir, const char* path)
{
    const char* const base = LZ5IO_basename(path);
    size_t const len = strlen(dir) + 1 + strlen(base) + 1;
    char* result = (char*)malloc(len);
    if (result == NULL) return NULL;
    sprintf(result, "%s/%s", dir, base);
    return result;
}

static int LZ5IO_isTempName(const char* name)
{
    const char* p = strstr(name, ".tmp.");
    size_t i;
    if (p == NULL) return 0;
    p += 5;
    if (strlen(p) != 6) return 0;
    for (i = 0; i < 6; i++)
        if (!isalnum((unsigned char)p[i])) return 0;
    return 1;
}

/* Remove stale temporaries of this project (regular files, older than 1 h). */
int LZ5IO_cleanTemps(const char* dir)
{
    const char* directory = (dir != NULL) ? dir : ".";
    int removed = 0;
#if defined(_WIN32)
    char pattern[4096];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    snprintf(pattern, sizeof(pattern), "%s\\*.tmp.*", directory);
    h = FindFirstFileA(pattern, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            char path[4096];
            struct _stat64 st;
            if (!LZ5IO_isTempName(fd.cFileName)) continue;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            snprintf(path, sizeof(path), "%s\\%s", directory, fd.cFileName);
            if (_stat64(path, &st) == 0
                && ((st.st_mode & _S_IFMT) == _S_IFREG)
                && (time(NULL) - st.st_mtime >= 3600)
                && DeleteFileA(path)) removed++;
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
#else
    DIR* d = opendir(directory);
    struct dirent* entry;
    if (d == NULL) return 0;
    while ((entry = readdir(d)) != NULL) {
        char path[4096];
        struct stat st;
        if (!LZ5IO_isTempName(entry->d_name)) continue;
        snprintf(path, sizeof(path), "%s/%s", directory, entry->d_name);
        if (lstat(path, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        if (time(NULL) - st.st_mtime < 3600) continue;
        if (remove(path) == 0) removed++;
    }
    closedir(d);
#endif
    return removed;
}


/**************************************
*  Exceptions
***************************************/
#define DEBUG 0
#define DEBUGOUTPUT(...) if (DEBUG) DISPLAY(__VA_ARGS__);
#define EXM_THROW(error, ...)                                             \
{                                                                         \
    DEBUGOUTPUT("Error defined at %s, line %i : \n", __FILE__, __LINE__); \
    DISPLAY("%s", LZ5IO_colorError());                                    \
    DISPLAYLEVEL(1, "Error %i : ", error);                                \
    DISPLAYLEVEL(1, __VA_ARGS__);                                         \
    DISPLAYLEVEL(1, "\n");                                                \
    DISPLAY("%s", LZ5IO_colorReset());                                    \
    LZ5IO_discardTempFile();                                              \
    if (g_catchFileErrors) {                                              \
        g_catchFileErrors = 0;                                            \
        longjmp(g_fileErrorJmp, (error) ? (error) : 1);                   \
    }                                                                     \
    exit(error);                                                          \
}


/**************************************
*  Version modifiers
**************************************/
#define EXTENDED_ARGUMENTS
#define EXTENDED_HELP
#define EXTENDED_FORMAT
#define DEFAULT_DECOMPRESSOR LZ5IO_decompressLZ5F


/* ************************************************** */
/* ****************** Parameters ******************** */
/* ************************************************** */

/* Default setting : overwrite = 1; return : overwrite mode (0/1) */
int LZ5IO_setOverwrite(int yes)
{
   g_overwrite = (yes!=0);
   return g_overwrite;
}

/* blockSizeID : valid values : 1-7 */
int LZ5IO_setBlockSizeID(int bsid)
{
    static const int blockSizeTable[] = { 64 KB, 256 KB, 1 MB, 4 MB, 16 MB, 64 MB, 256 MB };
    if ((bsid < minBlockSizeID) || (bsid > maxBlockSizeID)) return -1;
    g_blockSizeId = bsid;
    return blockSizeTable[g_blockSizeId-minBlockSizeID];
}

int LZ5IO_setBlockMode(LZ5IO_blockMode_t blockMode)
{
    g_blockIndependence = (blockMode == LZ5IO_blockIndependent);
    return g_blockIndependence;
}

/* Default setting : no checksum */
int LZ5IO_setBlockChecksumMode(int xxhash)
{
    g_blockChecksum = (xxhash != 0);
    return g_blockChecksum;
}

/* Default setting : checksum enabled */
int LZ5IO_setStreamChecksumMode(int xxhash)
{
    g_streamChecksum = (xxhash != 0);
    return g_streamChecksum;
}

/* Default setting : 0 (no notification) */
int LZ5IO_setNotificationLevel(int level)
{
    g_displayLevel = level;
    return g_displayLevel;
}

/* Default setting : 0 (disabled) */
int LZ5IO_setSparseFile(int enable)
{
    g_sparseFileSupport = (enable!=0);
    return g_sparseFileSupport;
}

/* Default setting : 0 (disabled) */
int LZ5IO_setContentSize(int enable)
{
    g_contentSizeFlag = (enable!=0);
    return g_contentSizeFlag;
}

static unsigned LZ5IO_GetMilliSpan(clock_t nPrevious)
{
    clock_t nCurrent = clock();
    unsigned nSpan = (unsigned)(((nCurrent - nPrevious) * 1000) / CLOCKS_PER_SEC);
    return nSpan;
}

static unsigned long long LZ5IO_GetFileSize(const char* infilename)
{
    int r;
#if defined(_MSC_VER)
    struct _stat64 statbuf;
    r = _stat64(infilename, &statbuf);
#else
    struct stat statbuf;
    r = stat(infilename, &statbuf);
#endif
    if (r || !S_ISREG(statbuf.st_mode)) return 0;   /* failure, or is not a regular file */
    return (unsigned long long)statbuf.st_size;
}


/* ************************************************************************ **
** ********************** LZ5 File / Pipe compression ********************* **
** ************************************************************************ */

static int LZ5IO_GetBlockSize_FromBlockId (int id) { /*printf("LZ5IO_GetBlockSize_FromBlockId %d=%d\n", id, (1 << (14 + (2 * id)))); */ return (1 << (14 + (2 * id))); }
static int LZ5IO_isSkippableMagicNumber(unsigned int magic) { return (magic & LZ5IO_SKIPPABLEMASK) == LZ5IO_SKIPPABLE0; }


/* ************************************************** */
/* Frame inspection, list and info                     */
/* ************************************************** */

static unsigned LZ5IO_readLE32 (const void* s);   /* defined below */

typedef struct {
    int isSkippable;
    unsigned version;
    unsigned blockIndep;
    unsigned blockChecksum;
    unsigned contentChecksum;
    unsigned blockSizeID;
    int hasContentSize;
    unsigned long long contentSize;
} LZ5IO_frameInfo_t;

static unsigned long long LZ5IO_readLE64v(const void* p)
{
    const unsigned char* b = (const unsigned char*)p;
    return (unsigned long long)b[0]
         | ((unsigned long long)b[1] << 8)
         | ((unsigned long long)b[2] << 16)
         | ((unsigned long long)b[3] << 24)
         | ((unsigned long long)b[4] << 32)
         | ((unsigned long long)b[5] << 40)
         | ((unsigned long long)b[6] << 48)
         | ((unsigned long long)b[7] << 56);
}

static unsigned long long LZ5IO_getBlockSizeBytes(unsigned blockSizeID)
{
    return (unsigned long long)1 << (14 + 2 * blockSizeID);
}

static void LZ5IO_printJsonString(const char* s)
{
    putchar('"');
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') printf("\\%c", c);
        else if (c == '\n') printf("\\n");
        else if (c == '\r') printf("\\r");
        else if (c == '\t') printf("\\t");
        else if (c < 0x20) printf("\\u%04x", (unsigned)c);
        else putchar(c);
    }
    putchar('"');
}

static int LZ5IO_skipBytes(FILE* f, unsigned long long n, unsigned long long* consumed)
{
    unsigned char buffer[64 KB];
    while (n) {
        size_t const chunk = (n > sizeof(buffer)) ? sizeof(buffer) : (size_t)n;
        if (fread(buffer, 1, chunk, f) != chunk) return -1;
        *consumed += chunk;
        n -= chunk;
    }
    return 0;
}

/* 1: header read; 0: clean EOF; 2: not an LZ5 stream; -1: read/format error */
static int LZ5IO_readFrameHeader(FILE* f, LZ5IO_frameInfo_t* fi, unsigned long long* consumed)
{
    unsigned char buffer[16];
    unsigned magic;
    unsigned flg, bd;
    size_t r;

    memset(fi, 0, sizeof(*fi));
    r = fread(buffer, 1, MAGICNUMBER_SIZE, f);
    if (r == 0) return 0;
    if (r != MAGICNUMBER_SIZE) return -1;
    *consumed += MAGICNUMBER_SIZE;
    magic = LZ5IO_readLE32(buffer);
    if (LZ5IO_isSkippableMagicNumber(magic)) {
        fi->isSkippable = 1;
        if (fread(buffer, 1, 4, f) != 4) return -1;
        *consumed += 4;
        fi->contentSize = LZ5IO_readLE32(buffer);
        return 1;
    }
    if (magic != LZ5IO_MAGICNUMBER) return 2;

    if (fread(buffer, 1, 2, f) != 2) return -1;
    *consumed += 2;
    flg = buffer[0];
    bd = buffer[1];
    if ((flg & 0x03) || (bd & 0x8F)) return -1;   /* reserved bits set */
    fi->version = (flg >> 6) & 3;
    fi->blockIndep = (flg >> 5) & 1;
    fi->blockChecksum = (flg >> 4) & 1;
    fi->contentChecksum = (flg >> 2) & 1;
    fi->blockSizeID = (bd >> 4) & 7;
    if (fi->blockSizeID < 1 || fi->blockSizeID > 7) return -1;
    if (flg & 0x08) {   /* content size present */
        if (fread(buffer, 1, 8, f) != 8) return -1;
        *consumed += 8;
        fi->hasContentSize = 1;
        fi->contentSize = LZ5IO_readLE64v(buffer);
    }
    if (fread(buffer, 1, 1, f) != 1) return -1;   /* header checksum */
    *consumed += 1;
    return 1;
}

static int LZ5IO_scanFrameBlocks(FILE* f, const LZ5IO_frameInfo_t* fi, unsigned long long* consumed)
{
    for (;;) {
        unsigned char header[4];
        unsigned blockSize;
        if (fread(header, 1, 4, f) != 4) return -1;
        *consumed += 4;
        blockSize = LZ5IO_readLE32(header) & 0x7FFFFFFFU;   /* bit 31: last-block flag */
        if (blockSize == 0) break;   /* end mark */
        if (LZ5IO_skipBytes(f, blockSize, consumed)) return -1;
        if (fi->blockChecksum && LZ5IO_skipBytes(f, 4, consumed)) return -1;
    }
    if (fi->contentChecksum && LZ5IO_skipBytes(f, 4, consumed)) return -1;
    return 0;
}

static void LZ5IO_checkDecodeLimits(const char* fileName)
{
    FILE* f;
    LZ5IO_frameInfo_t fi;
    unsigned long long consumed = 0;
    int r;

    if (g_maxMemory == 0 && g_maxOutput == 0) return;
    f = fopen(fileName, "rb");
    if (f == NULL) return;   /* the decoder reports the open failure */
    r = LZ5IO_readFrameHeader(f, &fi, &consumed);
    fclose(f);
    if (r != 1 || fi.isSkippable) return;
    if (g_maxMemory != 0 && LZ5IO_getBlockSizeBytes(fi.blockSizeID) > g_maxMemory)
        EXM_THROW(1, "Frame block size exceeds --max-memory");
    if (g_maxOutput != 0 && fi.hasContentSize && fi.contentSize > g_maxOutput)
        EXM_THROW(1, "Frame content size exceeds --max-output");
}

int LZ5IO_listFileName(const char* fileName, int json)
{
    FILE* f = fopen(fileName, "rb");
    unsigned long long consumed = 0;
    int frame = 0;
    int status = 0;

    if (f == NULL) {
        DISPLAYLEVEL(1, "Cannot open %s\n", fileName);
        return 1;
    }
    for (;;) {
        LZ5IO_frameInfo_t fi;
        unsigned long long const start = consumed;
        int const r = LZ5IO_readFrameHeader(f, &fi, &consumed);
        if (r == 0) break;
        if (r == 2) {
            DISPLAYLEVEL(1, "%s: not an LZ5 stream\n", fileName);
            status = 1;
            break;
        }
        if (r < 0) {
            DISPLAYLEVEL(1, "%s: truncated or invalid LZ5 frame\n", fileName);
            status = 1;
            break;
        }
        frame++;
        if (fi.isSkippable) {
            if (LZ5IO_skipBytes(f, fi.contentSize, &consumed)) {
                DISPLAYLEVEL(1, "%s: truncated skippable frame\n", fileName);
                status = 1;
                break;
            }
            if (json) {
                printf("{\"file\":"); LZ5IO_printJsonString(fileName);
                printf(",\"frame\":%d,\"skippable_bytes\":%llu}\n", frame, fi.contentSize);
            } else {
                printf("%s: frame %d: skippable, %llu bytes\n", fileName, frame, fi.contentSize);
            }
            continue;
        }
        if (LZ5IO_scanFrameBlocks(f, &fi, &consumed)) {
            DISPLAYLEVEL(1, "%s: truncated block in frame %d\n", fileName, frame);
            status = 1;
            break;
        }
        {
            unsigned long long const frameSize = consumed - start;
            if (json) {
                printf("{\"file\":"); LZ5IO_printJsonString(fileName);
                printf(",\"frame\":%d,\"original_size\":", frame);
                if (fi.hasContentSize) printf("%llu", fi.contentSize);
                else printf("null");
                printf(",\"compressed_size\":%llu,\"block_size_id\":%u,\"block_size\":%llu,\"checksum\":%s}\n",
                       frameSize, fi.blockSizeID, LZ5IO_getBlockSizeBytes(fi.blockSizeID),
                       fi.contentChecksum ? "\"xxh32\"" : "null");
            } else {
                printf("%s: frame %d: ", fileName, frame);
                if (fi.hasContentSize) printf("%llu -> %llu bytes, ", fi.contentSize, frameSize);
                else printf("unknown size -> %llu bytes, ", frameSize);
                printf("block %u (%llu KB), CRC %s\n", fi.blockSizeID,
                       LZ5IO_getBlockSizeBytes(fi.blockSizeID) >> 10,
                       fi.contentChecksum ? "xxh32" : "none");
            }
        }
    }
    fclose(f);
    return status;
}

int LZ5IO_infoFileName(const char* fileName, int json)
{
    FILE* f = fopen(fileName, "rb");
    LZ5IO_frameInfo_t fi;
    unsigned long long consumed = 0;
    int r;

    if (f == NULL) {
        DISPLAYLEVEL(1, "Cannot open %s\n", fileName);
        return 1;
    }
    r = LZ5IO_readFrameHeader(f, &fi, &consumed);
    fclose(f);
    if (r == 0 || r == 2) {
        if (json) {
            printf("{\"file\":"); LZ5IO_printJsonString(fileName);
            printf(",\"lz5\":false}\n");
        } else {
            printf("%s: not an LZ5 stream\n", fileName);
        }
        return 0;
    }
    if (r < 0) {
        DISPLAYLEVEL(1, "%s: truncated or invalid LZ5 frame header\n", fileName);
        return 1;
    }
    if (fi.isSkippable) {
        if (json) {
            printf("{\"file\":"); LZ5IO_printJsonString(fileName);
            printf(",\"lz5\":true,\"skippable\":true,\"skippable_bytes\":%llu}\n", fi.contentSize);
        } else {
            printf("%s: LZ5 skippable frame, %llu bytes\n", fileName, fi.contentSize);
        }
        return 0;
    }
    if (json) {
        printf("{\"file\":"); LZ5IO_printJsonString(fileName);
        printf(",\"lz5\":true,\"skippable\":false,\"version\":%u,\"block_size_id\":%u,\"block_size\":%llu,"
               "\"block_independent\":%s,\"block_checksum\":%s,\"content_checksum\":%s,\"content_size\":",
               fi.version, fi.blockSizeID, LZ5IO_getBlockSizeBytes(fi.blockSizeID),
               fi.blockIndep ? "true" : "false",
               fi.blockChecksum ? "true" : "false",
               fi.contentChecksum ? "true" : "false");
        if (fi.hasContentSize) printf("%llu}\n", fi.contentSize);
        else printf("null}\n");
    } else {
        printf("%s: LZ5 frame, version %u, block size %u (%llu KB), %s blocks, "
               "block checksum %s, content checksum %s, content size ",
               fileName, fi.version, fi.blockSizeID,
               LZ5IO_getBlockSizeBytes(fi.blockSizeID) >> 10,
               fi.blockIndep ? "independent" : "linked",
               fi.blockChecksum ? "on" : "off",
               fi.contentChecksum ? "xxh32" : "none");
        if (fi.hasContentSize) printf("%llu\n", fi.contentSize);
        else printf("unknown\n");
    }
    return 0;
}

int LZ5IO_selftest(void)
{
    static const int levels[] = { 0, 1, 6, 9, 15 };
    size_t const srcSize = 300 KB;
    unsigned char* src = (unsigned char*)malloc(srcSize);
    size_t const bound = LZ5_compressBound(srcSize);
    unsigned char* cmp = (unsigned char*)malloc(bound);
    unsigned char* dec = (unsigned char*)malloc(srcSize + 64);
    int failures = 0;
    size_t i, lvl;
    unsigned x = 2654435761U;

    if (!src || !cmp || !dec) {
        free(src); free(cmp); free(dec);
        DISPLAYLEVEL(1, "selftest: not enough memory\n");
        return 3;
    }
    for (i = 0; i < srcSize; i++) {
        x = x * 1664525U + 1013904223U;
        src[i] = (unsigned char)((i % 7 == 0) ? (unsigned char)(x >> 24)
                                              : (unsigned char)"lz5-ex selftest "[i % 16]);
    }
    for (lvl = 0; lvl < sizeof(levels) / sizeof(levels[0]); lvl++) {
        int const level = levels[lvl];
        size_t cSize, dSize;
        if (level == 0) cSize = (size_t)LZ5_compress_default((const char*)src, (char*)cmp, (int)srcSize, (int)bound);
        else cSize = (size_t)LZ5_compress_HC((const char*)src, (char*)cmp, (int)srcSize, (int)bound, level);
        if (cSize == 0) { failures++; DISPLAYLEVEL(1, "selftest: level %d did not compress\n", level); continue; }
        dSize = (size_t)LZ5_decompress_safe((const char*)cmp, (char*)dec, (int)cSize, (int)srcSize);
        if (dSize != srcSize || memcmp(src, dec, srcSize) != 0) {
            failures++;
            DISPLAYLEVEL(1, "selftest: level %d round trip mismatch\n", level);
        }
    }
    {
        LZ5F_preferences_t prefs;
        size_t const frameBound = LZ5F_compressFrameBound(srcSize, NULL);
        unsigned char* frame = (unsigned char*)malloc(frameBound);
        size_t cSize;
        memset(&prefs, 0, sizeof(prefs));
        prefs.compressionLevel = 9;
        cSize = LZ5F_compressFrame(frame, frameBound, src, srcSize, &prefs);
        if (LZ5F_isError(cSize)) {
            failures++;
            DISPLAYLEVEL(1, "selftest: frame compression failed: %s\n", LZ5F_getErrorName(cSize));
        } else {
            LZ5F_decompressionContext_t dCtx;
            size_t inPos = 0, outPos = 0;
            size_t const outCap = srcSize + 64;
            size_t next = 1;
            if (LZ5F_isError(LZ5F_createDecompressionContext(&dCtx, LZ5F_VERSION))) {
                failures++;
                DISPLAYLEVEL(1, "selftest: cannot create frame context\n");
            } else {
                while (inPos < cSize && next != 0) {
                    size_t inSize = cSize - inPos;
                    size_t outSize = outCap - outPos;
                    size_t const consumedBefore = inSize;
                    next = LZ5F_decompress(dCtx, dec + outPos, &outSize, frame + inPos, &inSize, NULL);
                    if (LZ5F_isError(next)) {
                        failures++;
                        DISPLAYLEVEL(1, "selftest: frame decode failed: %s\n", LZ5F_getErrorName(next));
                        break;
                    }
                    inPos += consumedBefore - inSize;
                    outPos += outSize;
                }
                LZ5F_freeDecompressionContext(dCtx);
                if (outPos != srcSize || memcmp(src, dec, srcSize) != 0) {
                    failures++;
                    DISPLAYLEVEL(1, "selftest: frame round trip mismatch\n");
                }
            }
        }
        free(frame);
    }
    free(src); free(cmp); free(dec);
    if (failures) {
        DISPLAYLEVEL(1, "selftest: %d failure(s)\n", failures);
        return 3;
    }
    printf("selftest: 5 levels and the frame API OK\n");
    return 0;
}


/* Return 1 if both names designate the same file (same inode).
 * Symlinks are followed and hard links count as the same file, so writing to
 * a second name of the input would still destroy the input. */
static int LZ5IO_sameFile(const char* fileName1, const char* fileName2)
{
#if defined(_WIN32)
    HANDLE h1, h2;
    BY_HANDLE_FILE_INFORMATION i1, i2;
    int same = 0;
    h1 = CreateFileA(fileName1, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                     NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h1 == INVALID_HANDLE_VALUE) return 0;
    h2 = CreateFileA(fileName2, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                     NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h2 != INVALID_HANDLE_VALUE) {
        if (GetFileInformationByHandle(h1, &i1) && GetFileInformationByHandle(h2, &i2))
            same = (i1.dwVolumeSerialNumber == i2.dwVolumeSerialNumber)
                && (i1.nFileIndexHigh == i2.nFileIndexHigh)
                && (i1.nFileIndexLow == i2.nFileIndexLow);
        CloseHandle(h2);
    }
    CloseHandle(h1);
    return same;
#else
    struct stat s1, s2;
    if (stat(fileName1, &s1) != 0) return 0;
    if (stat(fileName2, &s2) != 0) return 0;
    return (s1.st_dev == s2.st_dev) && (s1.st_ino == s2.st_ino);
#endif
}


/* Return 1 if stdin is redirected from the same file as fileName. */
static int LZ5IO_stdinIsTTY(void)
{
#if defined(_WIN32)
    return _isatty(_fileno(stdin));
#else
    return isatty(fileno(stdin));
#endif
}


static int LZ5IO_stdinSameFile(const char* fileName)
{
#if defined(_WIN32)
    HANDLE h1 = (HANDLE)_get_osfhandle(_fileno(stdin));
    HANDLE h2;
    BY_HANDLE_FILE_INFORMATION i1, i2;
    int same = 0;
    if (h1 == INVALID_HANDLE_VALUE) return 0;
    h2 = CreateFileA(fileName, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                     NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h2 == INVALID_HANDLE_VALUE) return 0;
    if (GetFileInformationByHandle(h1, &i1) && GetFileInformationByHandle(h2, &i2))
        same = (i1.dwVolumeSerialNumber == i2.dwVolumeSerialNumber)
            && (i1.nFileIndexHigh == i2.nFileIndexHigh)
            && (i1.nFileIndexLow == i2.nFileIndexLow)
            && !(i1.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            && !(i2.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
    CloseHandle(h2);
    return same;
#else
    struct stat s1, s2;
    if (fstat(fileno(stdin), &s1) != 0) return 0;
    if (stat(fileName, &s2) != 0) return 0;
    return S_ISREG(s1.st_mode) && (s1.st_dev == s2.st_dev) && (s1.st_ino == s2.st_ino);
#endif
}


static int LZ5IO_fileExists(const char* fileName)
{
#if defined(_WIN32)
    return GetFileAttributesA(fileName) != INVALID_FILE_ATTRIBUTES;
#else
    struct stat s;
    return stat(fileName, &s) == 0;
#endif
}


/* Return 1 for a regular file (or a Windows file-like object). Devices,
 * FIFOs and directories are written directly, without the temporary. */
static int LZ5IO_isRegularFile(const char* fileName)
{
#if defined(_WIN32)
    DWORD const attr = GetFileAttributesA(fileName);
    return (attr != INVALID_FILE_ATTRIBUTES) && !(attr & FILE_ATTRIBUTE_DIRECTORY);
#else
    struct stat s;
    return (stat(fileName, &s) == 0) && S_ISREG(s.st_mode);
#endif
}


/* Return 1 for a symbolic link (or Windows reparse point). Writing through it
 * keeps the old behaviour and does not turn /dev/stdout or /proc/self/fd/N
 * into a temporary in an unwritable directory. */
static int LZ5IO_isSymlink(const char* fileName)
{
#if defined(_WIN32)
    DWORD const attr = GetFileAttributesA(fileName);
    return (attr != INVALID_FILE_ATTRIBUTES) && (attr & FILE_ATTRIBUTE_REPARSE_POINT);
#else
    struct stat s;
    return (lstat(fileName, &s) == 0) && S_ISLNK(s.st_mode);
#endif
}


#if !defined(_WIN32)
/* Best effort: persist the directory entry of a renamed file. */
static void LZ5IO_syncDir(const char* fileName)
{
    const char* slash = strrchr(fileName, '/');
    char* dir;
    int fd;
    if (slash == NULL) {
        dir = (char*)malloc(2);
        if (dir == NULL) return;
        strcpy(dir, ".");
    } else if (slash == fileName) {
        dir = (char*)malloc(2);
        if (dir == NULL) return;
        strcpy(dir, "/");
    } else {
        size_t const len = (size_t)(slash - fileName);
        dir = (char*)malloc(len + 1);
        if (dir == NULL) return;
        memcpy(dir, fileName, len);
        dir[len] = '\0';
    }
    fd = open(dir, O_RDONLY);
    if (fd >= 0) {
        (void)fsync(fd);
        close(fd);
    }
    free(dir);
}
#endif


/* Create the temporary file that will be renamed over dstName on success.
 * It lives in the same directory, so the final rename is atomic. */
static FILE* LZ5IO_openTempFile(const char* dstName)
{
    static const char suffix[] = ".tmp.XXXXXX";
    size_t const dstLen = strlen(dstName);
    char* tempName = (char*)malloc(dstLen + sizeof(suffix));
    FILE* f = NULL;
    if (tempName == NULL) return NULL;
    memcpy(tempName, dstName, dstLen);
    memcpy(tempName + dstLen, suffix, sizeof(suffix));
    LZ5IO_installSignalHandlers();
    g_tempFileName = tempName;   /* registered before creation: a signal cannot leak it */
#if defined(_WIN32)
    if (_mktemp_s(tempName, dstLen + sizeof(suffix)) == 0) {
        f = fopen(tempName, "wb");
    }
#else
    {
        int const fd = mkstemp(tempName);
        if (fd >= 0) {
            mode_t const mask = umask(0);
            umask(mask);
            (void)fchmod(fd, (mode_t)(0666 & ~mask));
            f = fdopen(fd, "wb");
            if (f == NULL) close(fd);
        }
    }
#endif
    if (f == NULL) {
        LZ5IO_discardTempFile();
        return NULL;
    }
    g_tempOutputFile = f;
    return f;
}


/* Close an output stream. For file outputs the data went to a temporary,
 * which is flushed, synced and renamed into place only if success is set. */
static int LZ5IO_closeOutput(FILE* f, const char* dstName, int success)
{
    int err;
    if (g_tempFileName == NULL) {
        if (g_verifyStdoutFile == f) {
            int ok = 1;
            long size;
            if (fflush(f) != 0) ok = 0;
            if (ok && g_verifySource == NULL) ok = 0;
            if (ok) {
                if (fseek(f, 0, SEEK_END) != 0) ok = 0;
                size = (ok) ? ftell(f) : 0;
                if (ok && (size < 0 || (unsigned long long)size > g_verifyMax)) ok = 2;
            }
            if (ok == 1) {
                rewind(f);
                if (LZ5IO_verifyAgainstSource(f, g_verifySource)) ok = 0;
            }
            if (ok == 1) {
                unsigned char buffer[64 KB];
                size_t n;
                rewind(f);
                while ((n = fread(buffer, 1, sizeof(buffer), f)) != 0)
                    if (fwrite(buffer, 1, n, stdout) != n) { ok = 0; break; }
            }
            g_verifyStdoutFile = NULL;
            fclose(f);
            return (ok == 1) ? 0 : ok;   /* 2: exceeds --verify-max */
        }
        return fclose(f);   /* stdout or nul device */
    }

    if (success) {
        if (fflush(f) != 0) success = 0;
#if defined(_WIN32)
        if (success && !g_noSync && _commit(_fileno(f)) != 0) success = 0;
#else
        if (success && !g_noSync && fsync(fileno(f)) != 0) success = 0;
#endif
    }
    err = fclose(f);
    g_tempOutputFile = NULL;
    if (success && err != 0) success = 0;

    /* Verify the temporary against the source before publishing it. */
    if (success && g_verifyEnabled && g_verifySource != NULL) {
        FILE* verifyFile = fopen(g_tempFileName, "rb");
        if (verifyFile == NULL) {
            success = 0;
        } else {
            int const verifyResult = LZ5IO_verifyAgainstSource(verifyFile, g_verifySource);
            fclose(verifyFile);
            if (verifyResult != 0) {
                DISPLAYLEVEL(1, "Verification failed: decoded output differs from %s\n", g_verifySource);
                success = 0;
            }
        }
    }

    if (!success) {
        LZ5IO_discardTempFile();
        return 1;
    }
#if defined(_WIN32)
    if (!MoveFileExA(g_tempFileName, dstName, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        LZ5IO_discardTempFile();
        return 1;
    }
#else
    if (rename(g_tempFileName, dstName) != 0) {
        LZ5IO_discardTempFile();
        return 1;
    }
    if (!g_noSync) LZ5IO_syncDir(dstName);
#endif
    free(g_tempFileName);
    g_tempFileName = NULL;
    return 0;
}


static int LZ5IO_isDirectory(const char* fileName)
{
#if defined(_WIN32)
    DWORD const attr = GetFileAttributesA(fileName);
    return (attr != INVALID_FILE_ATTRIBUTES) && (attr & FILE_ATTRIBUTE_DIRECTORY);
#else
    struct stat s;
    return (stat(fileName, &s) == 0) && S_ISDIR(s.st_mode);
#endif
}


static int LZ5IO_getFiles(const char* input_filename, const char* output_filename, FILE** pfinput, FILE** pfoutput)
{

    if (!strcmp (input_filename, stdinmark))
    {
        DISPLAYLEVEL(4,"Using stdin for input\n");
        *pfinput = stdin;
        SET_BINARY_MODE(stdin);
    }
    else
    {
        if (LZ5IO_isDirectory(input_filename))
            EXM_THROW(1, "Cannot read a directory : %s", input_filename);
        *pfinput = fopen(input_filename, "rb");
    }

    if ( *pfinput==0 )
    {
        DISPLAYLEVEL(1, "Unable to access file for processing: %s\n", input_filename);
        return 1;
    }

    if (!strcmp (output_filename, stdoutmark))
    {
        DISPLAYLEVEL(4,"Using stdout for output\n");
        if (g_verifyStdout && g_verifyEnabled) {
            *pfoutput = tmpfile();   /* buffer to verify before emitting */
            if (*pfoutput != NULL) {
                g_verifyStdoutFile = *pfoutput;
                SET_BINARY_MODE(*pfoutput);
            }
            SET_BINARY_MODE(stdout); /* the verified copy is emitted later */
        } else {
            *pfoutput = stdout;
            SET_BINARY_MODE(stdout);
        }
        if (g_sparseFileSupport==1)
        {
            g_sparseFileSupport = 0;
            DISPLAYLEVEL(4, "Sparse File Support is automatically disabled on stdout ; try --sparse \n");
        }
    }
    else if (!strcmp(output_filename, nulmark))
    {
        /* -t and 'null': no file is produced, open the nul device */
        *pfoutput = fopen( output_filename, "wb" );
    }
    else
    {
        /* Refuse to write over the input, even with -f, also via symlink, hard
         * link, or stdin redirected from the same file. */
        if (strcmp(input_filename, stdinmark)
              ? LZ5IO_sameFile(input_filename, output_filename)
              : LZ5IO_stdinSameFile(output_filename))
            EXM_THROW(1, "Refusing to overwrite the input file : %s", output_filename);

        /* Check if destination file already exists */
        if (LZ5IO_fileExists(output_filename))
        {
            if (!g_overwrite)
            {
                int ch;
                DISPLAYLEVEL(2, "Warning : %s already exists\n", output_filename);
                if ((g_displayLevel <= 1) || (*pfinput == stdin) || !LZ5IO_stdinIsTTY())
                    EXM_THROW(11, "Operation aborted : %s already exists", output_filename);   /* No interaction possible */
                DISPLAYLEVEL(2, "Overwrite ? (y/N) : ");
                ch = getchar();
                if ((ch != 'Y') && (ch != 'y'))
                    EXM_THROW(12, "No. Operation aborted : %s already exists", output_filename);
                while (ch != '\n' && ch != EOF) ch = getchar();   /* flush the rest of the line */
            }
        }
        if (LZ5IO_fileExists(output_filename)
              && (!LZ5IO_isRegularFile(output_filename) || LZ5IO_isSymlink(output_filename)))
            *pfoutput = fopen( output_filename, "wb" );   /* device, FIFO or symlink: write directly */
        else
            *pfoutput = LZ5IO_openTempFile(output_filename);
    }

    if (*pfoutput==0) EXM_THROW(13, "Pb opening %s", output_filename);

    return 0;
}



/***************************************
*   Legacy Compression
***************************************/

/* unoptimized version; solves endianess & alignment issues */
static void LZ5IO_writeLE32 (void* p, unsigned value32)
{
    unsigned char* dstPtr = (unsigned char*)p;
    dstPtr[0] = (unsigned char)value32;
    dstPtr[1] = (unsigned char)(value32 >> 8);
    dstPtr[2] = (unsigned char)(value32 >> 16);
    dstPtr[3] = (unsigned char)(value32 >> 24);
}




/*********************************************
*  Compression using Frame format
*********************************************/

typedef struct {
    void*  srcBuffer;
    size_t srcBufferSize;
    void*  dstBuffer;
    size_t dstBufferSize;
    LZ5F_compressionContext_t ctx;
} cRess_t;

static cRess_t LZ5IO_createCResources(void)
{
    const size_t blockSize = (size_t)LZ5IO_GetBlockSize_FromBlockId (g_blockSizeId);
    cRess_t ress;
    LZ5F_errorCode_t errorCode;

    errorCode = LZ5F_createCompressionContext(&(ress.ctx), LZ5F_VERSION);
    if (LZ5F_isError(errorCode)) EXM_THROW(30, "Allocation error : can't create LZ5F context : %s", LZ5F_getErrorName(errorCode));

    /* Allocate Memory */
    ress.srcBuffer = malloc(blockSize);
    ress.srcBufferSize = blockSize;
    ress.dstBufferSize = LZ5F_compressFrameBound(blockSize, NULL);   /* cover worst case */
    ress.dstBuffer = malloc(ress.dstBufferSize);
    if (!ress.srcBuffer || !ress.dstBuffer) EXM_THROW(31, "Allocation error : not enough memory");

    return ress;
}

static void LZ5IO_freeCResources(cRess_t ress)
{
    LZ5F_errorCode_t errorCode;
    free(ress.srcBuffer);
    free(ress.dstBuffer);
    errorCode = LZ5F_freeCompressionContext(ress.ctx);
    if (LZ5F_isError(errorCode)) EXM_THROW(38, "Error : can't free LZ5F context resource : %s", LZ5F_getErrorName(errorCode));
}

/*
 * LZ5IO_compressFilename_extRess()
 * result : 0 : compression completed correctly
 *          1 : missing or pb opening srcFileName
 */
static int LZ5IO_compressFilename_extRess(cRess_t ress, const char* srcFileName, const char* dstFileName, int compressionLevel)
{
    unsigned long long filesize = 0;
    unsigned long long compressedfilesize = 0;
    FILE* srcFile;
    FILE* dstFile;
    void* const srcBuffer = ress.srcBuffer;
    void* const dstBuffer = ress.dstBuffer;
    const size_t dstBufferSize = ress.dstBufferSize;
    const size_t blockSize = (size_t)LZ5IO_GetBlockSize_FromBlockId (g_blockSizeId);
    size_t sizeCheck, headerSize, readSize;
    LZ5F_compressionContext_t ctx = ress.ctx;   /* just a pointer */
    LZ5F_preferences_t prefs;


    /* Init */
    memset(&prefs, 0, sizeof(prefs));

    if (g_dryRun) {
        DISPLAYLEVEL(2, "would compress %s -> %s\n", srcFileName, dstFileName);
        return 0;
    }

    /* Verification needs the original; stdin cannot be read twice. */
    g_verifySource = strcmp(srcFileName, stdinmark) ? srcFileName : NULL;
    if (g_verifySource == NULL && g_verifyEnabled && g_displayLevel >= 2 && !g_verifyNotified) {
        DISPLAY("Verification skipped: the input is not a seekable file\n");
        g_verifyNotified = 1;
    }
    if (g_verifyEnabled && !g_verifyStdout && !strcmp(dstFileName, stdoutmark)
        && g_displayLevel >= 2 && !g_verifyNotified) {
        DISPLAY("Verification skipped: the output is stdout (use --verify to buffer)\n");
        g_verifyNotified = 1;
    }

    /* File check */
    if (LZ5IO_getFiles(srcFileName, dstFileName, &srcFile, &dstFile)) return 1;

    /* Set compression parameters */
    prefs.autoFlush = 1;
    prefs.compressionLevel = compressionLevel;
    prefs.frameInfo.blockMode = (LZ5F_blockMode_t)g_blockIndependence;
    prefs.frameInfo.blockSizeID = (LZ5F_blockSizeID_t)g_blockSizeId;
    prefs.frameInfo.contentChecksumFlag = (LZ5F_contentChecksum_t)g_streamChecksum;
    if (g_contentSizeFlag)
    {
      unsigned long long fileSize = LZ5IO_GetFileSize(srcFileName);
      prefs.frameInfo.contentSize = fileSize;   /* == 0 if input == stdin */
      if (fileSize==0)
          DISPLAYLEVEL(3, "Warning : cannot determine uncompressed frame content size \n");
    }

    /* read first block */
    readSize  = fread(srcBuffer, (size_t)1, blockSize, srcFile);
    filesize += readSize;

    /* single-block file */
    if (readSize < blockSize)
    {
        /* Compress in single pass */
        size_t cSize = LZ5F_compressFrame(dstBuffer, dstBufferSize, srcBuffer, readSize, &prefs);
        if (LZ5F_isError(cSize)) EXM_THROW(34, "Compression failed : %s", LZ5F_getErrorName(cSize));
        compressedfilesize += cSize;
        DISPLAYUPDATE(2, "\rRead : %u MB   ==> %.2f%%   ",
                      (unsigned)(filesize>>20), 100.0*(double)compressedfilesize/(double)(filesize+!filesize));   /* avoid division by zero */

        /* Write Block */
        sizeCheck = fwrite(dstBuffer, 1, cSize, dstFile);
        if (sizeCheck!=cSize) EXM_THROW(35, "Write error : cannot write compressed block");
    }

    else

    /* multiple-blocks file */
    {
        /* Write Archive Header */
        headerSize = LZ5F_compressBegin(ctx, dstBuffer, dstBufferSize, &prefs);
        if (LZ5F_isError(headerSize)) EXM_THROW(32, "File header generation failed : %s", LZ5F_getErrorName(headerSize));
        sizeCheck = fwrite(dstBuffer, 1, headerSize, dstFile);
        if (sizeCheck!=headerSize) EXM_THROW(33, "Write error : cannot write header");
        compressedfilesize += headerSize;

        /* Main Loop */
        while (readSize>0)
        {
            size_t outSize;

            /* Compress Block */
            outSize = LZ5F_compressUpdate(ctx, dstBuffer, dstBufferSize, srcBuffer, readSize, NULL);
            if (LZ5F_isError(outSize)) EXM_THROW(34, "Compression failed : %s", LZ5F_getErrorName(outSize));
            compressedfilesize += outSize;
            DISPLAYUPDATE(2, "\rRead : %u MB   ==> %.2f%%   ", (unsigned)(filesize>>20), 100.0*(double)compressedfilesize/(double)filesize);

            /* Write Block */
            sizeCheck = fwrite(dstBuffer, 1, outSize, dstFile);
            if (sizeCheck!=outSize) EXM_THROW(35, "Write error : cannot write compressed block");

            /* Read next block */
            readSize  = fread(srcBuffer, (size_t)1, (size_t)blockSize, srcFile);
            filesize += readSize;
        }

        /* End of Stream mark */
        headerSize = LZ5F_compressEnd(ctx, dstBuffer, dstBufferSize, NULL);
        if (LZ5F_isError(headerSize)) EXM_THROW(36, "End of file generation failed : %s", LZ5F_getErrorName(headerSize));

        sizeCheck = fwrite(dstBuffer, 1, headerSize, dstFile);
        if (sizeCheck!=headerSize) EXM_THROW(37, "Write error : cannot write end of stream");
        compressedfilesize += headerSize;
    }

    /* Release files (output is flushed, synced and renamed into place) */
    fclose (srcFile);
    {
        int const finish = LZ5IO_closeOutput(dstFile, dstFileName, 1);
        if (finish == 2)
            EXM_THROW(2, "Compressed output exceeds --verify-max");
        if (finish != 0)
            EXM_THROW(35, "Write error : cannot finalize %s", dstFileName);
    }
    g_verifySource = NULL;

    /* Final Status */
    DISPLAYLEVEL(2, "\r%79s\r", "");
    if (g_displayLevel >= 2) DISPLAY("%s", LZ5IO_colorResult());
    DISPLAYLEVEL(2, "Compressed %llu bytes into %llu bytes ==> %.2f%%\n",
        filesize, compressedfilesize, 100.0*(double)compressedfilesize/(double)(filesize + !filesize));   /* avoid division by zero */
    if (g_displayLevel >= 2) DISPLAY("%s", LZ5IO_colorReset());

    return 0;
}


int LZ5IO_compressFilename(const char* srcFileName, const char* dstFileName, int compressionLevel)
{
    clock_t start, end;
    cRess_t ress;
    int issueWithSrcFile = 0;

    /* Init */
    start = clock();
    ress = LZ5IO_createCResources();

    /* Compress File */
    issueWithSrcFile += LZ5IO_compressFilename_extRess(ress, srcFileName, dstFileName, compressionLevel);

    /* Free resources */
    LZ5IO_freeCResources(ress);

    /* Final Status */
    end = clock();
    {
        double seconds = (double)(end - start) / CLOCKS_PER_SEC;
        DISPLAYLEVEL(4, "Completed in %.2f sec \n", seconds);
    }

    return issueWithSrcFile;
}


#define FNSPACE 30
int LZ5IO_compressMultipleFilenames(const char** inFileNamesTable, int ifntSize, const char* suffix, int compressionLevel)
{
    int i;
    volatile int missed_files = 0;
    char* volatile dstFileName = (char*)malloc(FNSPACE);
    volatile size_t ofnSize = FNSPACE;
    const size_t suffixSize = strlen(suffix);
    cRess_t ress;

    /* init */
    ress = LZ5IO_createCResources();

    /* loop on each file */
    for (i=0; i<ifntSize; i++)
    {
        size_t ifnSize = strlen(inFileNamesTable[i]);
        if (g_outputDir != NULL) {
            size_t const need = strlen(g_outputDir) + 1 + strlen(LZ5IO_basename(inFileNamesTable[i])) + suffixSize + 1;
            if (ofnSize < need) { free(dstFileName); ofnSize = need; dstFileName = (char*)malloc(ofnSize); if (dstFileName==NULL) exit(1); }
            sprintf(dstFileName, "%s/%s%s", g_outputDir, LZ5IO_basename(inFileNamesTable[i]), suffix);
        } else {
            if (ofnSize <= ifnSize+suffixSize+1) { free(dstFileName); ofnSize = ifnSize + 20; dstFileName = (char*)malloc(ofnSize); if (dstFileName==NULL) exit(1); }
            strcpy(dstFileName, inFileNamesTable[i]);
            strcat(dstFileName, suffix);
        }

        if (setjmp(g_fileErrorJmp) == 0) {
            g_catchFileErrors = 1;
            missed_files += LZ5IO_compressFilename_extRess(ress, inFileNamesTable[i], dstFileName, compressionLevel);
            g_catchFileErrors = 0;
        } else {
            g_catchFileErrors = 0;
            missed_files++;
            (void)LZ5F_freeCompressionContext(ress.ctx);
            if (LZ5F_isError(LZ5F_createCompressionContext(&ress.ctx, LZ5F_VERSION))) {
                LZ5IO_freeCResources(ress);
                free(dstFileName);
                return missed_files;
            }
        }
    }

    /* Close & Free */
    LZ5IO_freeCResources(ress);
    free(dstFileName);

    return missed_files;
}


/* ********************************************************************* */
/* ********************** LZ5 file-stream Decompression **************** */
/* ********************************************************************* */

static unsigned LZ5IO_readLE32 (const void* s)
{
    const unsigned char* srcPtr = (const unsigned char*)s;
    unsigned value32 = srcPtr[0];
    value32 += (srcPtr[1]<<8);
    value32 += (srcPtr[2]<<16);
    value32 += ((unsigned)srcPtr[3])<<24;
    return value32;
}

static unsigned LZ5IO_fwriteSparse(FILE* file, const void* buffer, size_t bufferSize, unsigned storedSkips)
{
    const size_t* const bufferT = (const size_t*)buffer;   /* Buffer is supposed malloc'ed, hence aligned on size_t */
    const size_t* ptrT = bufferT;
    size_t  bufferSizeT = bufferSize / sizeT;
    const size_t* const bufferTEnd = bufferT + bufferSizeT;
    static const size_t segmentSizeT = (32 KB) / sizeT;

    if (!g_sparseFileSupport)   /* normal write */
    {
        size_t sizeCheck = fwrite(buffer, 1, bufferSize, file);
        if (sizeCheck != bufferSize) EXM_THROW(70, "Write error : cannot write decoded block");
        return 0;
    }

    /* avoid int overflow */
    if (storedSkips > 1 GB)
    {
        int seekResult = fseek(file, 1 GB, SEEK_CUR);
        if (seekResult != 0) EXM_THROW(71, "1 GB skip error (sparse file support)");
        storedSkips -= 1 GB;
    }

    while (ptrT < bufferTEnd)
    {
        size_t seg0SizeT = segmentSizeT;
        size_t nb0T;
        int seekResult;

        /* count leading zeros */
        if (seg0SizeT > bufferSizeT) seg0SizeT = bufferSizeT;
        bufferSizeT -= seg0SizeT;
        for (nb0T=0; (nb0T < seg0SizeT) && (ptrT[nb0T] == 0); nb0T++) ;
        storedSkips += (unsigned)(nb0T * sizeT);

        if (nb0T != seg0SizeT)   /* not all 0s */
        {
            size_t sizeCheck;
            seekResult = fseek(file, storedSkips, SEEK_CUR);
            if (seekResult) EXM_THROW(72, "Sparse skip error ; try --no-sparse");
            storedSkips = 0;
            seg0SizeT -= nb0T;
            ptrT += nb0T;
            sizeCheck = fwrite(ptrT, sizeT, seg0SizeT, file);
            if (sizeCheck != seg0SizeT) EXM_THROW(73, "Write error : cannot write decoded block");
        }
        ptrT += seg0SizeT;
    }

    if (bufferSize & maskT)   /* size not multiple of sizeT : implies end of block */
    {
        const char* const restStart = (const char*)bufferTEnd;
        const char* restPtr = restStart;
        size_t  restSize =  bufferSize & maskT;
        const char* const restEnd = restStart + restSize;
        for (; (restPtr < restEnd) && (*restPtr == 0); restPtr++) ;
        storedSkips += (unsigned) (restPtr - restStart);
        if (restPtr != restEnd)
        {
            size_t sizeCheck;
            int seekResult = fseek(file, storedSkips, SEEK_CUR);
            if (seekResult) EXM_THROW(74, "Sparse skip error ; try --no-sparse");
            storedSkips = 0;
            sizeCheck = fwrite(restPtr, 1, restEnd - restPtr, file);
            if (sizeCheck != (size_t)(restEnd - restPtr)) EXM_THROW(75, "Write error : cannot write decoded end of block");
        }
    }

    return storedSkips;
}

static void LZ5IO_fwriteSparseEnd(FILE* file, unsigned storedSkips)
{
    char lastZeroByte[1] = { 0 };

    if (storedSkips>0)   /* implies g_sparseFileSupport */
    {
        int seekResult;
        size_t sizeCheck;
        storedSkips --;
        seekResult = fseek(file, storedSkips, SEEK_CUR);
        if (seekResult != 0) EXM_THROW(69, "Final skip error (sparse file)\n");
        sizeCheck = fwrite(lastZeroByte, 1, 1, file);
        if (sizeCheck != 1) EXM_THROW(69, "Write error : cannot write last zero\n");
    }
}



typedef struct {
    void*  srcBuffer;
    size_t srcBufferSize;
    void*  dstBuffer;
    size_t dstBufferSize;
    LZ5F_decompressionContext_t dCtx;
} dRess_t;

static const size_t LZ5IO_dBufferSize = 64 KB;

static dRess_t LZ5IO_createDResources(void)
{
    dRess_t ress;
    LZ5F_errorCode_t errorCode;

    /* init */
    errorCode = LZ5F_createDecompressionContext(&ress.dCtx, LZ5F_VERSION);
    if (LZ5F_isError(errorCode)) EXM_THROW(60, "Can't create LZ5F context : %s", LZ5F_getErrorName(errorCode));

    /* Allocate Memory */
    ress.srcBufferSize = LZ5IO_dBufferSize;
    ress.srcBuffer = malloc(ress.srcBufferSize);
    ress.dstBufferSize = LZ5IO_dBufferSize;
    ress.dstBuffer = malloc(ress.dstBufferSize);
    if (!ress.srcBuffer || !ress.dstBuffer) EXM_THROW(61, "Allocation error : not enough memory");

    return ress;
}

static void LZ5IO_freeDResources(dRess_t ress)
{
    LZ5F_errorCode_t errorCode = LZ5F_freeDecompressionContext(ress.dCtx);
    if (LZ5F_isError(errorCode)) EXM_THROW(69, "Error : can't free LZ5F context resource : %s", LZ5F_getErrorName(errorCode));
    free(ress.srcBuffer);
    free(ress.dstBuffer);
}


/* Compare n decoded bytes with the source file. */
static int LZ5IO_compareWithSource(FILE* fsrc, const void* decoded, size_t n)
{
    unsigned char buffer[64 KB];
    while (n) {
        size_t const chunk = (n > sizeof(buffer)) ? sizeof(buffer) : n;
        if (fread(buffer, 1, chunk, fsrc) != chunk) return -1;
        if (memcmp(buffer, decoded, chunk) != 0) return -1;
        decoded = (const char*)decoded + chunk;
        n -= chunk;
    }
    return 0;
}

/* Decode fcmp and compare the result byte for byte with srcName.
 * Returns 0 when identical, non-zero on any difference or error. */
static int LZ5IO_verifyAgainstSource(FILE* fcmp, const char* srcName)
{
    FILE* fsrc = fopen(srcName, "rb");
    dRess_t ress;
    unsigned long long skipped;
    int ok = 1;

    if (fsrc == NULL) return -1;
    ress = LZ5IO_createDResources();
    for (;;) {
        unsigned char magicBytes[MAGICNUMBER_SIZE];
        unsigned magic;
        LZ5F_errorCode_t next;
        size_t inSize, outSize;
        size_t r = fread(magicBytes, 1, MAGICNUMBER_SIZE, fcmp);
        if (r == 0) break;
        if (r != MAGICNUMBER_SIZE) { ok = 0; break; }
        magic = LZ5IO_readLE32(magicBytes);
        if (LZ5IO_isSkippableMagicNumber(magic)) {
            unsigned char sizeBytes[4];
            if (fread(sizeBytes, 1, 4, fcmp) != 4) { ok = 0; break; }
            skipped = 0;
            if (LZ5IO_skipBytes(fcmp, LZ5IO_readLE32(sizeBytes), &skipped)) { ok = 0; break; }
            continue;
        }
        if (magic != LZ5IO_MAGICNUMBER) { ok = 0; break; }

        inSize = MAGICNUMBER_SIZE;
        outSize = 0;
        next = LZ5F_decompress(ress.dCtx, ress.dstBuffer, &outSize, magicBytes, &inSize, NULL);
        if (LZ5F_isError(next)) { ok = 0; break; }
        if (outSize && LZ5IO_compareWithSource(fsrc, ress.dstBuffer, outSize)) { ok = 0; break; }

        while (next) {
            size_t readSize;
            size_t pos = 0;
            size_t decodedBytes = ress.dstBufferSize;
            if (next > ress.srcBufferSize) next = ress.srcBufferSize;
            readSize = fread(ress.srcBuffer, 1, next, fcmp);
            if (!readSize) { ok = 0; break; }
            while ((pos < readSize) || (decodedBytes == ress.dstBufferSize)) {
                size_t remaining = readSize - pos;
                decodedBytes = ress.dstBufferSize;
                next = LZ5F_decompress(ress.dCtx, ress.dstBuffer, &decodedBytes,
                                       (char*)(ress.srcBuffer) + pos, &remaining, NULL);
                if (LZ5F_isError(next)) { ok = 0; break; }
                pos += remaining;
                if (decodedBytes && LZ5IO_compareWithSource(fsrc, ress.dstBuffer, decodedBytes)) {
                    ok = 0;
                    break;
                }
                if (!next) break;
            }
            if (!ok) break;
        }
        if (!ok) break;
    }
    if (ok && fgetc(fsrc) != EOF) ok = 0;
    LZ5IO_freeDResources(ress);
    fclose(fsrc);
    return ok ? 0 : -1;
}


static unsigned long long LZ5IO_decompressLZ5F(dRess_t ress, FILE* srcFile, FILE* dstFile)
{
    unsigned long long filesize = 0;
    LZ5F_errorCode_t nextToLoad;
    unsigned storedSkips = 0;

    /* Init feed with magic number (already consumed from FILE*  sFile) */
    {
        size_t inSize = MAGICNUMBER_SIZE;
        size_t outSize= 0;
        LZ5IO_writeLE32(ress.srcBuffer, LZ5IO_MAGICNUMBER);
        nextToLoad = LZ5F_decompress(ress.dCtx, ress.dstBuffer, &outSize, ress.srcBuffer, &inSize, NULL);
        if (LZ5F_isError(nextToLoad)) EXM_THROW(62, "Header error : %s", LZ5F_getErrorName(nextToLoad));
    }

    /* Main Loop */
    for (;nextToLoad;)
    {
        size_t readSize;
        size_t pos = 0;
        size_t decodedBytes = ress.dstBufferSize;

        /* Read input */
        if (nextToLoad > ress.srcBufferSize) nextToLoad = ress.srcBufferSize;
        readSize = fread(ress.srcBuffer, 1, nextToLoad, srcFile);
        if (!readSize)
            break;   /* empty file or stream */

        while ((pos < readSize) || (decodedBytes == ress.dstBufferSize))   /* still to read, or still to flush */
        {
            /* Decode Input (at least partially) */
            size_t remaining = readSize - pos;
            decodedBytes = ress.dstBufferSize;
            nextToLoad = LZ5F_decompress(ress.dCtx, ress.dstBuffer, &decodedBytes, (char*)(ress.srcBuffer)+pos, &remaining, NULL);
            if (LZ5F_isError(nextToLoad)) EXM_THROW(66, "Decompression error : %s", LZ5F_getErrorName(nextToLoad));
            pos += remaining;

            if (decodedBytes)
            {
                /* Write Block */
                filesize += decodedBytes;
                if (g_maxOutput != 0 && filesize > g_maxOutput)
                    EXM_THROW(1, "Decoded size exceeds --max-output");
                DISPLAYUPDATE(2, "\rDecompressed : %u MB  ", (unsigned)(filesize>>20));
                storedSkips = LZ5IO_fwriteSparse(dstFile, ress.dstBuffer, decodedBytes, storedSkips);
            }

            if (!nextToLoad) break;
        }
    }

    LZ5IO_fwriteSparseEnd(dstFile, storedSkips);

    if (nextToLoad!=0)
        EXM_THROW(67, "Unfinished stream");

    return filesize;
}


#define PTSIZE  (64 KB)
#define PTSIZET (PTSIZE / sizeof(size_t))
static unsigned long long LZ5IO_passThrough(FILE* finput, FILE* foutput, unsigned char MNstore[MAGICNUMBER_SIZE])
{
	size_t buffer[PTSIZET];
    size_t read = 1, sizeCheck;
    unsigned long long total = MAGICNUMBER_SIZE;
    unsigned storedSkips = 0;

    sizeCheck = fwrite(MNstore, 1, MAGICNUMBER_SIZE, foutput);
    if (sizeCheck != MAGICNUMBER_SIZE) EXM_THROW(50, "Pass-through write error");

    while (read)
    {
        read = fread(buffer, 1, PTSIZE, finput);
        total += read;
        storedSkips = LZ5IO_fwriteSparse(foutput, buffer, read, storedSkips);
    }

    LZ5IO_fwriteSparseEnd(foutput, storedSkips);
    return total;
}


#define ENDOFSTREAM ((unsigned long long)-1)
static unsigned g_magicRead = 0;
static unsigned long long selectDecoder(dRess_t ress, FILE* finput, FILE* foutput)
{
    unsigned char MNstore[MAGICNUMBER_SIZE];
    unsigned magicNumber, size;
    int errorNb;
    size_t nbReadBytes;
    static unsigned nbCalls = 0;

    /* init */
    nbCalls++;

    /* Check Archive Header */
    if (g_magicRead)
    {
      magicNumber = g_magicRead;
      g_magicRead = 0;
    }
    else
    {
      nbReadBytes = fread(MNstore, 1, MAGICNUMBER_SIZE, finput);
      if (nbReadBytes==0) return ENDOFSTREAM;                  /* EOF */
      if (nbReadBytes != MAGICNUMBER_SIZE) EXM_THROW(40, "Unrecognized header : Magic Number unreadable");
      magicNumber = LZ5IO_readLE32(MNstore);   /* Little Endian format */
    }
    if (LZ5IO_isSkippableMagicNumber(magicNumber)) magicNumber = LZ5IO_SKIPPABLE0;  /* fold skippable magic numbers */

    switch(magicNumber)
    {
    case LZ5IO_MAGICNUMBER:
        return LZ5IO_decompressLZ5F(ress, finput, foutput);
    case LZ5IO_SKIPPABLE0:
        DISPLAYLEVEL(4, "Skipping detected skippable area \n");
        nbReadBytes = fread(MNstore, 1, 4, finput);
        if (nbReadBytes != 4) EXM_THROW(42, "Stream error : skippable size unreadable");
        size = LZ5IO_readLE32(MNstore);     /* Little Endian format */
        /* stdin may be a pipe, where MSVC's fseek() reports success without skipping ;
         * and fseek() takes a long, 32 bits on Windows : seek only files, by sizes it can hold */
        errorNb = ((finput == stdin) || (size > 0x7FFFFFFFU)) ? -1 : fseek(finput, (long)size, SEEK_CUR);
        if (errorNb != 0)   /* read the area and drop it */
        {
            while (size > 0)
            {
                size_t const toRead = (size > ress.srcBufferSize) ? ress.srcBufferSize : size;
                if (fread(ress.srcBuffer, 1, toRead, finput) != toRead)
                    EXM_THROW(43, "Stream error : cannot skip skippable area");
                size -= (unsigned)toRead;
            }
        }
        return selectDecoder(ress, finput, foutput);
    EXTENDED_FORMAT;
    default:
        if (nbCalls == 1)   /* just started */
        {
            /* -f copies data that is not lz5 through unchanged, but a test must not pass it */
            if (g_overwrite && !g_testOnly)
                return LZ5IO_passThrough(finput, foutput, MNstore);
            EXM_THROW(44,"Unrecognized header : file cannot be decoded");   /* Wrong magic number at the beginning of 1st stream */
        }
        DISPLAYLEVEL(2, "Stream followed by unrecognized data\n");
        return ENDOFSTREAM;
    }
}


static int LZ5IO_decompressFile_extRess(dRess_t ress, const char* input_filename, const char* output_filename)
{
    unsigned long long filesize = 0, decodedSize=0;
    FILE* finput;
    FILE* foutput;


    if (g_dryRun) {
        DISPLAYLEVEL(2, "would decompress %s -> %s\n", input_filename, output_filename);
        return 0;
    }
    if (strcmp(input_filename, stdinmark))
        LZ5IO_checkDecodeLimits(input_filename);

    /* Init */
    if (LZ5IO_getFiles(input_filename, output_filename, &finput, &foutput))
        return 1;

    /* sparse file */
    if (g_sparseFileSupport) { SET_SPARSE_FILE_MODE(foutput); }
    g_testOnly = !strcmp(output_filename, nulmark);

    /* Loop over multiple streams */
    do
    {
        decodedSize = selectDecoder(ress, finput, foutput);
        if (decodedSize != ENDOFSTREAM)
            filesize += decodedSize;
    } while (decodedSize != ENDOFSTREAM);

    /* Final Status */
    DISPLAYLEVEL(2, "\r%79s\r", "");
    if (g_displayLevel >= 2) DISPLAY("%s", LZ5IO_colorResult());
    DISPLAYLEVEL(2, "Successfully decoded %llu bytes \n", filesize);
    if (g_displayLevel >= 2) DISPLAY("%s", LZ5IO_colorReset());

    /* Close (output is flushed, synced and renamed into place) */
    fclose(finput);
    if (LZ5IO_closeOutput(foutput, output_filename, 1))
        EXM_THROW(35, "Write error : cannot finalize %s", output_filename);

    return 0;
}


int LZ5IO_decompressFilename(const char* input_filename, const char* output_filename)
{
    dRess_t ress;
    clock_t start, end;
    int missingFiles = 0;

    start = clock();

    ress = LZ5IO_createDResources();
    missingFiles += LZ5IO_decompressFile_extRess(ress, input_filename, output_filename);
    LZ5IO_freeDResources(ress);

    end = clock();
    if (end==start) end=start+1;
    {
        double seconds = (double)(end - start)/CLOCKS_PER_SEC;
        DISPLAYLEVEL(4, "Done in %.2f sec  \n", seconds);
    }

    return missingFiles;
}


#define MAXSUFFIXSIZE 8
int LZ5IO_decompressMultipleFilenames(const char** inFileNamesTable, int ifntSize, const char* suffix)
{
    int i;
    volatile int skippedFiles = 0;
    volatile int missingFiles = 0;
    char* volatile outFileName = (char*)malloc(FNSPACE);
    volatile size_t ofnSize = FNSPACE;
    const size_t suffixSize = strlen(suffix);
    const char* suffixPtr;
    dRess_t ress;

	if (outFileName==NULL) exit(1);   /* not enough memory */
    ress = LZ5IO_createDResources();

    for (i=0; i<ifntSize; i++)
    {
        size_t ifnSize = strlen(inFileNamesTable[i]);
        if (ifnSize <= suffixSize)
        {
            DISPLAYLEVEL(1, "File extension doesn't match expected LZ5_EXTENSION (%4s); will not process file: %s\n", suffix, inFileNamesTable[i]);
            skippedFiles++;
            continue;
        }
        suffixPtr = inFileNamesTable[i] + ifnSize - suffixSize;
        if (ofnSize <= ifnSize-suffixSize+1) { free(outFileName); ofnSize = ifnSize + 20; outFileName = (char*)malloc(ofnSize); if (outFileName==NULL) exit(1); }
        if (strcmp(suffixPtr, suffix) != 0)
        {
            DISPLAYLEVEL(1, "File extension doesn't match expected LZ5_EXTENSION (%4s); will not process file: %s\n", suffix, inFileNamesTable[i]);
            skippedFiles++;
            continue;
        }
        memcpy(outFileName, inFileNamesTable[i], ifnSize - suffixSize);
        outFileName[ifnSize-suffixSize] = '\0';

        if (g_outputDir != NULL) {
            char* const joined = LZ5IO_joinDirPath(g_outputDir, outFileName);
            if (joined == NULL) exit(1);
            free(outFileName);
            outFileName = joined;
            ofnSize = strlen(joined) + 1;
        }

        if (setjmp(g_fileErrorJmp) == 0) {
            g_catchFileErrors = 1;
            missingFiles += LZ5IO_decompressFile_extRess(ress, inFileNamesTable[i], outFileName);
            g_catchFileErrors = 0;
        } else {
            g_catchFileErrors = 0;
            missingFiles++;
            (void)LZ5F_freeDecompressionContext(ress.dCtx);
            if (LZ5F_isError(LZ5F_createDecompressionContext(&ress.dCtx, LZ5F_VERSION))) {
                LZ5IO_freeDResources(ress);
                free(outFileName);
                return missingFiles + skippedFiles;
            }
        }
    }

    LZ5IO_freeDResources(ress);
    free(outFileName);
    return missingFiles + skippedFiles;
}
