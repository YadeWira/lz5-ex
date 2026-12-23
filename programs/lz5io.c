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
#include <errno.h>     /* errno, EEXIST */
#include <time.h>      /* clock */
#include <sys/types.h> /* stat64 */
#include <sys/stat.h>  /* stat64 */
#include "lz5io.h"
#include "lz5.h"       /* still required for legacy format */
#include "lz5hc.h"     /* still required for legacy format */
#include "lz5frame.h"
#include "xxhash.h"    /* header checksum for list/info */

#if defined(_WIN32)
#  include <windows.h>   /* MoveFileExA, GetFileInformationByHandle */
#  include <io.h>        /* _commit, _fileno, _open_osfhandle */
#  include <process.h>   /* _getpid */
#  include <stdint.h>   /* intptr_t */
#else
#  include <unistd.h>    /* fsync, close */
#  include <fcntl.h>     /* open, AT_FDCWD */
#  include <dirent.h>    /* --clean-temps */
#  if defined(__linux__)
#    include <sys/syscall.h>   /* SYS_renameat2 */
#    ifndef RENAME_NOREPLACE
#      define RENAME_NOREPLACE (1U << 0)
#    endif
#  endif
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

static const unsigned refreshRate = 100;   /* ms between two progress lines; the standard asks for at least 100 */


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
static FILE* g_pendingInput = NULL;     /* input stream open for the current file */
static FILE* g_pendingOutput = NULL;    /* direct output stream open for the current file */
static char* g_resolvedDst = NULL;      /* symlink target of the current destination */
static int g_forceTestOnly = 0;        /* t: never write, whatever the output name */
static int g_overwriteCurrent = 0;     /* the prompt was answered yes for this file only */
static unsigned long long g_decodedSoFar = 0;   /* bytes decoded by the previous frames of this file */
static int g_quietExplicit = 0;        /* -q was given: the notices stay silent too */
static unsigned long long g_verifyStdoutWritten = 0;
static jmp_buf g_fileErrorJmp;          /* per-file recovery in multiple mode */
static int g_catchFileErrors = 0;

static long LZ5IO_getpid(void)
{
#if defined(_WIN32)
    return (long)_getpid();
#else
    return (long)getpid();
#endif
}

#if defined(_WIN32)
static void LZ5IO_warnNoVT(void)
{
    static int warned = 0;
    if (!warned) { warned = 1; DISPLAY("lz5: this console has no virtual terminal support: output is plain\n"); }
}
#endif

static void LZ5IO_discardTempFile(void)
{
    if (g_pendingInput != NULL && g_pendingInput != stdin) {
        fclose(g_pendingInput);
    }
    g_pendingInput = NULL;
    if (g_pendingOutput != NULL && g_pendingOutput != stdout) {
        if (g_pendingOutput == g_verifyStdoutFile) g_verifyStdoutFile = NULL;
        fclose(g_pendingOutput);
    }
    g_pendingOutput = NULL;
    if (g_tempOutputFile != NULL) {
        /* Windows cannot remove an open file: close it first. */
        fclose(g_tempOutputFile);
        g_tempOutputFile = NULL;
    }
    if (g_tempFileName != NULL) {
        char* const doomed = g_tempFileName;
        g_tempFileName = NULL;   /* a signal handler must never see a freed pointer */
        remove(doomed);
        free(doomed);
    }
    { char* const r = g_resolvedDst; g_resolvedDst = NULL; free(r); }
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

#if defined(_WIN32)
/* Ctrl+C, Ctrl+Break and closing the console window do not always reach
 * signal(SIGINT): remove the pending temporary here too, then let Windows
 * end the process the usual way. */
static BOOL WINAPI LZ5IO_consoleCtrlHandler(DWORD type)
{
    (void)type;
    if (g_tempFileName != NULL) DeleteFileA(g_tempFileName);
    return FALSE;
}
#endif

static void LZ5IO_installSignalHandlers(void)
{
    static const int signals[] = { SIGINT, SIGTERM
#if !defined(_WIN32)
        , SIGHUP, SIGPIPE
#ifdef SIGXFSZ
        , SIGXFSZ   /* file size limit (ulimit -f): leave no temporary behind */
#endif
#endif
    };
    static int done = 0;
    size_t i;
    if (done) return;
    done = 1;
    for (i = 0; i < sizeof(signals) / sizeof(signals[0]); i++)
        (void)signal(signals[i], LZ5IO_signalHandler);
#if defined(_WIN32)
    (void)SetConsoleCtrlHandler(LZ5IO_consoleCtrlHandler, TRUE);
#endif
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
            && !SetConsoleMode(h, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING)) { if (g_colorMode == 1) LZ5IO_warnNoVT(); return 0; }
    }
#endif
    return 1;
}

static int LZ5IO_progressEnabled(void)
{
    const char* term;
    if (g_progressMode == 2) return 0;      /* --progress=never */
    if (g_quietExplicit) return 0;          /* -q always wins */
    if (g_progressMode == 1) return 1;      /* --progress=always: also when stderr is redirected or the level is low */
    if (g_displayLevel <= 1) return 0;
    term = getenv("TERM");
    if (term != NULL && !strcmp(term, "dumb")) return 0;
    return LZ5IO_streamIsTTY(stderr);
}

/* Progress. A line is written only when both limits are met: at least 100 ms
 * since the previous one and at least 1% more of the total (when the total is
 * known). On a terminal: a bar with percentage and ETA, or a spinner when the
 * total is unknown. With stderr redirected: plain spaced lines, no control
 * characters, at most one per second. Always stderr, never stdout. */
static unsigned long long g_progressTotal = 0;   /* 0: unknown (stdin, pipe) */
static unsigned long long g_progressStartMs = 0;
static unsigned long long g_progressLastMs = 0;
static unsigned g_progressLastPct = 0;
static unsigned g_progressSpin = 0;
static int g_progressShown = 0;               /* a progress line is on the terminal */
static unsigned long long g_progressDone = 0;  /* input bytes consumed so far */

static unsigned long long LZ5IO_nowMs(void)
{
#if defined(_WIN32)
    return (unsigned long long)GetTickCount();
#elif defined(CLOCK_MONOTONIC)
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0)
        return (unsigned long long)ts.tv_sec * 1000ULL + (unsigned long long)(ts.tv_nsec / 1000000);
    return (unsigned long long)clock() * 1000ULL / CLOCKS_PER_SEC;
#else
    return (unsigned long long)clock() * 1000ULL / CLOCKS_PER_SEC;
#endif
}

static unsigned LZ5IO_progressPercent(unsigned long long done)
{
    if (g_progressTotal == 0) return 0;
    if (done >= g_progressTotal) return 100;
    return (unsigned)((double)done * 100.0 / (double)g_progressTotal);   /* 0..99 */
}

static void LZ5IO_formatEta(char* out, size_t size, double seconds)
{
    unsigned long s, m, h;
    if (!(seconds >= 0.0) || seconds > 359999.0) { snprintf(out, size, "--:--"); return; }
    s = (unsigned long)seconds; m = s / 60; s %= 60; h = m / 60; m %= 60;
    if (h) snprintf(out, size, "%lu:%02lu:%02lu", h, m, s);
    else snprintf(out, size, "%lu:%02lu", m, s);
}

static void LZ5IO_progressStart(unsigned long long total)
{
    g_progressTotal = total;
    g_progressStartMs = LZ5IO_nowMs();
    g_progressLastMs = g_progressStartMs;
    g_progressLastPct = 0;
    g_progressSpin = 0;
    g_progressShown = 0;
    g_progressDone = 0;
}

static void LZ5IO_progressTick(const char* what, unsigned long long done)
{
    unsigned long long const now = LZ5IO_nowMs();
    int const tty = LZ5IO_streamIsTTY(stderr);
    unsigned pct = 0;

    if (!LZ5IO_progressEnabled()) return;
    {   /* both limits, always: at least 100 ms since the last line and at least 1% more */
        if (now - g_progressLastMs <= refreshRate) return;
        if (g_progressTotal != 0) {
            pct = LZ5IO_progressPercent(done);
            if (pct < g_progressLastPct + 1) return;
        }
    }
    g_progressLastMs = now;
    if (g_progressTotal != 0) {
        pct = LZ5IO_progressPercent(done);
        g_progressLastPct = pct;
    }

    if (tty) {
        if (g_progressTotal != 0) {
            char bar[25];
            char eta[32];   /* "99:59:59" at most, with room to spare for the compiler's range analysis */
            int i;
            int const filled = (int)((pct * 24) / 100);
            double const elapsed = (double)(now - g_progressStartMs);
            double const left = (done < g_progressTotal) ? (double)(g_progressTotal - done) : 0.0;
            for (i = 0; i < 24; i++) bar[i] = (i < filled) ? '#' : ((i == filled && pct < 100) ? '>' : '-');
            bar[24] = '\0';
            LZ5IO_formatEta(eta, sizeof(eta), (done > 0) ? elapsed * left / (double)done / 1000.0 : -1.0);
            fprintf(stderr, "\r%-11s [%s] %3u%%  %llu/%llu KB  ETA %s  ",
                    what, bar, pct, done >> 10, g_progressTotal >> 10, eta);
        } else {
            fprintf(stderr, "\r%-11s %llu KB %c  ", what, done >> 10, "|/-\\"[g_progressSpin++ & 3]);
        }
    } else if (g_progressTotal != 0) {
        fprintf(stderr, "%s %llu/%llu KB (%u%%)\n", what, done >> 10, g_progressTotal >> 10, pct);
    } else {
        fprintf(stderr, "%s %llu KB\n", what, done >> 10);
    }
    if (tty) g_progressShown = 1;
    fflush(stderr);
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
int LZ5IO_setTestOnly(int enable) { g_forceTestOnly = (enable != 0); return g_forceTestOnly; }
int LZ5IO_setQuietExplicit(int enable) { g_quietExplicit = (enable != 0); return g_quietExplicit; }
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

/* <dst>.lz5tmp.<pid>.XXXXXX ; *pidOut receives the pid (0 when unreadable) */
static int LZ5IO_isTempName(const char* name, long* pidOut)
{
    const char* p = strstr(name, ".lz5tmp.");
    char* end = NULL;
    long pid;
    size_t i;
    if (pidOut != NULL) *pidOut = 0;
    if (p == NULL) return 0;
    p += 8;
    pid = strtol(p, &end, 10);
    if (end == p || *end != '.' || pid <= 0) return 0;
    if (strlen(end + 1) != 6) return 0;
    for (i = 0; i < 6; i++)
        if (!isalnum((unsigned char)end[1 + i])) return 0;
    if (pidOut != NULL) *pidOut = pid;
    return 1;
}

static int LZ5IO_processIsAlive(long pid)
{
#if defined(_WIN32)
    /* PROCESS_QUERY_INFORMATION, not the LIMITED variant: the latter does not
     * exist on Windows XP. When the process cannot be queried at all, assume
     * it is alive: keeping a temporary is harmless, deleting a live one is not. */
    HANDLE h = OpenProcess(PROCESS_QUERY_INFORMATION, FALSE, (DWORD)pid);
    DWORD code = 0;
    int alive;
    /* No such process: dead. Anything else (access denied): assume it is alive,
     * keeping a temporary is harmless, deleting a live one is not. */
    if (h == NULL) return GetLastError() != ERROR_INVALID_PARAMETER;
    alive = !GetExitCodeProcess(h, &code) || (code == STILL_ACTIVE);
    CloseHandle(h);
    return alive;
#else
    if (pid <= 0) return 0;
    if (kill((pid_t)pid, 0) == 0) return 1;
    return errno == EPERM;   /* it exists, it is just not ours to signal */
#endif
}

/* Remove stale temporaries of this project (regular files, older than 1 h). */
int LZ5IO_cleanTemps(const char* dir)
{
    const char* directory = (dir != NULL) ? dir : ".";
    int removed = 0;
    long pid = 0;
#if defined(_WIN32)
    char pattern[4096];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    snprintf(pattern, sizeof(pattern), "%s\\*.lz5tmp.*", directory);
    h = FindFirstFileA(pattern, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            char path[4096];
            struct _stat64 st;
            if (!LZ5IO_isTempName(fd.cFileName, &pid)) continue;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            if (snprintf(path, sizeof(path), "%s\\%s", directory, fd.cFileName) >= (int)sizeof(path)) continue;
            if (_stat64(path, &st) == 0
                && ((st.st_mode & _S_IFMT) == _S_IFREG)
                && (time(NULL) - st.st_mtime >= 3600)
                && !LZ5IO_processIsAlive(pid)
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
        if (!LZ5IO_isTempName(entry->d_name, &pid)) continue;
        if (snprintf(path, sizeof(path), "%s/%s", directory, entry->d_name) >= (int)sizeof(path)) continue;
        if (lstat(path, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        if (time(NULL) - st.st_mtime < 3600) continue;
        if (LZ5IO_processIsAlive(pid)) continue;   /* a run that is still going */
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
    DISPLAYLEVEL(1, "lz5: Error %i : ", error);                                \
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
        else if (c < 0x80) putchar(c);
        else {   /* keep the output valid UTF-8 (RFC 3629): anything else becomes U+FFFD */
            size_t need = 0, k;
            unsigned char lo = 0x80, hi = 0xBF;   /* what the first continuation byte may be */
            int ok = 1;
            if (c >= 0xC2 && c <= 0xDF) need = 1;
            else if (c == 0xE0) { need = 2; lo = 0xA0; }                      /* no overlong forms */
            else if (c == 0xED) { need = 2; hi = 0x9F; }                      /* no surrogates */
            else if ((c >= 0xE1 && c <= 0xEC) || (c >= 0xEE && c <= 0xEF)) need = 2;
            else if (c == 0xF0) { need = 3; lo = 0x90; }
            else if (c >= 0xF1 && c <= 0xF3) need = 3;
            else if (c == 0xF4) { need = 3; hi = 0x8F; }                      /* nothing above U+10FFFF */
            else ok = 0;
            if (ok) {
                unsigned char const c1 = (unsigned char)s[1];
                if (c1 < lo || c1 > hi) ok = 0;
                for (k = 2; ok && k <= need; k++) if (((unsigned char)s[k] & 0xC0) != 0x80) ok = 0;
            }
            if (ok) { for (k = 0; k <= need; k++) putchar((unsigned char)s[k]); s += need; }
            else printf("\\ufffd");
        }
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

    if (fread(buffer + 4, 1, 2, f) != 2) return -1;
    *consumed += 2;
    flg = buffer[4];
    bd = buffer[5];
    if ((flg & 0x03) || (bd & 0x8F)) return -1;   /* reserved bits set */
    fi->version = (flg >> 6) & 3;
    if (fi->version != 1) return -1;   /* spec: only 01 can be decoded */
    fi->blockIndep = (flg >> 5) & 1;
    fi->blockChecksum = (flg >> 4) & 1;
    if (fi->blockChecksum) return -1;   /* the decoder does not support block checksums: list/info must not call the frame valid */
    fi->contentChecksum = (flg >> 2) & 1;
    fi->blockSizeID = (bd >> 4) & 7;
    if (fi->blockSizeID < 1 || fi->blockSizeID > 7) return -1;
    {
        size_t hdrLen = 6;   /* magic + FLG + BD, without the checksum byte */
        if (flg & 0x08) {   /* content size present */
            if (fread(buffer + 6, 1, 8, f) != 8) return -1;
            *consumed += 8;
            fi->hasContentSize = 1;
            fi->contentSize = LZ5IO_readLE64v(buffer + 6);
            hdrLen += 8;
        }
        if (fread(buffer + hdrLen, 1, 1, f) != 1) return -1;   /* header checksum */
        *consumed += 1;
        /* the decoder rejects a wrong header checksum: list/info must not call the frame valid */
        if ((unsigned char)(XXH32(buffer + 4, hdrLen - 4, 0) >> 8) != buffer[hdrLen]) return -1;
    }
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

int LZ5IO_listFileName(const char* fileName, int json)
{
    FILE* f = fopen(fileName, "rb");
    unsigned long long consumed = 0;
    int frame = 0;
    int status = 0;

    if (f == NULL) {
        DISPLAYLEVEL(1, "lz5: cannot open %s\n", fileName);
        return 1;
    }
    for (;;) {
        LZ5IO_frameInfo_t fi;
        unsigned long long const start = consumed;
        int const r = LZ5IO_readFrameHeader(f, &fi, &consumed);
        if (r == 0) {
            if (ferror(f)) {   /* a directory, for one: fread() fails at once */
                DISPLAYLEVEL(1, "lz5: %s: cannot read\n", fileName);
                status = 1;
            }
            break;
        }
        if (r == 2) {
            DISPLAYLEVEL(1, "lz5: %s: not an LZ5 stream\n", fileName);
            status = 1;
            break;
        }
        if (r < 0) {
            DISPLAYLEVEL(1, "lz5: %s: truncated, invalid or unsupported LZ5 frame\n", fileName);
            status = 1;
            break;
        }
        frame++;
        if (fi.isSkippable) {
            if (LZ5IO_skipBytes(f, fi.contentSize, &consumed)) {
                DISPLAYLEVEL(1, "lz5: %s: truncated skippable frame\n", fileName);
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
            DISPLAYLEVEL(1, "lz5: %s: truncated block in frame %d\n", fileName, frame);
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
    if (fflush(stdout) != 0 || ferror(stdout)) { DISPLAYLEVEL(1, "lz5: write error on standard output\n"); status = 1; }
    return status;
}

/* What the frame decoder allocates for this frame: input block + output buffer
 * (+ 2 x 64 KB dictionary when blocks are linked). --max-memory compares the
 * declared block size, not this total. */
static unsigned long long LZ5IO_decodeMemory(unsigned blockSizeID, int blockIndep)
{
    return 2 * LZ5IO_getBlockSizeBytes(blockSizeID) + (blockIndep ? 0 : 128 KB);
}

static int LZ5IO_stdoutResult(int rc)
{
    if (fflush(stdout) != 0 || ferror(stdout)) { DISPLAYLEVEL(1, "lz5: write error on standard output\n"); return 1; }
    return rc;
}

int LZ5IO_infoFileName(const char* fileName, int json)
{
    FILE* f = fopen(fileName, "rb");
    LZ5IO_frameInfo_t fi;
    unsigned long long consumed = 0;
    int r;

    if (f == NULL) {
        DISPLAYLEVEL(1, "lz5: cannot open %s\n", fileName);
        return 1;
    }
    r = LZ5IO_readFrameHeader(f, &fi, &consumed);
    {   int const readError = ferror(f);
        fclose(f);
        if (readError) {   /* a directory, for one: fread() fails at once */
            DISPLAYLEVEL(1, "lz5: %s: cannot read\n", fileName);
            return 1;
        }
    }
    if (r == 0 || r == 2) {
        if (json) {
            printf("{\"file\":"); LZ5IO_printJsonString(fileName);
            printf(",\"lz5\":false}\n");
        } else {
            printf("%s: not an LZ5 stream\n", fileName);
        }
        return LZ5IO_stdoutResult(0);
    }
    if (r < 0) {
        DISPLAYLEVEL(1, "lz5: %s: truncated, invalid or unsupported LZ5 frame header\n", fileName);
        return 1;
    }
    if (fi.isSkippable) {
        if (json) {
            printf("{\"file\":"); LZ5IO_printJsonString(fileName);
            printf(",\"lz5\":true,\"skippable\":true,\"skippable_bytes\":%llu}\n", fi.contentSize);
        } else {
            printf("%s: LZ5 skippable frame, %llu bytes\n", fileName, fi.contentSize);
        }
        return LZ5IO_stdoutResult(0);
    }
    if (json) {
        printf("{\"file\":"); LZ5IO_printJsonString(fileName);
        printf(",\"lz5\":true,\"skippable\":false,\"version\":%u,\"block_size_id\":%u,\"block_size\":%llu,"
               "\"block_independent\":%s,\"block_checksum\":%s,\"content_checksum\":%s,\"content_size\":",
               fi.version, fi.blockSizeID, LZ5IO_getBlockSizeBytes(fi.blockSizeID),
               fi.blockIndep ? "true" : "false",
               fi.blockChecksum ? "true" : "false",
               fi.contentChecksum ? "true" : "false");
        if (fi.hasContentSize) printf("%llu", fi.contentSize);
        else printf("null");
        printf(",\"decode_memory\":%llu}\n", LZ5IO_decodeMemory(fi.blockSizeID, fi.blockIndep));
    } else {
        printf("%s: LZ5 frame, version %u, block size %u (%llu KB), %s blocks, "
               "block checksum %s, content checksum %s, content size ",
               fileName, fi.version, fi.blockSizeID,
               LZ5IO_getBlockSizeBytes(fi.blockSizeID) >> 10,
               fi.blockIndep ? "independent" : "linked",
               fi.blockChecksum ? "on" : "off",
               fi.contentChecksum ? "xxh32" : "none");
        if (fi.hasContentSize) printf("%llu", fi.contentSize);
        else printf("unknown");
        printf(", decode memory about %llu KB\n", LZ5IO_decodeMemory(fi.blockSizeID, fi.blockIndep) >> 10);
    }
    return LZ5IO_stdoutResult(0);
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
    /* <dst>.lz5tmp.<pid>.XXXXXX : the marker keeps --clean-temps away from other
     * programs' temporaries, the pid lets it skip a run that is still alive. */
    char suffix[40];
    size_t const dstLen = strlen(dstName);
    int const suffixLen = snprintf(suffix, sizeof(suffix), ".lz5tmp.%ld.XXXXXX", LZ5IO_getpid());
    char* tempName;
    size_t nameLen;
    FILE* f = NULL;
    if (suffixLen < 0 || (size_t)suffixLen >= sizeof(suffix)) return NULL;
    if (dstLen + (size_t)suffixLen <= 250) {
        nameLen = dstLen + (size_t)suffixLen;
        tempName = (char*)malloc(nameLen + 1);
        if (tempName == NULL) return NULL;
        memcpy(tempName, dstName, dstLen);
        memcpy(tempName + dstLen, suffix, (size_t)suffixLen + 1);
    } else {
        /* the name would not fit in a file name (255 bytes, or MAX_PATH on
         * Windows): keep the directory, drop the base name: .lz5tmp.<pid>.XXXXXX */
        const char* sep = NULL;
        const char* p;
        size_t dirLen;
        for (p = dstName; *p; p++) if (*p == '/' || *p == '\\') sep = p;
        dirLen = (sep != NULL) ? (size_t)(sep - dstName) + 1 : 0;
        nameLen = dirLen + 1 + (size_t)suffixLen;
        tempName = (char*)malloc(nameLen + 1);
        if (tempName == NULL) return NULL;
        memcpy(tempName, dstName, dirLen);
        tempName[dirLen] = '.';
        memcpy(tempName + dirLen + 1, suffix, (size_t)suffixLen + 1);
    }
    LZ5IO_installSignalHandlers();
    g_tempFileName = tempName;   /* registered before creation: a signal cannot leak it */
#if defined(_WIN32)
    if (_mktemp_s(tempName, nameLen + 1) == 0) {
        /* Create it exclusively (never follow or truncate a name someone else
         * planted) and share delete access, so that Ctrl+C can remove it while
         * it is still open: the CRT's _sopen_s() does not share deletion. */
        HANDLE const h = CreateFileA(tempName, GENERIC_WRITE,
                                     FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                     NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h != INVALID_HANDLE_VALUE) {
            int const fd = _open_osfhandle((intptr_t)h, _O_WRONLY | _O_BINARY);
            if (fd >= 0) f = _fdopen(fd, "wb");
            if (f == NULL) { if (fd >= 0) _close(fd); else CloseHandle(h); }
        }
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


/* Open a file for reading, sharing deletion on Windows: the temporary must
 * stay removable while it is being verified (Ctrl+C, Ctrl+Break, closing the
 * console window). The CRT's fopen() does not share deletion, so a signal
 * that arrives during the verification used to leave the temporary behind. */
static FILE* LZ5IO_openForVerify(const char* name)
{
#if defined(_WIN32)
    HANDLE const h = CreateFileA(name, GENERIC_READ,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                 NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    int fd;
    FILE* f;
    if (h == INVALID_HANDLE_VALUE) return NULL;
    fd = _open_osfhandle((intptr_t)h, _O_RDONLY | _O_BINARY);
    if (fd < 0) { CloseHandle(h); return NULL; }
    f = _fdopen(fd, "rb");
    if (f == NULL) _close(fd);
    return f;
#else
    return fopen(name, "rb");
#endif
}

/* Close an output stream. For file outputs the data went to a temporary,
 * which is flushed, synced and renamed into place only if success is set. */
#if !defined(_WIN32)
/* rename() that fails with EEXIST instead of replacing the destination:
 * 0 on success, EEXIST when the name is taken, another errno on failure. */
static int LZ5IO_renameNoReplace(const char* from, const char* to)
{
#if defined(__linux__) && defined(SYS_renameat2)
    if (syscall(SYS_renameat2, AT_FDCWD, from, AT_FDCWD, to, RENAME_NOREPLACE) == 0) return 0;
    if (errno == EEXIST) return EEXIST;
    if (errno != EINVAL && errno != ENOSYS) return errno;   /* otherwise the filesystem has no such call */
#elif defined(__APPLE__)
    if (renamex_np(from, to, RENAME_EXCL) == 0) return 0;
    if (errno == EEXIST) return EEXIST;
    if (errno != ENOTSUP && errno != ENOSYS) return errno;
#endif
    {   /* last resort, on a filesystem with neither hard links nor a no-replace
         * rename: look first. A file created between the look and the rename
         * can still be replaced; that is the best such a filesystem allows. */
        struct stat st;
        if (lstat(to, &st) == 0) return EEXIST;
        if (errno != ENOENT) return errno;
        if (rename(from, to) != 0) return errno;
        return 0;
    }
}
#endif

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
                if (ok && (fflush(stdout) != 0 || ferror(stdout))) ok = 0;
            }
            g_verifyStdoutFile = NULL;
            if (g_pendingOutput == f) g_pendingOutput = NULL;
            fclose(f);
            return (ok == 1) ? 0 : ((ok == 2) ? 2 : 1);   /* 2: exceeds --verify-max; anything else: error */
        }
        {
            int const rc = fclose(f);   /* stdout or direct device/FIFO */
            if (g_pendingOutput == f) g_pendingOutput = NULL;
            return rc;
        }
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
        FILE* verifyFile = LZ5IO_openForVerify(g_tempFileName);
        if (verifyFile == NULL) {
            success = 0;
        } else {
            int const verifyResult = LZ5IO_verifyAgainstSource(verifyFile, g_verifySource);
            fclose(verifyFile);
            if (verifyResult != 0) {
                DISPLAYLEVEL(1, "lz5: verification failed: decoded output differs from %s\n", g_verifySource);
                success = 0;
            }
        }
    }

    if (!success) {
        LZ5IO_discardTempFile();
        return 1;
    }
    {
        const char* const finalName = (g_resolvedDst != NULL) ? g_resolvedDst : dstName;
#if defined(_WIN32)
        /* without -f the final name must not exist yet: no REPLACE_EXISTING */
        DWORD const flags = ((g_overwrite || g_overwriteCurrent) ? MOVEFILE_REPLACE_EXISTING : 0) | MOVEFILE_WRITE_THROUGH;
        if (!MoveFileExA(g_tempFileName, finalName, flags)) {
            DWORD const err = GetLastError();
            if (!(g_overwrite || g_overwriteCurrent)
                && (err == ERROR_ALREADY_EXISTS || err == ERROR_FILE_EXISTS)) {
                DISPLAYLEVEL(1, "lz5: %s already exists\n", finalName);
                LZ5IO_discardTempFile();
                return 11;
            }
            LZ5IO_discardTempFile();
            return 1;
        }
#else
        {   /* keep the mode of the file being replaced (the temporary is 0666 & ~umask) */
            struct stat st;
            if (stat(finalName, &st) == 0 && S_ISREG(st.st_mode)) (void)chmod(g_tempFileName, st.st_mode & 07777);
        }
        if (g_overwrite || g_overwriteCurrent) {
            if (rename(g_tempFileName, finalName) != 0) { LZ5IO_discardTempFile(); return 1; }
        } else if (link(g_tempFileName, finalName) == 0) {
            (void)remove(g_tempFileName);   /* no-replace: link() would have failed with EEXIST */
        } else {   /* no hard links on this filesystem: a rename that refuses an existing name */
            int const r = LZ5IO_renameNoReplace(g_tempFileName, finalName);
            if (r == EEXIST) {
                DISPLAYLEVEL(1, "lz5: %s already exists\n", finalName);
                LZ5IO_discardTempFile();
                return 11;
            }
            if (r != 0) { LZ5IO_discardTempFile(); return 1; }
        }
        if (!g_noSync) LZ5IO_syncDir(finalName);
#endif
        { char* const done = g_tempFileName; g_tempFileName = NULL; free(done); }
        { char* const r = g_resolvedDst; g_resolvedDst = NULL; free(r); }
    }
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


#if defined(_WIN32)
/* a reparse point whose target does not exist: GetFileAttributesA() fails on it */
static int LZ5IO_isDanglingLink(const char* fileName)
{
    HANDLE const h = CreateFileA(fileName, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                                 OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    CloseHandle(h);
    return 1;
}
#endif

#if !defined(_WIN32)
/* Where a symlink points, whether or not the target exists yet (realpath()
 * alone fails on a dangling link). NULL when the path is not a link. */
static char* LZ5IO_linkTarget(const char* linkPath)
{
    char* const real = realpath(linkPath, NULL);
    char buf[4096];
    ssize_t n;
    const char* prefix = "./";
    size_t prefixLen = 2;
    char* out;
    if (real != NULL) return real;
    n = readlink(linkPath, buf, sizeof(buf) - 1);
    if (n <= 0) return NULL;
    buf[n] = '\0';
    if (buf[0] == '/') return strdup(buf);
    {   const char* const slash = strrchr(linkPath, '/');
        if (slash != NULL) { prefix = linkPath; prefixLen = (size_t)(slash - linkPath) + 1; }
    }
    out = (char*)malloc(prefixLen + (size_t)n + 1);
    if (out == NULL) return NULL;
    memcpy(out, prefix, prefixLen);
    memcpy(out + prefixLen, buf, (size_t)n + 1);
    return out;
}
#endif

static int LZ5IO_getFiles(const char* input_filename, const char* output_filename, FILE** pfinput, FILE** pfoutput)
{

    g_overwriteCurrent = 0;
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
        DISPLAYLEVEL(1, "lz5: %s: unable to access file for processing\n", input_filename);
        return 1;
    }
    if (*pfinput != stdin) g_pendingInput = *pfinput;

    if (!strcmp (output_filename, stdoutmark))
    {
        DISPLAYLEVEL(4,"Using stdout for output\n");
        if (g_verifyStdout && g_verifyEnabled) {
            *pfoutput = tmpfile();   /* buffer to verify before emitting */
            if (*pfoutput != NULL) {
                g_verifyStdoutFile = *pfoutput;
                g_verifyStdoutWritten = 0;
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
                DISPLAYLEVEL(2, "lz5: %s already exists\n", output_filename);
                if ((g_displayLevel <= 1) || (*pfinput == stdin) || !LZ5IO_stdinIsTTY())
                    EXM_THROW(11, "Operation aborted : %s already exists", output_filename);   /* No interaction possible */
                DISPLAYLEVEL(2, "Overwrite ? (y/N) : ");
                ch = getchar();
                if ((ch != 'Y') && (ch != 'y'))
                    EXM_THROW(12, "No. Operation aborted : %s already exists", output_filename);
                while (ch != '\n' && ch != EOF) ch = getchar();   /* flush the rest of the line */
                g_overwriteCurrent = 1;   /* this file only: the next ones still ask */
            }
        }
        {
            const char* dstForTemp = output_filename;
#if !defined(_WIN32)
            /* A symlink to a regular file (or a dangling one): write atomically next
             * to the target and rename over it, so the link stays valid and a
             * failure keeps what the target had. */
            if (LZ5IO_isSymlink(output_filename)) {
                char* const real = LZ5IO_linkTarget(output_filename);
                if (real != NULL && (LZ5IO_isRegularFile(real) || !LZ5IO_fileExists(real))) {
                    free(g_resolvedDst);
                    g_resolvedDst = real;
                    dstForTemp = g_resolvedDst;
                } else {
                    free(real);
                }
            }
#endif
            int const direct = LZ5IO_fileExists(output_filename)
                  && (!LZ5IO_isRegularFile(output_filename)
                      || (LZ5IO_isSymlink(output_filename) && g_resolvedDst == NULL));
#if defined(_WIN32)
            /* a symlink whose target does not exist yet: write through it */
            int const dangling = !LZ5IO_fileExists(output_filename) && LZ5IO_isDanglingLink(output_filename);
#else
            int const dangling = 0;   /* LZ5IO_linkTarget() resolved it above */
#endif
            if (direct || dangling)
                *pfoutput = fopen( output_filename, "wb" );   /* device, FIFO or symlink: write directly */
            else
                *pfoutput = LZ5IO_openTempFile(dstForTemp);
        }
    }

    if (*pfoutput==0) EXM_THROW(13, "Pb opening %s", output_filename);
    if (*pfoutput != stdout && *pfoutput != g_tempOutputFile) g_pendingOutput = *pfoutput;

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
/* --verify with --stdout buffers the output: stop as soon as it passes --verify-max,
 * instead of filling the temporary first and measuring it afterwards. */
static void LZ5IO_accountVerifyStdout(FILE* f, size_t n)
{
    if (f == g_verifyStdoutFile && (g_verifyStdoutWritten += n) > g_verifyMax)
        EXM_THROW(2, "Compressed output exceeds --verify-max");
}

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
    if (g_verifySource != NULL && g_verifyEnabled && !LZ5IO_isRegularFile(g_verifySource)) {
        /* a FIFO or a device cannot be read twice: verifying would block forever */
        if (g_verifyStdout) EXM_THROW(1, "--verify with --stdout requires a regular file input");
        g_verifySource = NULL;
        if (!g_quietExplicit && !g_verifyNotified) {
            DISPLAY("lz5: verification skipped: the input is not a regular file\n");
            g_verifyNotified = 1;
        }
    }
    if (g_verifySource == NULL && g_verifyEnabled && !g_quietExplicit && !g_verifyNotified) {
        DISPLAY("lz5: verification skipped: the input is not a seekable file\n");
        g_verifyNotified = 1;
    }
    if (g_verifyEnabled && !g_verifyStdout && !strcmp(dstFileName, stdoutmark)
        && !g_quietExplicit && !g_verifyNotified) {
        DISPLAY("lz5: verification skipped: the output is stdout (use --verify to buffer)\n");
        g_verifyNotified = 1;
    }

    /* File check */
    if (LZ5IO_getFiles(srcFileName, dstFileName, &srcFile, &dstFile)) return 1;
    LZ5IO_progressStart(LZ5IO_GetFileSize(srcFileName));   /* 0 when the size is unknown */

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
          DISPLAYLEVEL(3, "lz5: warning: cannot determine uncompressed frame content size\n");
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
        LZ5IO_progressTick("compress", filesize);

        /* Write Block */
        sizeCheck = fwrite(dstBuffer, 1, cSize, dstFile);
        if (sizeCheck!=cSize) EXM_THROW(35, "Write error : cannot write compressed block");
        LZ5IO_accountVerifyStdout(dstFile, sizeCheck);
    }

    else

    /* multiple-blocks file */
    {
        /* Write Archive Header */
        headerSize = LZ5F_compressBegin(ctx, dstBuffer, dstBufferSize, &prefs);
        if (LZ5F_isError(headerSize)) EXM_THROW(32, "File header generation failed : %s", LZ5F_getErrorName(headerSize));
        sizeCheck = fwrite(dstBuffer, 1, headerSize, dstFile);
        if (sizeCheck!=headerSize) EXM_THROW(33, "Write error : cannot write header");
        LZ5IO_accountVerifyStdout(dstFile, sizeCheck);
        compressedfilesize += headerSize;

        /* Main Loop */
        while (readSize>0)
        {
            size_t outSize;

            /* Compress Block */
            outSize = LZ5F_compressUpdate(ctx, dstBuffer, dstBufferSize, srcBuffer, readSize, NULL);
            if (LZ5F_isError(outSize)) EXM_THROW(34, "Compression failed : %s", LZ5F_getErrorName(outSize));
            compressedfilesize += outSize;
            LZ5IO_progressTick("compress", filesize);

            /* Write Block */
            sizeCheck = fwrite(dstBuffer, 1, outSize, dstFile);
            if (sizeCheck!=outSize) EXM_THROW(35, "Write error : cannot write compressed block");
            LZ5IO_accountVerifyStdout(dstFile, sizeCheck);

            /* Read next block */
            readSize  = fread(srcBuffer, (size_t)1, (size_t)blockSize, srcFile);
            filesize += readSize;
        }

        /* End of Stream mark */
        headerSize = LZ5F_compressEnd(ctx, dstBuffer, dstBufferSize, NULL);
        if (LZ5F_isError(headerSize)) EXM_THROW(36, "End of file generation failed : %s", LZ5F_getErrorName(headerSize));

        sizeCheck = fwrite(dstBuffer, 1, headerSize, dstFile);
        if (sizeCheck!=headerSize) EXM_THROW(37, "Write error : cannot write end of stream");
        LZ5IO_accountVerifyStdout(dstFile, sizeCheck);
        compressedfilesize += headerSize;
    }

    /* Release files (output is flushed, synced and renamed into place) */
    fclose (srcFile);
    g_pendingInput = NULL;
    {
        int const finish = LZ5IO_closeOutput(dstFile, dstFileName, 1);
        if (finish == 2)
            EXM_THROW(2, "Compressed output exceeds --verify-max");
        if (finish == 11)
            EXM_THROW(11, "Operation aborted : %s already exists", dstFileName);
        if (finish != 0)
            EXM_THROW(35, "Write error : cannot finalize %s", dstFileName);
    }
    g_verifySource = NULL;

    /* Final Status */
    if (g_progressShown) DISPLAY("\r%79s\r", "");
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
            ress.ctx = NULL;   /* never free it twice when the new one cannot be created */
            if (LZ5F_isError(LZ5F_createCompressionContext(&ress.ctx, LZ5F_VERSION))) {
                LZ5IO_freeCResources(ress);
                free(dstFileName);
                return 1;
            }
        }
    }

    /* Close & Free */
    LZ5IO_freeCResources(ress);
    free(dstFileName);

    return missed_files ? 1 : 0;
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


static void LZ5IO_scanReset(void);
static void LZ5IO_scanFeed(const void* data, size_t size);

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
        LZ5IO_scanFeed(ress.srcBuffer, readSize);
        g_progressDone += readSize;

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
                if (g_maxOutput != 0 && g_decodedSoFar + filesize > g_maxOutput)   /* every frame of the file together */
                    EXM_THROW(1, "Decoded size exceeds --max-output");
                LZ5IO_progressTick("decompress", g_progressDone);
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

    if (g_maxOutput != 0 && g_decodedSoFar + total > g_maxOutput)
        EXM_THROW(1, "Decoded size exceeds --max-output");
    sizeCheck = fwrite(MNstore, 1, MAGICNUMBER_SIZE, foutput);
    if (sizeCheck != MAGICNUMBER_SIZE) EXM_THROW(50, "Pass-through write error");

    while (read)
    {
        read = fread(buffer, 1, PTSIZE, finput);
        total += read;
        if (g_maxOutput != 0 && g_decodedSoFar + total > g_maxOutput)
            EXM_THROW(1, "Decoded size exceeds --max-output");
        storedSkips = LZ5IO_fwriteSparse(foutput, buffer, read, storedSkips);
    }

    LZ5IO_fwriteSparseEnd(foutput, storedSkips);
    return total;
}


/* ************************************************** */
/* Frame scanner: --max-memory / --max-output on every frame */
/* ************************************************** */

/* The decoder allocates its buffers once it has read a frame header, and it
 * reads the stream in pieces: a limit checked only on the first frame of a
 * seekable file can be bypassed with stdin, with concatenated frames or with
 * a skippable frame in front. This scanner follows the same bytes the decoder
 * receives and checks the limits of every frame header before the decoder
 * gets to it. It never rejects anything by itself: when the stream does not
 * parse, it goes quiet and the decoder reports its own error. */
typedef enum {
    LZ5IO_scan_magic = 0,
    LZ5IO_scan_flags,
    LZ5IO_scan_headerRest,
    LZ5IO_scan_skipSize,
    LZ5IO_scan_skipData,
    LZ5IO_scan_blockHeader,
    LZ5IO_scan_blockData,
    LZ5IO_scan_contentChecksum,
    LZ5IO_scan_dead
} LZ5IO_scanState_t;

static struct {
    LZ5IO_scanState_t state;
    unsigned pos;                 /* bytes collected in buf */
    unsigned long long remaining; /* bytes still to drop */
    int contentChecksum;
    unsigned char buf[16];
} g_scan;

static void LZ5IO_scanReset(void)
{
    memset(&g_scan, 0, sizeof(g_scan));
    g_scan.state = LZ5IO_scan_magic;
}

static void LZ5IO_scanCheckHeader(void)
{
    const unsigned char* const h = g_scan.buf;
    unsigned const blockSizeID = (h[5] >> 4) & 7;
    if (g_maxMemory != 0 && LZ5IO_getBlockSizeBytes(blockSizeID) > g_maxMemory)
        EXM_THROW(1, "Frame block size exceeds --max-memory");
    if (g_maxOutput != 0 && (h[4] & 0x08) && LZ5IO_readLE64v(h + 6) > g_maxOutput)
        EXM_THROW(1, "Frame content size exceeds --max-output");
}

/* copy up to n bytes into buf + offset; returns the number copied */
static size_t LZ5IO_scanTake(const unsigned char** p, size_t* size, unsigned n, unsigned offset)
{
    size_t const need = n - g_scan.pos;
    size_t const take = (*size < need) ? *size : need;
    memcpy(g_scan.buf + offset + g_scan.pos, *p, take);
    g_scan.pos += (unsigned)take;
    *p += take;
    *size -= take;
    return take;
}

static void LZ5IO_scanFeed(const void* data, size_t size)
{
    const unsigned char* p = (const unsigned char*)data;
    while (size > 0 && g_scan.state != LZ5IO_scan_dead) {
        switch (g_scan.state) {
        case LZ5IO_scan_magic:
            LZ5IO_scanTake(&p, &size, 4, 0);
            if (g_scan.pos < 4) return;
            g_scan.pos = 0;
            {   unsigned const magic = LZ5IO_readLE32(g_scan.buf);
                if (magic == LZ5IO_MAGICNUMBER) g_scan.state = LZ5IO_scan_flags;
                else if (LZ5IO_isSkippableMagicNumber(magic)) g_scan.state = LZ5IO_scan_skipSize;
                else g_scan.state = LZ5IO_scan_dead;
            }
            break;

        case LZ5IO_scan_flags:
            LZ5IO_scanTake(&p, &size, 2, 4);
            if (g_scan.pos < 2) return;
            g_scan.pos = 0;
            {   unsigned const flg = g_scan.buf[4];
                unsigned const bd = g_scan.buf[5];
                /* the decoder's own rules: anything else is its error to report */
                if (((flg >> 6) & 3) != 1 || (flg & 0x13) != 0 || (bd & 0x8F) != 0 || ((bd >> 4) & 7) < 1)
                    g_scan.state = LZ5IO_scan_dead;
                else {
                    g_scan.contentChecksum = (int)((flg >> 2) & 1);
                    g_scan.remaining = ((flg & 0x08) ? 8u : 0u) + 1u;   /* content size + header checksum */
                    g_scan.state = LZ5IO_scan_headerRest;
                }
            }
            break;

        case LZ5IO_scan_headerRest:
            {   unsigned const need = (unsigned)g_scan.remaining;
                LZ5IO_scanTake(&p, &size, need, 6);
                if (g_scan.pos < need) return;
                g_scan.pos = 0;
                {   unsigned const hdrLen = 6 + need - 1;   /* without the checksum byte */
                    if ((unsigned char)(XXH32(g_scan.buf + 4, hdrLen - 4, 0) >> 8) != g_scan.buf[hdrLen])
                        g_scan.state = LZ5IO_scan_dead;
                    else {
                        LZ5IO_scanCheckHeader();
                        g_scan.state = LZ5IO_scan_blockHeader;
                    }
                }
            }
            break;

        case LZ5IO_scan_skipSize:
            LZ5IO_scanTake(&p, &size, 4, 0);
            if (g_scan.pos < 4) return;
            g_scan.pos = 0;
            g_scan.remaining = LZ5IO_readLE32(g_scan.buf);
            g_scan.state = LZ5IO_scan_skipData;
            break;

        case LZ5IO_scan_blockHeader:
            LZ5IO_scanTake(&p, &size, 4, 0);
            if (g_scan.pos < 4) return;
            g_scan.pos = 0;
            {   unsigned const blockHeader = LZ5IO_readLE32(g_scan.buf);
                unsigned const blockSize = blockHeader & 0x7FFFFFFFU;   /* bit 31: uncompressed block */
                if (blockSize == 0)   /* end mark */
                    g_scan.state = g_scan.contentChecksum ? LZ5IO_scan_contentChecksum : LZ5IO_scan_magic;
                else {
                    g_scan.remaining = blockSize;
                    g_scan.state = LZ5IO_scan_blockData;
                }
            }
            break;

        case LZ5IO_scan_contentChecksum:
            LZ5IO_scanTake(&p, &size, 4, 0);
            if (g_scan.pos < 4) return;
            g_scan.pos = 0;
            g_scan.state = LZ5IO_scan_magic;
            break;

        case LZ5IO_scan_skipData:
        case LZ5IO_scan_blockData:
            {   unsigned long long const take = (size < g_scan.remaining) ? size : g_scan.remaining;
                p += take;
                size -= (size_t)take;
                g_scan.remaining -= take;
                if (g_scan.remaining == 0) {
                    g_scan.state = (g_scan.state == LZ5IO_scan_skipData) ? LZ5IO_scan_magic : LZ5IO_scan_blockHeader;
                    g_scan.pos = 0;
                }
            }
            break;

        default:
            return;
        }
    }
}

/* bytes dropped without being read (a seeked skippable area) */
static void LZ5IO_scanSkip(unsigned long long bytes)
{
    if (g_scan.state != LZ5IO_scan_skipData) return;
    g_scan.remaining = (bytes >= g_scan.remaining) ? 0 : g_scan.remaining - bytes;
    if (g_scan.remaining == 0) {
        g_scan.state = LZ5IO_scan_magic;
        g_scan.pos = 0;
    }
}


#define ENDOFSTREAM ((unsigned long long)-1)
static unsigned g_magicRead = 0;
static unsigned g_streamsSeen = 0;   /* streams met in the current file */
static unsigned long long selectDecoder(dRess_t ress, FILE* finput, FILE* foutput)
{
    unsigned char MNstore[MAGICNUMBER_SIZE];
    unsigned magicNumber, size;
    int errorNb;
    size_t nbReadBytes;

    for (;;) {
        /* Check Archive Header */
        g_streamsSeen++;
        if (g_magicRead)
        {
          magicNumber = g_magicRead;
          g_magicRead = 0;
          LZ5IO_writeLE32(MNstore, magicNumber);
        }
        else
        {
          nbReadBytes = fread(MNstore, 1, MAGICNUMBER_SIZE, finput);
          if (nbReadBytes==0) return ENDOFSTREAM;                  /* EOF */
          if (nbReadBytes != MAGICNUMBER_SIZE) EXM_THROW(40, "Unrecognized header : Magic Number unreadable");
          magicNumber = LZ5IO_readLE32(MNstore);   /* Little Endian format */
        }
        LZ5IO_scanFeed(MNstore, MAGICNUMBER_SIZE);
        g_progressDone += MAGICNUMBER_SIZE;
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
            LZ5IO_scanFeed(MNstore, 4);
            g_progressDone += 4;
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
                    LZ5IO_scanFeed(ress.srcBuffer, toRead);
                    size -= (unsigned)toRead;
                }
            } else {
                LZ5IO_scanSkip(size);
                /* seeking past the end of a file is not an error: make sure the area is really there */
                if (size > 0 && (fseek(finput, -1L, SEEK_CUR) != 0 || fgetc(finput) == EOF))
                    EXM_THROW(43, "Stream error : cannot skip skippable area");
            }
            g_progressDone += size;   /* 0 after the read-and-drop branch */
            continue;   /* a loop, not recursion: a long run of skippable frames used to overflow the stack */
        EXTENDED_FORMAT;
        default:
            if (g_streamsSeen == 1)   /* just started */
            {
                /* -f copies data that is not lz5 through unchanged, but a test must not pass it */
                if (g_overwrite && !g_testOnly)
                    return LZ5IO_passThrough(finput, foutput, MNstore);
                EXM_THROW(44,"Unrecognized header : file cannot be decoded");   /* Wrong magic number at the beginning of 1st stream */
            }
            DISPLAYLEVEL(2, "lz5: stream followed by unrecognized data\n");
            return ENDOFSTREAM;
        }
    }
}


static int LZ5IO_decompressFile_extRess(dRess_t ress, const char* input_filename, const char* output_filename)
{
    unsigned long long filesize = 0, decodedSize=0;
    FILE* finput;
    FILE* foutput;


    if (g_dryRun && !g_forceTestOnly) {   /* t verifies anyway: -n cannot turn a test into a no-op */
        DISPLAYLEVEL(2, "would decompress %s -> %s\n", input_filename, output_filename);
        return 0;
    }
    g_streamsSeen = 0;     /* the first stream of this file is "just started" */
    g_decodedSoFar = 0;
    LZ5IO_scanReset();

    /* Init */
    if (LZ5IO_getFiles(input_filename, output_filename, &finput, &foutput))
        return 1;
    LZ5IO_progressStart(strcmp(input_filename, stdinmark) ? LZ5IO_GetFileSize(input_filename) : 0);

    /* sparse file */
    if (g_sparseFileSupport) { SET_SPARSE_FILE_MODE(foutput); }
    g_testOnly = !strcmp(output_filename, nulmark);

    /* Loop over multiple streams */
    do
    {
        decodedSize = selectDecoder(ress, finput, foutput);
        if (decodedSize != ENDOFSTREAM) {
            filesize += decodedSize;
            g_decodedSoFar = filesize;
            if (g_maxOutput != 0 && filesize > g_maxOutput)
                EXM_THROW(1, "Decoded size exceeds --max-output");
        }
    } while (decodedSize != ENDOFSTREAM);

    /* Final Status */
    if (g_progressShown) DISPLAY("\r%79s\r", "");
    if (g_displayLevel >= 2) DISPLAY("%s", LZ5IO_colorResult());
    DISPLAYLEVEL(2, "Successfully decoded %llu bytes \n", filesize);
    if (g_displayLevel >= 2) DISPLAY("%s", LZ5IO_colorReset());

    /* Close (output is flushed, synced and renamed into place) */
    fclose(finput);
    g_pendingInput = NULL;
    {
        int const finish = LZ5IO_closeOutput(foutput, output_filename, 1);
        if (finish == 11) EXM_THROW(11, "Operation aborted : %s already exists", output_filename);
        if (finish != 0) EXM_THROW(35, "Write error : cannot finalize %s", output_filename);
    }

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
        if (g_forceTestOnly) {   /* t: whatever the names are, verify and write nothing */
            if (setjmp(g_fileErrorJmp) == 0) {
                g_catchFileErrors = 1;
                missingFiles += LZ5IO_decompressFile_extRess(ress, inFileNamesTable[i], nulmark);
                g_catchFileErrors = 0;
            } else {
                g_catchFileErrors = 0;
                missingFiles++;
                (void)LZ5F_freeDecompressionContext(ress.dCtx);
                ress.dCtx = NULL;   /* never free it twice when the new one cannot be created */
                if (LZ5F_isError(LZ5F_createDecompressionContext(&ress.dCtx, LZ5F_VERSION))) {
                    LZ5IO_freeDResources(ress);
                    free(outFileName);
                    return 1;
                }
            }
            continue;
        }
        if (ifnSize <= suffixSize)
        {
            DISPLAYLEVEL(1, "lz5: %s: file extension does not match the expected LZ5_EXTENSION (%s); not processed\n", inFileNamesTable[i], suffix);
            skippedFiles++;
            continue;
        }
        suffixPtr = inFileNamesTable[i] + ifnSize - suffixSize;
        if (ofnSize <= ifnSize-suffixSize+1) { free(outFileName); ofnSize = ifnSize + 20; outFileName = (char*)malloc(ofnSize); if (outFileName==NULL) exit(1); }
        if (strcmp(suffixPtr, suffix) != 0)
        {
            DISPLAYLEVEL(1, "lz5: %s: file extension does not match the expected LZ5_EXTENSION (%s); not processed\n", inFileNamesTable[i], suffix);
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
            ress.dCtx = NULL;   /* never free it twice when the new one cannot be created */
            if (LZ5F_isError(LZ5F_createDecompressionContext(&ress.dCtx, LZ5F_VERSION))) {
                LZ5IO_freeDResources(ress);
                free(outFileName);
                return 1;
            }
        }
    }

    LZ5IO_freeDResources(ress);
    free(outFileName);
    return (missingFiles + skippedFiles) ? 1 : 0;
}
