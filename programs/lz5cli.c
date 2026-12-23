/*
  LZ5cli - LZ5 Command Line Interface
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
  It is not part of LZ5 compression library, it is a user program of the LZ5 library.
  The license of LZ5 library is BSD.
  The license of xxHash library is BSD.
  The license of this compression CLI program is GPLv2.
*/


/**************************************
*  Compiler Options
***************************************/
/* Disable some Visual warning messages */
#ifdef _MSC_VER
#  define _CRT_SECURE_NO_WARNINGS
#  define _CRT_SECURE_NO_DEPRECATE     /* VS2005 */
#  pragma warning(disable : 4127)      /* disable: C4127: conditional expression is constant */
#endif

/****************************
*  Includes
*****************************/
#include <stdio.h>    /* fprintf, getchar */
#include <stdlib.h>   /* exit, calloc, free */
#include <string.h>   /* strcmp, strlen */
#include "bench.h"    /* BMK_benchFile, BMK_SetNbIterations, BMK_SetBlocksize, BMK_SetPause */
#include "lz5io.h"    /* LZ5IO_compressFilename, LZ5IO_decompressFilename, LZ5IO_compressMultipleFilenames */
#include "lz5.h"      // LZ5_VERSION


/*-************************************
*  OS-specific Includes
**************************************/
#if defined(MSDOS) || defined(OS2) || defined(WIN32) || defined(_WIN32) || defined(__CYGWIN__)
#  include <io.h>       /* _isatty */
#else
#  include <unistd.h>   /* isatty */
#endif 
#if defined(_POSIX_C_SOURCE) || defined(_XOPEN_SOURCE) || defined(_POSIX_SOURCE)
#  define IS_CONSOLE(stdStream) isatty(fileno(stdStream))
#else
#  define IS_CONSOLE(stdStream) 0
#endif


/*****************************
*  Constants
******************************/
#define COMPRESSOR_NAME "LZ5 command line interface"
#define AUTHOR "Y.Collet & P.Skibinski"
#define WELCOME_MESSAGE "%s %i-bit %s by %s (%s)\n", COMPRESSOR_NAME, (int)(sizeof(void*)*8), LZ5_VERSION, AUTHOR, __DATE__
#define LZ5_EXTENSION ".lz5"
#define LZ5CAT "lz5cat"
#define UNLZ5 "unlz5"

#define LZ5_BLOCKSIZEID_DEFAULT 4


/**************************************
*  Macros
***************************************/
#define DISPLAY(...)           fprintf(stderr, __VA_ARGS__)
#define DISPLAYLEVEL(l, ...)   if (displayLevel>=l) { DISPLAY(__VA_ARGS__); }
static unsigned displayLevel = 2;   /* 0 : no display ; 1: errors only ; 2 : downgradable normal ; 3 : non-downgradable normal; 4 : + information */


/**************************************
*  Local Variables
***************************************/
static char* programName;

/* c-ex common command line */
typedef enum { CMD_NONE = 0, CMD_A, CMD_X, CMD_T, CMD_LIST, CMD_INFO, CMD_BENCH, CMD_SELFTEST } cliCommand;
static int g_newCli = 0;          /* a common subcommand was used */
static int g_json = 0;
static cliCommand g_command = CMD_NONE;

/* Parse a size with an optional K/M/G suffix (1024-based). */
static unsigned long long LZ5IO_parseSize(const char* text, int* ok)
{
    unsigned long long value = 0;
    const char* p = text;
    *ok = 0;
    if (p == NULL || *p < '0' || *p > '9') return 0;
    while (*p >= '0' && *p <= '9') {
        unsigned const d = (unsigned)(*p - '0');
        if (value > ((~0ULL) - d) / 10) return 0;
        value = value * 10 + d;
        p++;
    }
    if (*p == 'K' || *p == 'k') { if (value > (~0ULL >> 10)) return 0; value <<= 10; p++; }
    else if (*p == 'M' || *p == 'm') { if (value > (~0ULL >> 20)) return 0; value <<= 20; p++; }
    else if (*p == 'G' || *p == 'g') { if (value > (~0ULL >> 30)) return 0; value <<= 30; p++; }
    if (*p == 'B' || *p == 'b') p++;
    if (*p != 0) return 0;
    *ok = 1;
    return value;
}

/* dir + "/" + basename(path), allocated. */
static char* LZ5IO_joinDir(const char* dir, const char* path)
{
    const char* base = path;
    const char* p;
    size_t len;
    char* result;
    for (p = path; *p; p++)
        if (*p == '/' || *p == '\\') base = p + 1;
    len = strlen(dir) + 1 + strlen(base) + 1;
    result = (char*)malloc(len);
    if (result == NULL) return NULL;
    strcpy(result, dir);
    strcat(result, "/");
    strcat(result, base);
    return result;
}

static cliCommand LZ5IO_parseCommand(const char* arg)
{
    if (!strcmp(arg, "a")) return CMD_A;
    if (!strcmp(arg, "x")) return CMD_X;
    if (!strcmp(arg, "t")) return CMD_T;
    if (!strcmp(arg, "list")) return CMD_LIST;
    if (!strcmp(arg, "info")) return CMD_INFO;
    if (!strcmp(arg, "bench")) return CMD_BENCH;
    if (!strcmp(arg, "selftest")) return CMD_SELFTEST;
    return CMD_NONE;
}

static void LZ5IO_commandUsage(cliCommand command)
{
    switch (command) {
    case CMD_A:
        DISPLAY("Usage : %s a [options] FILE [FILE] [OUTPUT]\n", programName);
        DISPLAY("  Compress. One name: FILE.lz5 (or stdout when redirected);\n"
                "  two names: INPUT OUTPUT; more files: -m or --output-dir.\n");
        break;
    case CMD_X:
        DISPLAY("Usage : %s x [options] FILE [FILE] [OUTPUT]\n", programName);
        DISPLAY("  Decompress. One name: FILE.lz5 -> FILE; two names: INPUT OUTPUT.\n");
        break;
    case CMD_T:
        DISPLAY("Usage : %s t [options] FILE...\n", programName);
        DISPLAY("  Decode and verify in memory; write nothing.\n");
        break;
    case CMD_LIST:
        DISPLAY("Usage : %s list [options] FILE...\n", programName);
        DISPLAY("  One line per frame: original and compressed size, block size, CRC.\n"
                "  --json prints one JSON object per frame.\n");
        break;
    case CMD_INFO:
        DISPLAY("Usage : %s info [options] FILE...\n", programName);
        DISPLAY("  Describe an LZ5 frame, or say \"not an LZ5 stream\" (exit 0).\n"
                "  --json prints one JSON object per file.\n");
        break;
    case CMD_BENCH:
        DISPLAY("Usage : %s bench [options] FILE...\n", programName);
        DISPLAY("  Measure compression and decompression on this machine (-i# loops).\n");
        break;
    case CMD_SELFTEST:
        DISPLAY("Usage : %s selftest\n", programName);
        DISPLAY("  In-memory round trips of the block, HC and frame APIs.\n");
        break;
    default:
        break;
    }
    DISPLAY("General help: %s -h\n", programName);
}


/**************************************
*  Exceptions
***************************************/
#define DEBUG 0
#define DEBUGOUTPUT(...) if (DEBUG) DISPLAY(__VA_ARGS__);
#define EXM_THROW(error, ...)                                             \
{                                                                         \
    DEBUGOUTPUT("Error defined at %s, line %i : \n", __FILE__, __LINE__); \
    DISPLAYLEVEL(1, "lz5: Error %i : ", error);                                \
    DISPLAYLEVEL(1, __VA_ARGS__);                                         \
    DISPLAYLEVEL(1, "\n");                                                \
    exit(error);                                                          \
}


/**************************************
*  Version modifiers
***************************************/
#define EXTENDED_ARGUMENTS
#define EXTENDED_HELP
#define EXTENDED_FORMAT
#define DEFAULT_COMPRESSOR   LZ5IO_compressFilename
#define DEFAULT_DECOMPRESSOR LZ5IO_decompressFilename


/*****************************
*  Functions
*****************************/
static int usage(void)
{
    DISPLAY( "Usage :\n");
    DISPLAY( "      %s [arg] [input] [output]\n", programName);
    DISPLAY( "\n");
    DISPLAY( "input   : a filename\n");
    DISPLAY( "          with no FILE, or when FILE is - or %s, read standard input\n", stdinmark);
    DISPLAY( "Arguments :\n");
    DISPLAY( " -0       : Fast compression (default) \n");
    DISPLAY( " -1...-%d : High compression; higher number == more compression but slower\n", LZ5HC_MAX_CLEVEL);
    DISPLAY( " -d       : decompression (default for %s extension)\n", LZ5_EXTENSION);
    DISPLAY( " -z       : force compression\n");
    DISPLAY( " -f       : overwrite output without prompting \n");
    DISPLAY( " -h/-H    : display help/long help and exit\n");
    return 0;
}

static int usage_advanced(void)
{
    DISPLAY(WELCOME_MESSAGE);
    usage();
    DISPLAY( "\n");
    DISPLAY( "Advanced arguments :\n");
    DISPLAY( " -V     : display Version number and exit\n");
    DISPLAY( " -v     : verbose mode\n");
    DISPLAY( " -q     : suppress warnings; specify twice to suppress errors too\n");
    DISPLAY( " -c     : force write to standard output, even if it is the console\n");
    DISPLAY( " -t     : test compressed file integrity\n");
    DISPLAY( " -m     : multiple input files (implies automatic output filenames)\n");
    DISPLAY( " -B#    : Block size [1-7] = 64KB, 256KB, 1MB, 4MB, 16MB, 64MB, 256MB (default : 4 = 4MB)\n");
  //  DISPLAY( " -BD    : Block dependency (improve compression ratio)\n");
    /* DISPLAY( " -BX    : enable block checksum (default:disabled)\n");   *//* Option currently inactive */
    DISPLAY( "--no-frame-crc : disable stream checksum (default:enabled)\n");
    DISPLAY( "--content-size : compressed frame includes original size (default:not present)\n");
    DISPLAY( "--[no-]sparse  : sparse mode (default:enabled on file, disabled on stdout)\n");
    DISPLAY( "Benchmark arguments :\n");
    DISPLAY( " -b     : benchmark file(s)\n");
    DISPLAY( " -i#    : iteration loops [1-9](default : 3), benchmark mode only\n");
    DISPLAY( "\nCommands (c-ex common line):\n");
    DISPLAY( " a FILE...      : compress (alias of -z)\n");
    DISPLAY( " x FILE...      : decompress (alias of -d)\n");
    DISPLAY( " t FILE...      : decode and verify, write nothing\n");
    DISPLAY( " list FILE...   : one line per frame (--json for JSON)\n");
    DISPLAY( " info FILE...   : describe a file; exit 0 when it is not an LZ5 stream\n");
    DISPLAY( " bench FILE...  : benchmark (same as -b)\n");
    DISPLAY( " selftest       : in-memory block, HC and frame round trips\n");
    DISPLAY( "\nCommon options:\n");
    DISPLAY( " -o FILE           : exact output path\n");
    DISPLAY( " --output-dir=DIR  : put automatic output names in DIR\n");
    DISPLAY( " -n, --dry-run     : show what would be done, write nothing\n");
    DISPLAY( " --max-output=SIZE : refuse to decode more than SIZE (K/M/G suffixes)\n");
    DISPLAY( " --max-memory=SIZE : refuse a frame whose block size exceeds SIZE\n");
    DISPLAY( " --verify, --no-verify : verify compression before publishing (default: on for files)\n");
    DISPLAY( " --verify-max=SIZE : buffered output limit for --verify with --stdout (default 64M)\n");
    DISPLAY( " --clean-temps     : remove this program's temporaries older than 1 hour\n");
    DISPLAY( " --no-sync         : skip fsync and directory sync\n");
    DISPLAY( " --color=auto|always|never, --progress=auto|always|never, --no-progress\n");
    DISPLAY( " --json            : JSON output for list and info\n");
    EXTENDED_HELP;
    return 0;
}

static int usage_longhelp(void)
{
    usage_advanced();
    DISPLAY( "\n");
    DISPLAY( "****************************\n");
    DISPLAY( "***** Advanced comment *****\n");
    DISPLAY( "****************************\n");
    DISPLAY( "\n");
    DISPLAY( "Which values can [output] have ? \n");
    DISPLAY( "---------------------------------\n");
    DISPLAY( "[output] : a filename \n");
    DISPLAY( "          '%s', or '-' for standard output (pipe mode)\n", stdoutmark);
    DISPLAY( "          '%s' to discard output (test mode) \n", NULL_OUTPUT);
    DISPLAY( "[output] can be left empty. In this case, it receives the following value :\n");
    DISPLAY( "          - if stdout is not the console, then [output] = stdout \n");
    DISPLAY( "          - if stdout is console : \n");
    DISPLAY( "               + for compression, output to filename%s \n", LZ5_EXTENSION);
    DISPLAY( "               + for decompression, output to filename without '%s'\n", LZ5_EXTENSION);
    DISPLAY( "                    > if input filename has no '%s' extension : error \n", LZ5_EXTENSION);
    DISPLAY( "\n");
    DISPLAY( "Compression levels : \n");
    DISPLAY( "---------------------\n");
    DISPLAY( "-0 => Fast compression\n");
    DISPLAY( "-1 ... -%d => High compression; higher number == more compression but slower\n", LZ5HC_MAX_CLEVEL);
    DISPLAY( "\n");
    DISPLAY( "stdin, stdout and the console : \n");
    DISPLAY( "--------------------------------\n");
    DISPLAY( "To protect the console from binary flooding (bad argument mistake)\n");
    DISPLAY( "%s will refuse to read from console, or write to console \n", programName);
    DISPLAY( "except if '-c' command is specified, to force output to console \n");
    DISPLAY( "\n");
    DISPLAY( "Simple example :\n");
    DISPLAY( "----------------\n");
    DISPLAY( "1 : compress 'filename' fast, using default output name 'filename.lz5'\n");
    DISPLAY( "          %s filename\n", programName);
    DISPLAY( "\n");
    DISPLAY( "Short arguments can be aggregated. For example :\n");
    DISPLAY( "----------------------------------\n");
    DISPLAY( "2 : compress 'filename' in high compression mode, overwrite output if exists\n");
    DISPLAY( "          %s -9 -f filename \n", programName);
    DISPLAY( "    is equivalent to :\n");
    DISPLAY( "          %s -9f filename \n", programName);
    DISPLAY( "\n");
    DISPLAY( "%s can be used in 'pure pipe mode'. For example :\n", programName);
    DISPLAY( "-------------------------------------\n");
    DISPLAY( "3 : compress data stream from 'generator', send result to 'consumer'\n");
    DISPLAY( "          generator | %s | consumer \n", programName);
    return 0;
}

static void version_advanced(void)
{
    DISPLAY(WELCOME_MESSAGE);
#if defined(_MSC_VER)
    DISPLAY("Compiler: MSVC %d, ", (int)_MSC_VER);
#elif defined(__clang__)
    DISPLAY("Compiler: clang %s, ", __clang_version__);
#elif defined(__GNUC__)
    DISPLAY("Compiler: gcc %s, ", __VERSION__);
#else
    DISPLAY("Compiler: unknown, ");
#endif
#if defined(_WIN32)
    DISPLAY("system: Windows, ");
#elif defined(__APPLE__)
    DISPLAY("system: macOS, ");
#elif defined(__linux__)
    DISPLAY("system: Linux, ");
#else
    DISPLAY("system: unknown, ");
#endif
#if defined(__x86_64__) || defined(_M_X64)
    DISPLAY("x86_64\n");
#elif defined(__i386__) || defined(_M_IX86)
    DISPLAY("x86\n");
#elif defined(__aarch64__) || defined(_M_ARM64)
    DISPLAY("arm64\n");
#else
    DISPLAY("unknown architecture\n");
#endif
}

static int badusage(void)
{
    DISPLAYLEVEL(1, "lz5: Incorrect parameters\n");
    if (displayLevel >= 1) usage();
    exit(g_newCli ? 2 : 1);
}


static void waitEnter(void)
{
    DISPLAY("Press enter to continue...\n");
    (void)getchar();
}


/* --color / --progress values: 0 auto, 1 always, 2 never, -1 invalid */
static int parsePresentationMode(const char* v)
{
    if (!strcmp(v, "auto")) return 0;
    if (!strcmp(v, "always")) return 1;
    if (!strcmp(v, "never")) return 2;
    return -1;
}

int main(int argc, char** argv)
{
    int i,
        cLevel=0,
        decode=0,
        bench=0,
        forceStdout=0,
        forceCompress=0,
        main_pause=0,
        multiple_inputs=0,
        collectAll=0,
        endOfOptions=0,
        operationResult=0;
    const char* input_filename=0;
    const char* output_filename=0;
    const char* outputDir=0;
    int outputExplicit=0, cleanTemps=0, verifyExplicit=0, testMode=0, dryRun=0, quietExplicit=0;
    char* dynNameSpace=0;
    const char** inFileNames = NULL;
    unsigned ifnIdx=0;
    char nullOutput[] = NULL_OUTPUT;
    char extension[] = LZ5_EXTENSION;
    int  blockSize;

    /* Init */
    programName = argv[0];
    LZ5IO_setOverwrite(0);
    blockSize = LZ5IO_setBlockSizeID(LZ5_BLOCKSIZEID_DEFAULT);

    /* lz5cat predefined behavior */
    if (!strcmp(programName, LZ5CAT)) { decode=1; forceStdout=1; output_filename=stdoutmark; displayLevel=1; }
    if (!strcmp(programName, UNLZ5)) { decode=1; }

    /* c-ex common commands: the first bare argument may be a command */
    {
        int k;
        int afterDoubleDash = 0;
        for (k=1; k<argc; k++) {
            const char* a = argv[k];
            if (!afterDoubleDash && !strcmp(a, "--")) { afterDoubleDash = 1; continue; }
            if (afterDoubleDash) break;
            if (a[0]=='-' && a[1]!=0) {
                /* options that take the next argv as their value: skip it too */
                size_t al = strlen(a);
                if (!strcmp(a, "-o") || !strcmp(a, "--output-dir") || !strcmp(a, "--max-output")
                    || !strcmp(a, "--max-memory") || !strcmp(a, "--verify-max")
                    || !strcmp(a, "--color") || !strcmp(a, "--progress")
                    || (a[1]!='-' && al>1 && a[al-1]=='o' && strchr(a, '=') == NULL))   /* -oFILE is not a cluster: -o=FILE carries its value */
                    k++;
                continue;   /* option; '-' itself is a bare token */
            }
            break;
        }
        if (k < argc && !afterDoubleDash) {
            cliCommand const command = LZ5IO_parseCommand(argv[k]);
            if (command != CMD_NONE) {
                g_command = command;
                g_newCli = 1;
                for (; k<argc-1; k++) argv[k] = argv[k+1];
                argc--;
            }
        }
    }
    if (g_command == CMD_A) { decode = 0; forceCompress = 1; }
    if (g_command == CMD_X) { decode = 1; }
    if (g_command == CMD_T) { decode = 1; LZ5IO_setOverwrite(1); output_filename = nulmark; testMode = 1; }
    if (g_command == CMD_BENCH) { bench = 1; multiple_inputs = 1; if (inFileNames == NULL) inFileNames = (const char**)malloc(argc * sizeof(char*)); }
    if (g_command == CMD_LIST || g_command == CMD_INFO) {
        collectAll = 1;
        if (inFileNames == NULL) inFileNames = (const char**)malloc(argc * sizeof(char*));
    }
    if (g_command != CMD_NONE) {
        for (i=1; i<argc; i++)
            if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
                LZ5IO_commandUsage(g_command);
                free((void*)inFileNames);
                return 0;
            }
    }

    /* command switches */
    for(i=1; i<argc; i++)
    {
        char* argument = argv[i];

        if(!argument) continue;   /* Protection if argument empty */

        if (!endOfOptions && !strcmp(argument, "--")) { endOfOptions = 1; continue; }
        if (endOfOptions) goto _positional;

        /* long commands (--long-word) */
        if (!strcmp(argument,  "--compress")) { forceCompress = 1; continue; }
        if ((!strcmp(argument, "--decompress"))
         || (!strcmp(argument, "--uncompress"))) { decode = 1; continue; }
        if (!strcmp(argument,  "--multiple")) { multiple_inputs = 1; if (inFileNames==NULL) inFileNames = (const char**)malloc(argc * sizeof(char*)); continue; }
        if (!strcmp(argument,  "--test")) { decode = 1; LZ5IO_setOverwrite(1); output_filename=nulmark; testMode = 1; continue; }
        if (!strcmp(argument,  "--force")) { LZ5IO_setOverwrite(1); continue; }
        if (!strcmp(argument,  "--no-force")) { LZ5IO_setOverwrite(0); continue; }
        if ((!strcmp(argument, "--stdout"))
         || (!strcmp(argument, "--to-stdout"))) { forceStdout=1; output_filename=stdoutmark; displayLevel=1; continue; }
        if (!strcmp(argument,  "--frame-crc")) { LZ5IO_setStreamChecksumMode(1); continue; }
        if (!strcmp(argument,  "--no-frame-crc")) { LZ5IO_setStreamChecksumMode(0); continue; }
        if (!strcmp(argument,  "--content-size")) { LZ5IO_setContentSize(1); continue; }
        if (!strcmp(argument,  "--no-content-size")) { LZ5IO_setContentSize(0); continue; }
        if (!strcmp(argument,  "--sparse")) { LZ5IO_setSparseFile(2); continue; }
        if (!strcmp(argument,  "--no-sparse")) { LZ5IO_setSparseFile(0); continue; }
        if (!strcmp(argument,  "--verbose")) { displayLevel=4; continue; }
        if (!strcmp(argument,  "--quiet")) { if (displayLevel) displayLevel--; quietExplicit = 1; continue; }
        if (!strcmp(argument,  "--json")) { g_json = 1; continue; }
        if (!strcmp(argument,  "--version")) { version_advanced(); free((void*)inFileNames); return 0; }
        if (!strcmp(argument,  "--help")) { usage_advanced(); free((void*)inFileNames); return 0; }
        if (!strncmp(argument, "--output-dir=", 13)) { outputDir = argument + 13; if (outputDir[0]==0) badusage(); LZ5IO_setOutputDir(outputDir); continue; }
        if (!strcmp(argument,  "--output-dir")) { if (i + 1 >= argc || argv[i+1][0]==0) badusage(); outputDir = argv[++i]; LZ5IO_setOutputDir(outputDir); continue; }
        if (!strncmp(argument, "--max-output=", 13)) {
            int ok; unsigned long long const v = LZ5IO_parseSize(argument + 13, &ok);
            if (!ok) badusage();
            LZ5IO_setMaxOutput(v);
            continue;
        }
        if (!strcmp(argument,  "--max-output")) {
            int ok; unsigned long long v;
            if (i + 1 >= argc) badusage();
            v = LZ5IO_parseSize(argv[++i], &ok);
            if (!ok) badusage();
            LZ5IO_setMaxOutput(v);
            continue;
        }
        if (!strncmp(argument, "--max-memory=", 13)) {
            int ok; unsigned long long const v = LZ5IO_parseSize(argument + 13, &ok);
            if (!ok) badusage();
            LZ5IO_setMaxMemory(v);
            continue;
        }
        if (!strcmp(argument,  "--max-memory")) {
            int ok; unsigned long long v;
            if (i + 1 >= argc) badusage();
            v = LZ5IO_parseSize(argv[++i], &ok);
            if (!ok) badusage();
            LZ5IO_setMaxMemory(v);
            continue;
        }
        if (!strncmp(argument, "--verify-max=", 13)) {
            int ok; unsigned long long const v = LZ5IO_parseSize(argument + 13, &ok);
            if (!ok) badusage();
            LZ5IO_setVerifyMax(v);
            continue;
        }
        if (!strcmp(argument,  "--verify-max")) {
            int ok; unsigned long long v;
            if (i + 1 >= argc) badusage();
            v = LZ5IO_parseSize(argv[++i], &ok);
            if (!ok) badusage();
            LZ5IO_setVerifyMax(v);
            continue;
        }
        if (!strcmp(argument,  "--verify")) { LZ5IO_setVerify(1); verifyExplicit = 1; continue; }
        if (!strcmp(argument,  "--no-verify")) { LZ5IO_setVerify(0); continue; }
        if (!strcmp(argument,  "--dry-run")) { LZ5IO_setDryRun(1); dryRun = 1; continue; }
        if (!strcmp(argument,  "--no-sync")) { LZ5IO_setNoSync(1); continue; }
        if (!strcmp(argument,  "--clean-temps")) { cleanTemps = 1; continue; }
        if (!strcmp(argument,  "--no-progress")) { LZ5IO_setProgressMode(2); continue; }
        if (!strncmp(argument, "--progress=", 11) || !strcmp(argument, "--progress")) {
            const char* v = (argument[10] == '=') ? argument + 11 : ((i + 1 < argc) ? argv[++i] : NULL);
            int const mode = (v != NULL) ? parsePresentationMode(v) : -1;
            if (mode < 0) badusage();
            LZ5IO_setProgressMode(mode);
            continue;
        }
        if (!strncmp(argument, "--color=", 8) || !strcmp(argument, "--color")) {
            const char* v = (argument[7] == '=') ? argument + 8 : ((i + 1 < argc) ? argv[++i] : NULL);
            int const mode = (v != NULL) ? parsePresentationMode(v) : -1;
            if (mode < 0) badusage();
            LZ5IO_setColorMode(mode);
            continue;
        }
        if (!strcmp(argument,  "--keep")) { continue; }   /* keep source file (default anyway; just for xz/lzma compatibility) */


        /* Short commands (note : aggregated short commands are allowed) */
        if (argument[0]=='-')
        {
            /* '-' means stdin/stdout */
            if (argument[1]==0)
            {
                if (!input_filename) input_filename=stdinmark;
                else output_filename=stdoutmark;
            }

            while (argument[1]!=0)
            {
                argument ++;

                if ((*argument>='0') && (*argument<='9'))
                {
                    cLevel = 0;
                    while ((*argument >= '0') && (*argument <= '9'))
                    {
                        if (cLevel < 100000) {   /* saturate: no signed overflow on long digit strings */
                            cLevel *= 10;
                            cLevel += *argument - '0';
                        }
                        argument++;
                    }
                    argument--;
                    continue;
                }

                switch(argument[0])
                {
                    /* Display help */
                case 'V': version_advanced(); goto _cleanup;   /* Version */
                case 'h': usage_advanced(); goto _cleanup;
                case 'H': usage_longhelp(); goto _cleanup;

                    /* Compression (default) */
                case 'z': forceCompress = 1; break;

                    /* Decoding */
                case 'd': decode=1; break;

                    /* Force stdout, even if stdout==console */
                case 'c': forceStdout=1; output_filename=stdoutmark; displayLevel=1; break;

                    /* Test integrity */
                case 't': decode=1; LZ5IO_setOverwrite(1); output_filename=nulmark; testMode = 1; break;

                    /* Overwrite */
                case 'f': LZ5IO_setOverwrite(1); break;

                    /* Verbose mode */
                case 'v': displayLevel=4; break;

                    /* Quiet mode */
                case 'q': if (displayLevel) displayLevel--; quietExplicit = 1; break;

                    /* keep source file (default anyway, so useless) (for xz/lzma compatibility) */
                case 'k': break;

                    /* Exact output path (c-ex common option) */
                case 'o':
                    if (argument[1] == '=') {   /* -o=FILE */
                        if (argument[2] == 0) badusage();
                        output_filename = argument + 2;
                        outputExplicit = 1;
                        argument += strlen(argument) - 1;   /* the value is not a cluster of options */
                        break;
                    }
                    if (argument[1] != 0) badusage();   /* values are separate or with =, never glued */
                    if (i + 1 >= argc) badusage();
                    output_filename = argv[++i];
                    outputExplicit = 1;
                    break;

                    /* Dry run (c-ex common option) */
                case 'n': LZ5IO_setDryRun(1); dryRun = 1; break;

                    /* Modify Block Properties */
                case 'B':
                    while (argument[1]!=0)
                    {
                        int exitBlockProperties=0;
                        switch(argument[1])
                        {
                  //      case 'D': LZ5IO_setBlockMode(LZ5IO_blockLinked); argument++; break;
                        case 'X': LZ5IO_setBlockChecksumMode(1); argument ++; break;   /* currently disabled */
                        default : 
                            {
                                long const B = strtol(argument+1, NULL, 10);
                                if (B >= 1 && B <= 7)
                                {
                                    blockSize = LZ5IO_setBlockSizeID((int)B);
                                //    printf("LZ5IO_setBlockSizeID %d %d\n", B, blockSize);
                                    BMK_setBlocksize(blockSize);
                                    argument++;
                                }
                                else                                                            
                                    exitBlockProperties=1;
                                break;
                            }
                        }
                        if (exitBlockProperties) break;
                    }
                    break;

                    /* Benchmark */
                case 'b': bench=1; multiple_inputs=1;
                    if (inFileNames == NULL)
                        inFileNames = (const char**) malloc(argc * sizeof(char*));
                    break;

                    /* Treat non-option args as input files.  See https://code.google.com/p/lz5/issues/detail?id=151 */
                case 'm': multiple_inputs=1;
                    if (inFileNames == NULL)
                        inFileNames = (const char**) malloc(argc * sizeof(char*));
                    break;

                    /* Modify Nb Iterations (benchmark only) */
                case 'i':
                    {
                        unsigned iters = 0;
                        while ((argument[1] >='0') && (argument[1] <='9'))
                        {
                            if (iters < 99) {   /* documented range is 1..9; larger values act as 99 */
                                iters *= 10;
                                iters += argument[1] - '0';
                                if (iters > 99) iters = 99;
                            }
                            argument++;
                        }
                        BMK_setNbIterations(iters);
                    }
                    break;

                    /* Pause at the end (hidden option) */
                case 'p': main_pause=1; BMK_setPause(); break;

                    /* Specific commands for customized versions */
                EXTENDED_ARGUMENTS;

                    /* Unrecognised command */
                default : badusage();
                }
            }
            continue;
        }

        /* Store in *inFileNames[] if -m is used. */
_positional:
        if (collectAll) { inFileNames[ifnIdx++]=argument; continue; }
        if (multiple_inputs) { inFileNames[ifnIdx++]=argument; continue; }

        /* Store first non-option arg in input_filename to preserve original cli logic. */
        if (!input_filename) { input_filename=argument; continue; }

        /* Second non-option arg in output_filename to preserve original cli logic. */
        if (outputExplicit) badusage();
        if (!output_filename)
        {
            output_filename=argument;
            if (!strcmp (output_filename, nullOutput)) output_filename = nulmark;
            continue;
        }

        /* A third positional argument is a usage error for the common commands. */
        if (g_newCli && !multiple_inputs) badusage();
        DISPLAYLEVEL(1, "lz5: %s won't be used ! Do you want multiple input files (-m) ? \n", argument);
    }

    /* -o - means standard output, like the positional '-' */
    if (outputExplicit && output_filename != NULL && !strcmp(output_filename, "-")) { output_filename = stdoutmark; forceStdout = 1; }

    /* t verifies in memory and never writes: it takes no output option */
    if (testMode) {
        if (outputExplicit || outputDir != NULL || !strcmp(output_filename, stdoutmark)) {
            DISPLAYLEVEL(1, "lz5: t does not write: -o, --output-dir and -c are not allowed\n");
            badusage();
        }
        LZ5IO_setTestOnly(1);
    }
    LZ5IO_setQuietExplicit(quietExplicit);

    if (cleanTemps) {
        int removed = 0;
        if (dryRun) {
            DISPLAYLEVEL(2, "would remove old temporary files\n");
        } else {
            removed += LZ5IO_cleanTemps(NULL);
            if (outputDir != NULL) removed += LZ5IO_cleanTemps(outputDir);
            DISPLAYLEVEL(2, "Removed %d old temporary file(s)\n", removed);
        }
        /* --clean-temps alone is an action, not a compression request. */
        if (g_command == CMD_NONE && input_filename == NULL && ifnIdx == 0) return 0;
    }

    DISPLAYLEVEL(3, WELCOME_MESSAGE);
    if (!decode) DISPLAYLEVEL(4, "Blocks size : %i KB\n", blockSize>>10);

    /* -m and -b take their files from the command line : there must be one */
    if (multiple_inputs && (ifnIdx == 0)) { DISPLAYLEVEL(1, "lz5: %s needs at least one file name\n", bench ? "-b" : "-m"); badusage(); }
    if (multiple_inputs && outputExplicit) { DISPLAYLEVEL(1, "lz5: -o cannot be combined with multiple files\n"); badusage(); }

    /* Commands that do not go through the compressor/decompressor */
    if (g_command == CMD_SELFTEST) {
        int result;
        if (ifnIdx || input_filename || output_filename) badusage();
        LZ5IO_setNotificationLevel(displayLevel);
        free((void*)inFileNames);
        result = LZ5IO_selftest();
        return result;
    }
    if (g_command == CMD_LIST || g_command == CMD_INFO) {
        int failures = 0;
        unsigned k;
        if (ifnIdx == 0) {
            DISPLAYLEVEL(1, "lz5: %s needs at least one file name\n", g_command == CMD_LIST ? "list" : "info");
            badusage();
        }
        LZ5IO_setNotificationLevel(displayLevel);
        for (k=0; k<ifnIdx; k++) {
            int const rc = (g_command == CMD_LIST)
                ? LZ5IO_listFileName(inFileNames[k], g_json)
                : LZ5IO_infoFileName(inFileNames[k], g_json);
            if (rc) failures = 1;
        }
        free((void*)inFileNames);
        return failures ? 1 : 0;
    }

    /* No input filename ==> use stdin */
    if (multiple_inputs) input_filename = inFileNames[0], output_filename = (const char*)(inFileNames[0]);
    if(!input_filename) { input_filename=stdinmark; }

    /* Check if input is defined as console; trigger an error in this case */
    if (!strcmp(input_filename, stdinmark) && IS_CONSOLE(stdin) )
    {
        DISPLAYLEVEL(1, "lz5: refusing to read from a console\n");
        exit(1);
    }

    /* Check if benchmark is selected */
    if (bench)
    {
        int bmkResult = BMK_benchFiles(inFileNames, ifnIdx, cLevel);
        free((void*)inFileNames);
        return bmkResult;
    }

    /* No output filename ==> try to select one automatically (when possible) */
    while (!output_filename)
    {
        if (!IS_CONSOLE(stdout) && outputDir == NULL) { output_filename=stdoutmark; break; }   /* Default to stdout whenever possible (i.e. not a console) */
        if ((!decode) && !(forceCompress))   /* auto-determine compression or decompression, based on file extension */
        {
            size_t l = strlen(input_filename);
            if (l > 4 && !strcmp(input_filename+(l-4), LZ5_EXTENSION)) decode=1;
        }
        if (!decode)   /* compression to file */
        {
            size_t l = strlen(input_filename);
            dynNameSpace = (char*)calloc(1,l+5);
			if (dynNameSpace==NULL) exit(1);
            strcpy(dynNameSpace, input_filename);
            strcat(dynNameSpace, LZ5_EXTENSION);
            output_filename = dynNameSpace;
            DISPLAYLEVEL(2, "Compressed filename will be : %s \n", output_filename);
            break;
        }
        /* decompression to file (automatic name will work only if input filename has correct format extension) */
        {
            size_t outl;
            size_t inl = strlen(input_filename);
            dynNameSpace = (char*)calloc(1,inl+1);
			if (dynNameSpace==NULL) exit(1);
            strcpy(dynNameSpace, input_filename);
            outl = inl;
            if (inl>4)
                while ((outl >= inl-4) && (input_filename[outl] ==  extension[outl-inl+4])) dynNameSpace[outl--]=0;
            if (outl != inl-5) { DISPLAYLEVEL(1, "lz5: Cannot determine an output filename\n"); badusage(); }
            output_filename = dynNameSpace;
            DISPLAYLEVEL(2, "Decoding file %s \n", output_filename);
        }
    }

    /* --output-dir applies to automatic names only; -o and explicit names win. */
    if (outputDir != NULL && dynNameSpace != NULL) {
        char* joined = LZ5IO_joinDir(outputDir, dynNameSpace);
        if (joined == NULL) exit(1);
        free(dynNameSpace);
        dynNameSpace = joined;
        output_filename = joined;
    }

    /* --verify with --stdout buffers the output up to --verify-max. */
    if (verifyExplicit && !decode && !strcmp(output_filename, stdoutmark)) {
        if (!strcmp(input_filename, stdinmark)) {
            DISPLAYLEVEL(1, "lz5: --verify requires a file input\n");
            badusage();
        }
        LZ5IO_setVerifyStdout(1);
    }

    /* Check if output is defined as console; trigger an error in this case */
    if (!strcmp(output_filename,stdoutmark) && !forceStdout && IS_CONSOLE(stdout))
    {
        DISPLAYLEVEL(1, "lz5: refusing to write to console without -c\n");
        exit(1);
    }

    /* Downgrade notification level in pure pipe mode (stdin + stdout) and multiple file mode */
    if (!strcmp(input_filename, stdinmark) && !strcmp(output_filename,stdoutmark) && (displayLevel==2)) displayLevel=1;
    if ((multiple_inputs) && (displayLevel==2)) displayLevel=1;


    /* IO Stream/File */
    LZ5IO_setNotificationLevel(displayLevel);
    if (decode)
    {
      if (multiple_inputs)
        operationResult = LZ5IO_decompressMultipleFilenames(inFileNames, ifnIdx, LZ5_EXTENSION);
      else
        operationResult = DEFAULT_DECOMPRESSOR(input_filename, output_filename);
    }
    else
    {
      /* compression is default action */
      {
        if (multiple_inputs)
          operationResult = LZ5IO_compressMultipleFilenames(inFileNames, ifnIdx, LZ5_EXTENSION, cLevel);
        else
          operationResult = DEFAULT_COMPRESSOR(input_filename, output_filename, cLevel);
      }
    }

_cleanup:
    if (main_pause) waitEnter();
    free(dynNameSpace);
    free((void*)inFileNames);
    return operationResult;
}
