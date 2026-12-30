// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
 */

/*
  The alignment assertions of the public entries (debug builds): every
  buffer argument of every public buffer function must be aligned to 16
  bytes, as pffft.h promises, whatever the backend itself needs.

  Each case calls a function with one pointer 4, 8 or 12 bytes off a 16-byte
  boundary in a child process, which must end through the failed assertion
  of that pointer (the abort it raises, caught in the child, so that no
  core dump is written): the child's error output must name the assertion's
  expression (PFFFT_API_ALIGNED(<pointer>)), so that a later assertion in a
  driver or in an internal zreorder cannot stand in for it, and any other
  way of ending fails the case. One more case per operand of zreorder
  and the spectral functions puts the misaligned pointer into a page that cannot be read: a
  function that reads its operands before checking them ends the child
  another way.

  Skipped (77) where assertions are off (NDEBUG), on systems without fork()
  (see T_ALIGN_TESTS), and where no child process can be created at run
  time.
  PFFFT_TEST_REQUIRE_WIDE=1 makes a missing 8-lane backend a failure, and
  PFFFT_TEST_REQUIRE_V3=1 missing 4-lane FMA transforms. Native cases run
  the native code (PFFFT_BACKEND_NO_V3); the prefetch case its prefetching
  passes where the build has them.
*/

/* CMake defines _DEFAULT_SOURCE (fork, mmap and MAP_ANONYMOUS with -std=c99
   on glibc) and _DARWIN_C_SOURCE on Unix systems */
#ifdef __APPLE__
#include <TargetConditionals.h>
#endif
/* fork() exists on Unix systems that create processes (Emscripten and WASI
   define __unix__ but cannot) and, of Apple's, on macOS (the SDKs mark it
   unavailable on tvOS and watchOS) */
#if !defined(NDEBUG)                                                                                                   \
    && ((defined(__unix__) && !defined(__EMSCRIPTEN__) && !defined(__wasi__))                                          \
        || (defined(__APPLE__) && defined(TARGET_OS_OSX) && TARGET_OS_OSX))
#define T_ALIGN_TESTS 1
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pffft.h"
#include "pffft_internal.h"

#ifndef T_ALIGN_TESTS
int
main(void) {
    printf("skipped: assertions are off or the system is not POSIX\n");
    return 77;
}
#else

#include <errno.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#if !defined(MAP_ANONYMOUS) && defined(MAP_ANON)
#define MAP_ANONYMOUS MAP_ANON
#endif

#define T_MAX_FLOATS 4096 /* real 512, complex 2048 */
#define T_PAD        16   /* floats in front of each buffer, for the offsets */

enum {
    OP_TRANSFORM,
    OP_TRANSFORM_ORDERED,
    OP_ZREORDER,
    OP_ZCONVOLVE_ACCUMULATE,
    OP_ZCONVOLVE_SCALE,
    OP_ZCONVOLVE,
    OP_ZCONVERT_ZP,
    OP_ZCONVOLVE_ZP,
    OP_COUNT,
};

static const char* const op_names[OP_COUNT] = {
    "transform",       "transform_ordered", "zreorder",    "zconvolve_accumulate",
    "zconvolve_scale", "zconvolve",         "zconvert_zp", "zconvolve_zp",
};

/* the pointer names of each operation, as its assertions name them; the
   last is the output */
static const char* const op_args[OP_COUNT][3] = {
    {"input", "output", "work"},
    {"input", "output", "work"},
    {"in", "out", NULL},
    {"a", "b", "ab"},
    {"a", "b", "ab"},
    {"a", "b", "ab"},
    {"in", "out", NULL},
    {"x", "hzp", "ab"},
};

/* three buffers, 64-byte aligned, each with T_PAD floats in front */
static float* g_buf[3];

static void
run_op(const PFFFT_Setup* s, int op, float* p[3]) {
    switch (op) {
        case OP_TRANSFORM: pffft_transform(s, p[0], p[1], p[2], PFFFT_FORWARD); break;
        case OP_TRANSFORM_ORDERED: pffft_transform_ordered(s, p[0], p[1], p[2], PFFFT_FORWARD); break;
        case OP_ZREORDER: pffft_zreorder(s, p[0], p[1], PFFFT_FORWARD); break;
        case OP_ZCONVOLVE_ACCUMULATE: pffft_zconvolve_accumulate(s, p[0], p[1], p[2], 1.0f); break;
        case OP_ZCONVOLVE_SCALE: pffft_zconvolve_scale(s, p[0], p[1], p[2], 1.0f); break;
        case OP_ZCONVOLVE: pffft_zconvolve(s, p[0], p[1], p[2]); break;
        case OP_ZCONVERT_ZP: (void)pffft_zconvert_zp(s, p[0], p[1], 1.0f); break;
        default: (void)pffft_zconvolve_zp(s, p[0], p[1], p[2]); break;
    }
}

static int g_fails, g_cases;

/* the child's exit status when the abort of a failed assertion reached it:
   caught, so that the system writes no core dump for each case */
#define T_ABORTED    134

/* waitpid, again after an interrupting signal: 1 with *status set, else 0 */
static int
wait_child(pid_t child, int* status) {
    pid_t r;
    do {
        r = waitpid(child, status, 0);
    } while (r < 0 && errno == EINTR);
    return r == child;
}

static void
on_abort(int sig) {
    (void)sig;
    _exit(T_ABORTED);
}

/* runs op with argument 'arg' at 'offset' bytes off its boundary, or, with
   'unreadable', 4 bytes into a page that cannot be read, in a child; checks
   that the child ended through the assertion of that argument */
static void
expect_assert(const PFFFT_Setup* s, const char* label, int op, int arg, int offset, int unreadable) {
    float* p[3];
    char expected[64], output[4096];
    size_t got = 0;
    int fd[2], status = 0, collected = 0, k;
    void* page = NULL;
    const long page_size = sysconf(_SC_PAGESIZE);
    pid_t child;
    for (k = 0; k < 3; ++k) {
        p[k] = op_args[op][k] ? g_buf[k] + T_PAD : NULL;
    }
    if (unreadable) {
        page = mmap(NULL, (size_t)page_size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (page == MAP_FAILED) {
            printf("FAIL: mmap\n");
            ++g_fails;
            return;
        }
        p[arg] = (float*)((char*)page + 4);
    } else {
        p[arg] = (float*)((char*)p[arg] + offset);
    }
    (void)snprintf(expected, sizeof expected, "PFFFT_API_ALIGNED(%s)", op_args[op][arg]);
    ++g_cases;
    (void)fflush(stdout);
    if (pipe(fd) != 0) {
        printf("FAIL: pipe\n");
        ++g_fails;
        return;
    }
    child = fork();
    if (child == 0) {
        (void)signal(SIGABRT, on_abort);
        /* the read end first: with stderr closed at the start, pipe() may
           have given it descriptor 2 */
        (void)close(fd[0]);
        if (fd[1] != 2) {
            if (dup2(fd[1], 2) != 2) {
                _exit(4);
            }
            (void)close(fd[1]);
        }
        run_op(s, op, p);
        _exit(3); /* the call returned */
    }
    (void)close(fd[1]);
    if (child > 0) {
        ssize_t n;
        while ((n = read(fd[0], output + got, sizeof output - 1 - got)) > 0 || (n < 0 && errno == EINTR)) {
            if (n > 0) {
                got += (size_t)n;
            }
        }
        collected = wait_child(child, &status);
    }
    (void)close(fd[0]);
    output[got] = '\0';
    if (page) {
        (void)munmap(page, (size_t)page_size);
    }
    if (!collected || !WIFEXITED(status) || WEXITSTATUS(status) != T_ABORTED || !strstr(output, expected)) {
        printf("FAIL: %s: %s with %s %s: ", label, op_names[op], op_args[op][arg],
               unreadable ? "in an unreadable page" : "misaligned");
        if (!collected) {
            printf("no status of the child");
        } else if (WIFSIGNALED(status)) {
            printf("signal %d", WTERMSIG(status));
        } else if (WIFEXITED(status)) {
            printf("exit %d", WEXITSTATUS(status));
        }
        printf(", expected the assertion %s; output: %.200s\n", expected, output);
        ++g_fails;
    }
}

/* every argument of every operation on a setup; 'spectral': also the
   zreorder and spectral cases */
static void
check_setup(const PFFFT_Setup* s, const char* label, int spectral) {
    static const int offsets[] = {4, 8, 12};
    int op, arg, k;
    for (op = 0; op < OP_COUNT; ++op) {
        if (op > OP_TRANSFORM_ORDERED && !spectral) {
            break;
        }
        for (arg = 0; arg < 3 && op_args[op][arg]; ++arg) {
            for (k = 0; k < 3; ++k) {
                expect_assert(s, label, op, arg, offsets[k], 0);
            }
            if (op >= OP_ZREORDER) {
                expect_assert(s, label, op, arg, 0, 1);
            }
        }
    }
}

static int
require_env(const char* name) {
    const char* v = getenv(name);
    return v != NULL && strcmp(v, "1") == 0;
}

typedef struct {
    const char* label;
    int n;
    pffft_transform_t t;
    int backend;
    int spectral;
} t_case;

int
main(void) {
    /* the native cases with the native code (PFFFT_BACKEND_NO_V3), and
       without the prefetching passes but in the case that asks for them
       (split setups may prefetch by default); the 4-lane FMA transforms
       have cases of their own */
    enum {
        NATIVE = PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_NO_V3,
        NATIVE_BF = NATIVE | PFFFT_BACKEND_BREADTH_FIRST | PFFFT_BACKEND_NO_PREFETCH,
        /* a length with functions of its own (pffft_short_tu.c) */
        SHORT = NATIVE_BF | PFFFT_BACKEND_NO_LINES,
        V3 = PFFFT_BACKEND_NATIVE | PFFFT_BACKEND_V3,
    };

    static const t_case cases[] = {
        {"native real 128", 128, PFFFT_REAL, NATIVE_BF | PFFFT_BACKEND_NO_SHORT, 1},
        {"native complex 64", 64, PFFFT_COMPLEX, NATIVE_BF | PFFFT_BACKEND_NO_SHORT, 1},
        {"native real 128, its own functions", 128, PFFFT_REAL, SHORT, 1},
        {"native complex 64, its own functions", 64, PFFFT_COMPLEX, SHORT, 1},
        {"native real 512 split", 512, PFFFT_REAL, NATIVE | PFFFT_BACKEND_SPLIT | PFFFT_BACKEND_NO_PREFETCH, 0},
        {"native complex 2048 split", 2048, PFFFT_COMPLEX, NATIVE | PFFFT_BACKEND_SPLIT | PFFFT_BACKEND_NO_PREFETCH, 0},
        {
            "native complex 1024 depth first",
            1024,
            PFFFT_COMPLEX,
            NATIVE | PFFFT_BACKEND_DEPTH_FIRST | PFFFT_BACKEND_NO_SPLIT,
            0,
        },
        {
            "native real 512 prefetch",
            512,
            PFFFT_REAL,
            NATIVE | PFFFT_BACKEND_BREADTH_FIRST | PFFFT_BACKEND_NO_SPLIT | PFFFT_BACKEND_PREFETCH,
            0,
        },
        {"4-lane FMA real 128", 128, PFFFT_REAL, V3 | PFFFT_BACKEND_BREADTH_FIRST, 1},
        {"4-lane FMA complex 64", 64, PFFFT_COMPLEX, V3 | PFFFT_BACKEND_BREADTH_FIRST, 1},
        {"4-lane FMA real 512 split", 512, PFFFT_REAL, V3 | PFFFT_BACKEND_SPLIT, 0},
        {
            "4-lane FMA complex 1024 depth first",
            1024,
            PFFFT_COMPLEX,
            V3 | PFFFT_BACKEND_DEPTH_FIRST | PFFFT_BACKEND_NO_SPLIT,
            0,
        },
        {"8-lane real 128", 128, PFFFT_REAL, PFFFT_BACKEND_W8 | PFFFT_BACKEND_NO_SPLIT, 1},
        {"8-lane complex 64", 64, PFFFT_COMPLEX, PFFFT_BACKEND_W8 | PFFFT_BACKEND_BREADTH_FIRST, 1},
        {"8-lane real 512 split", 512, PFFFT_REAL, PFFFT_BACKEND_W8 | PFFFT_BACKEND_SPLIT, 0},
        {
            "8-lane complex 2048 depth first",
            2048,
            PFFFT_COMPLEX,
            PFFFT_BACKEND_W8 | PFFFT_BACKEND_DEPTH_FIRST | PFFFT_BACKEND_NO_SPLIT,
            0,
        },
    };
    int i, k, w8_missing = 0, v3_missing = 0, status = 0;
    pid_t probe;
    /* the children's status is collected with waitpid: not with SIGCHLD
       ignored, as a parent may leave it */
    (void)signal(SIGCHLD, SIG_DFL);
    /* a child process at all, and its status: else nothing here can run */
    probe = fork();
    if (probe < 0) {
        printf("skipped: no child process can be created\n");
        return 77;
    }
    if (probe == 0) {
        _exit(0);
    }
    if (!wait_child(probe, &status)) {
        printf("skipped: the status of a child process cannot be collected\n");
        return 77;
    }
    for (i = 0; i < 3; ++i) {
        g_buf[i] = (float*)pffft_aligned_malloc(sizeof(float) * (T_MAX_FLOATS + 2 * T_PAD));
        if (!g_buf[i]) {
            printf("FAIL: allocation\n");
            return 1;
        }
        for (k = 0; k < T_MAX_FLOATS + 2 * T_PAD; ++k) {
            g_buf[i][k] = (float)(k % 7) - 3.0f;
        }
    }
    for (i = 0; i < (int)(sizeof(cases) / sizeof(cases[0])); ++i) {
        PFFFT_Setup* s = pffft_internal_new_setup(cases[i].n, cases[i].t, cases[i].backend);
        const int v3 = (cases[i].backend & PFFFT_BACKEND_V3) != 0;
        if (!s) {
            if ((cases[i].backend & 0xff) == PFFFT_BACKEND_W8) {
                ++w8_missing;
            } else if (v3) {
                ++v3_missing;
            } else {
                printf("FAIL: %s: no setup\n", cases[i].label);
                ++g_fails;
            }
            continue;
        }
        /* the backend that was asked for: an 8-lane request must not run
           native code */
        if (pffft_setup_simd_size(s) != ((cases[i].backend & 0xff) == PFFFT_BACKEND_W8 ? 8 : pffft_simd_size())) {
            printf("FAIL: %s: %d lanes, not those of the requested backend\n", cases[i].label,
                   pffft_setup_simd_size(s));
            ++g_fails;
        }
        /* and its code: the 4-lane FMA transforms or the native ones, and
           the prefetching passes where asked for and built */
        if (pffft_internal_v3_passes(s) != v3
            || pffft_internal_prefetch_passes(s)
                   != ((cases[i].backend & PFFFT_BACKEND_PREFETCH) && pffft_internal_has_prefetch()
                       && pffft_setup_simd_size(s) == 4)) {
            printf("FAIL: %s: 4-lane FMA transforms %d, prefetching %d, not the code asked for\n", cases[i].label,
                   pffft_internal_v3_passes(s), pffft_internal_prefetch_passes(s));
            ++g_fails;
        }
        if ((pffft_internal_short(s) != 0) != (cases[i].backend == SHORT && pffft_internal_has_short())) {
            printf("FAIL: %s: function of its own %d, not the code asked for\n", cases[i].label,
                   pffft_internal_short(s));
            ++g_fails;
        }
        check_setup(s, cases[i].label, cases[i].spectral);
        pffft_destroy_setup(s);
    }
    /* the one-lane build's complex transform of one point returns early */
    if (pffft_is_valid_size(1, PFFFT_COMPLEX)) {
        PFFFT_Setup* s = pffft_new_setup(1, PFFFT_COMPLEX);
        if (s) {
            check_setup(s, "complex 1", 0);
            pffft_destroy_setup(s);
        }
    }
    if (w8_missing) {
        printf("8-lane backend: not available, %d setups skipped\n", w8_missing);
        if (require_env("PFFFT_TEST_REQUIRE_WIDE")) {
            printf("FAIL: PFFFT_TEST_REQUIRE_WIDE=1 requires the 8-lane backend\n");
            ++g_fails;
        }
    }
    if (v3_missing) {
        printf("4-lane FMA transforms: not available, %d setups skipped\n", v3_missing);
        if (require_env("PFFFT_TEST_REQUIRE_V3")) {
            printf("FAIL: PFFFT_TEST_REQUIRE_V3=1 requires the 4-lane FMA transforms\n");
            ++g_fails;
        }
    }
    for (i = 0; i < 3; ++i) {
        pffft_aligned_free(g_buf[i]);
    }
    printf("%d of %d cases failed (%s)\n", g_fails, g_cases, pffft_simd_arch());
    return g_fails != 0;
}
#endif
