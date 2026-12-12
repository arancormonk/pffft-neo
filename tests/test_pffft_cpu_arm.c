// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
 */

/*
  Tests of src/pffft_cpu_arm.h, the Arm CPU classes, on every target: the
  parsers of the sysfs texts, the class of a MIDR, the scan of a system
  through fake readers (results, and which files it reads), the rows of
  the classes and when a setup needs the class, the cached lookup and its
  publication under two concurrent first callers (GCC and Clang, with
  threads), and the sysfs readers on fixture directories.

  usage: test_pffft_cpu_arm FIXTURES
  FIXTURES is the directory that tests/CMakeLists.txt fills with one
  directory per fixture system (its 'possible' list and cpuN/regs/
  identification/midr_el1 files); this test writes the fixtures that
  CMake cannot (a NUL byte, a list of exactly the buffer size) into the
  directories 'nulbyte' and 'full' there.

  Prints one line per failing check and exits with a non-zero status if
  any check failed.
*/

/* the system calls of pffft_cpu_arm.h's Linux readers (see pffft.c) */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE 1
#endif

#include <limits.h>
#if !defined(_WIN32)
#include <fcntl.h>
#include <unistd.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* pffft_pass_config.h needs SIMD_SZ; its thresholds do not depend on it */
#ifndef SIMD_SZ
#define SIMD_SZ 4
#endif
#include "pffft_pass_config.h"
#include "pffft_cpu_arm.h"

#if defined(PFFFT_TEST_THREADS) && defined(__GNUC__)
#include <pthread.h>
#define T_THREADS 1
#else
#define T_THREADS 0
#endif

#define T_A53       "0x00000000410fd034\n" /* Cortex-A53 r0p4 */
#define T_A53_R0P0  "0x00000000410fd030\n"
#define T_A53_R1P0  "0x00000000411fd030"   /* another variant, no newline */
#define T_A55       "0x00000000412fd050\n" /* Cortex-A55 r2p0 */
#define T_A72       "0x00000000410fd083\n"
#define T_A76       "0x00000000414fd0b1\n"
#define T_N1        "0x00000000413fd0c1\n"
#define T_OTHER_IMP "0x00000000610fd030\n" /* another implementer, part 0xd03 */
#define T_HIGH_BITS "0x00000001410fd034\n" /* reserved upper half not 0 */

static int fails;

static void
t_fail(const char* what, int line) {
    printf("FAIL line %d: %s\n", line, what);
    ++fails;
}

#define T_CHECK(cond)                                                                                                  \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            t_fail(#cond, __LINE__);                                                                                   \
        }                                                                                                              \
    } while (0)

/* a fake system: the 'possible' text (NULL: unreadable) and the midr_el1
   text of each CPU (NULL: unreadable), and the reads the scan made */
#define T_CPUS 16

typedef struct {
    const char* list;
    const char* midr[T_CPUS];
    int list_reads, midr_reads, last_cpu;
} t_system;

/* src into buf of size bytes as a reader must: whole, or -1 */
static int
t_copy(const char* src, char* buf, int size) {
    const size_t len = strlen(src);
    if (len >= (size_t)size) {
        return -1;
    }
    memcpy(buf, src, len + 1);
    return (int)len;
}

static int
t_read_list(void* ctx, char* buf, int size) {
    t_system* sys = (t_system*)ctx;
    ++sys->list_reads;
    return sys->list ? t_copy(sys->list, buf, size) : -1;
}

static int
t_read_midr(void* ctx, int cpu, char* buf, int size) {
    t_system* sys = (t_system*)ctx;
    ++sys->midr_reads;
    sys->last_cpu = cpu;
    if (cpu < 0 || cpu >= T_CPUS || !sys->midr[cpu]) {
        return -1;
    }
    return t_copy(sys->midr[cpu], buf, size);
}

/* the class of a fake system and PFFFT_ARM_ONLY_A53 (pffft_arm_scan_info()),
   with the reads of that scan counted; pffft_arm_scan() must give the same
   class */
static int
t_scan(t_system* sys) {
    pffft_arm_cpu_ops ops;
    int cls, info;
    ops.read_cpu_list = t_read_list;
    ops.read_cpu_midr = t_read_midr;
    ops.ctx = sys;
    cls = pffft_arm_scan(&ops);
    sys->list_reads = sys->midr_reads = 0;
    sys->last_cpu = -1;
    info = pffft_arm_scan_info(&ops);
    if (cls != (info & PFFFT_ARM_CLASS_MASK)) {
        printf("  (class %d, info %#x)\n", cls, (unsigned)info);
        t_fail("pffft_arm_scan", __LINE__);
    }
    return info;
}

/* the CPUs of a list text, or -1 if pffft_arm_next_range() rejects it */
static int
t_count_cpus(const char* text) {
    const char* p = text;
    int lo, hi, more, count = 0;
    while ((more = pffft_arm_next_range(&p, &lo, &hi)) > 0) {
        count += hi - lo + 1;
    }
    return more == 0 ? count : -1;
}

static void
test_parsers(void) {
    static const struct {
        const char* text;
        int cpus; /* -1: rejected */
    } lists[] = {
        {"0-3\n", 4},        {"0-3", 4},     {"0", 1},    {"0,2-3,8\n", 4}, {"0-2,8", 4},
        {"4095", 1},         {"", 0},        {"\n", 0},   {"0-3x", -1},     {"3-1", -1},
        {",0", -1},          {"0,", -1},     {"0-", -1},  {"-1", -1},       {"4096", -1},
        {"0-4096", -1},      {"0\n\n", -1},  {" 0", -1},  {"0 ", -1},       {"0,,1", -1},
        {"99999999999", -1}, {"0-3\nx", -1}, {"0;1", -1}, {"+1", -1},
    };

    static const struct {
        const char* text;
        int ok;
        unsigned long long value;
    } midrs[] = {
        {"0x00000000410fd034\n", 1, 0x410fd034ULL},
        {"0x410fd034", 1, 0x410fd034ULL},
        {"0x410FD034", 1, 0x410fd034ULL},
        {"0xffffffffffffffff", 1, 0xffffffffffffffffULL},
        {"0x0", 1, 0},
        {"", 0, 0},
        {"0x", 0, 0},
        {"0x\n", 0, 0},
        {"410fd034", 0, 0},
        {"0X410fd034", 0, 0},
        {"0x410fd034 ", 0, 0},
        {"0x410fd034\n\n", 0, 0},
        {"0x410fd034\nx", 0, 0},
        {"0x1ffffffffffffffff", 0, 0},
        {"0x41g", 0, 0},
        {" 0x410fd034", 0, 0},
    };

    size_t i;
    for (i = 0; i < sizeof(lists) / sizeof(lists[0]); ++i) {
        const int got = t_count_cpus(lists[i].text);
        if (got != lists[i].cpus) {
            printf("  (list \"%s\": %d CPUs, expected %d)\n", lists[i].text, got, lists[i].cpus);
            t_fail("CPU list parser", __LINE__);
        }
    }
    for (i = 0; i < sizeof(midrs) / sizeof(midrs[0]); ++i) {
        unsigned long long v = 12345;
        const int ok = pffft_arm_parse_midr(midrs[i].text, &v);
        if (ok != midrs[i].ok || (ok && v != midrs[i].value)) {
            printf("  (midr \"%s\": %d 0x%llx)\n", midrs[i].text, ok, v);
            t_fail("MIDR parser", __LINE__);
        }
    }
}

static void
test_midr_class(void) {
    T_CHECK(pffft_arm_midr_class(0x410fd034ULL) == PFFFT_ARM_CLASS_A53);
    T_CHECK(pffft_arm_midr_class(0x411fd030ULL) == PFFFT_ARM_CLASS_A53);
    T_CHECK(pffft_arm_midr_class(0x412fd050ULL) == PFFFT_ARM_CLASS_A53);
    T_CHECK(pffft_arm_midr_class(0x410fd05fULL) == PFFFT_ARM_CLASS_A53);
    T_CHECK(pffft_arm_midr_class(0x410fd083ULL) == PFFFT_ARM_CLASS_OTHER); /* A72 */
    T_CHECK(pffft_arm_midr_class(0x414fd0b1ULL) == PFFFT_ARM_CLASS_OTHER); /* A76 */
    T_CHECK(pffft_arm_midr_class(0x413fd0c1ULL) == PFFFT_ARM_CLASS_OTHER); /* N1 */
    T_CHECK(pffft_arm_midr_class(0x410fd040ULL) == PFFFT_ARM_CLASS_OTHER); /* A35 */
    T_CHECK(pffft_arm_midr_class(0x610fd030ULL) == PFFFT_ARM_CLASS_OTHER);
    T_CHECK(pffft_arm_midr_class(0x1410fd034ULL) == PFFFT_ARM_CLASS_OTHER);
    T_CHECK(pffft_arm_midr_class(0) == PFFFT_ARM_CLASS_OTHER);
}

/* one fake system: its class and the reads the scan made (-1: any) */
static void
t_case(const char* what, t_system* sys, int cls, int midr_reads, int last_cpu) {
    const int got = t_scan(sys);
    if (got != cls || sys->list_reads != 1 || (midr_reads >= 0 && sys->midr_reads != midr_reads)
        || (last_cpu >= 0 && sys->last_cpu != last_cpu)) {
        printf("  (%s: class %d, expected %d; %d list and %d MIDR reads, expected 1 and %d, last CPU %d)\n", what, got,
               cls, sys->list_reads, sys->midr_reads, midr_reads, sys->last_cpu);
        t_fail("scan", __LINE__);
    }
}

static void
test_scan(void) {
    t_system s;
    memset(&s, 0, sizeof(s));
    s.list = "0-3\n";
    s.midr[0] = s.midr[1] = s.midr[2] = s.midr[3] = T_A53;
    t_case("4x A53", &s, PFFFT_ARM_CLASS_A53 | PFFFT_ARM_ONLY_A53, 4, 3);
    s.midr[1] = T_A53_R0P0;
    s.midr[3] = T_A53_R1P0;
    t_case("A53 of other variants and revisions", &s, PFFFT_ARM_CLASS_A53 | PFFFT_ARM_ONLY_A53, 4, 3);
    s.midr[0] = s.midr[1] = s.midr[2] = s.midr[3] = T_A55;
    t_case("4x A55", &s, PFFFT_ARM_CLASS_A53, 4, 3);
    s.midr[0] = s.midr[1] = T_A53;
    t_case("2x A53 + 2x A55", &s, PFFFT_ARM_CLASS_A53, 4, 3);
    s.midr[0] = s.midr[1] = s.midr[2] = T_A53;
    t_case("3x A53 + an A55 last", &s, PFFFT_ARM_CLASS_A53, 4, 3);
    s.midr[2] = s.midr[3] = T_A72;
    t_case("2x A53 + 2x A72", &s, PFFFT_ARM_CLASS_OTHER, 3, 2);
    s.midr[0] = s.midr[1] = T_A55;
    s.midr[2] = s.midr[3] = T_A76;
    t_case("2x A55 + 2x A76", &s, PFFFT_ARM_CLASS_OTHER, 3, 2);
    s.midr[0] = s.midr[1] = s.midr[2] = s.midr[3] = T_N1;
    t_case("4x N1", &s, PFFFT_ARM_CLASS_OTHER, 1, 0);
    s.midr[0] = s.midr[1] = s.midr[2] = s.midr[3] = T_OTHER_IMP;
    t_case("another implementer", &s, PFFFT_ARM_CLASS_OTHER, 1, 0);
    s.midr[0] = s.midr[1] = s.midr[2] = s.midr[3] = T_HIGH_BITS;
    t_case("upper half set", &s, PFFFT_ARM_CLASS_OTHER, 1, 0);
    s.midr[0] = s.midr[1] = s.midr[2] = s.midr[3] = T_A53;
    s.midr[3] = NULL;
    t_case("last CPU unreadable (offline)", &s, PFFFT_ARM_CLASS_OTHER, 4, 3);
    s.midr[3] = "";
    t_case("last CPU empty", &s, PFFFT_ARM_CLASS_OTHER, 4, 3);
    s.midr[3] = "0x00000000410fd034\n\n";
    t_case("last CPU with a second newline", &s, PFFFT_ARM_CLASS_OTHER, 4, 3);
    s.midr[3] = T_A53;
    s.list = NULL;
    t_case("list unreadable", &s, PFFFT_ARM_CLASS_OTHER, 0, -1);
    s.list = "";
    t_case("no CPU", &s, PFFFT_ARM_CLASS_OTHER, 0, -1);
    s.list = "\n";
    t_case("no CPU, newline", &s, PFFFT_ARM_CLASS_OTHER, 0, -1);
    s.list = "0-3x";
    t_case("garbage after the list", &s, PFFFT_ARM_CLASS_OTHER, -1, -1);
    s.list = "0-2,8\n";
    s.midr[8] = T_A72;
    t_case("sparse list, last CPU another part", &s, PFFFT_ARM_CLASS_OTHER, 4, 8);
    s.midr[8] = T_A53;
    t_case("sparse list of A53s", &s, PFFFT_ARM_CLASS_A53 | PFFFT_ARM_ONLY_A53, 4, 8);
    s.list = "0-2,9\n";
    t_case("sparse list, last CPU missing", &s, PFFFT_ARM_CLASS_OTHER, 4, 9);
}

static void
test_rows(void) {
    const unsigned long long other = (unsigned long long)(PFFFT_DEPTH_FIRST_MIN_BYTES);
    const unsigned long long a53 = (unsigned long long)(PFFFT_DEPTH_FIRST_MIN_BYTES_ARM_A53);
    const unsigned long long lo = other < a53 ? other : a53, hi = other < a53 ? a53 : other;
    int n;
    T_CHECK(pffft_arm_row(PFFFT_ARM_CLASS_OTHER)->df_min_bytes == other);
    T_CHECK(pffft_arm_row(PFFFT_ARM_CLASS_A53)->df_min_bytes == a53);
    T_CHECK(pffft_arm_row(PFFFT_ARM_CLASS_UNKNOWN)->df_min_bytes == other);
    T_CHECK(pffft_arm_row(PFFFT_ARM_CLASS_COUNT)->df_min_bytes == other);
    /* the class is needed exactly from the smallest threshold to below the
       largest, for the default schedule of complex setups */
    for (n = 16; n <= (1 << 22); n *= 2) {
        const unsigned long long bytes = 8ULL * (unsigned long long)n;
        const int needed = PFFFT_DEPTH_FIRST && bytes >= lo && bytes < hi;
        if (pffft_arm_class_needed(n, PFFFT_COMPLEX, PFFFT_DF_AUTO) != needed) {
            printf("  (complex %d: needed %d, expected %d)\n", n, !needed, needed);
            t_fail("pffft_arm_class_needed", __LINE__);
        }
        T_CHECK(!pffft_arm_class_needed(n, PFFFT_REAL, PFFFT_DF_AUTO));
        T_CHECK(!pffft_arm_class_needed(n, PFFFT_COMPLEX, PFFFT_DF_ON));
        T_CHECK(!pffft_arm_class_needed(n, PFFFT_COMPLEX, PFFFT_DF_OFF));
    }
    /* the sizes next to both ends of the interval of 8 N bytes, where
       they are sizes an int holds (thresholds need not be multiples of 8) */
    {
        const unsigned long long ends[2] = {lo, hi};
        int e;
        for (e = 0; e < 2; ++e) {
            const unsigned long long first = (ends[e] + 7) / 8; /* the smallest N with 8 N >= the end */
            unsigned long long m;
            for (m = first > 2 ? first - 2 : 1; m <= first + 1; ++m) {
                if (m <= (unsigned long long)INT_MAX) {
                    const int needed = PFFFT_DEPTH_FIRST && 8 * m >= lo && 8 * m < hi;
                    if (pffft_arm_class_needed((int)m, PFFFT_COMPLEX, PFFFT_DF_AUTO) != needed) {
                        printf("  (complex %llu next to %llu bytes: needed %d)\n", m, ends[e], !needed);
                        t_fail("pffft_arm_class_needed at a threshold", __LINE__);
                    }
                }
            }
        }
    }
    T_CHECK(!pffft_arm_class_needed(0, PFFFT_COMPLEX, PFFFT_DF_AUTO));
    T_CHECK(!pffft_arm_class_needed(-65536, PFFFT_COMPLEX, PFFFT_DF_AUTO));
}

#if defined(__GNUC__)
static int
t_cached(int* cache, t_system* sys) {
    pffft_arm_cpu_ops ops;
    ops.read_cpu_list = t_read_list;
    ops.read_cpu_midr = t_read_midr;
    ops.ctx = sys;
    return pffft_arm_cached_class(cache, &ops);
}

static void
test_cached(void) {
    t_system s;
    int cache = PFFFT_ARM_CLASS_UNKNOWN;
    memset(&s, 0, sizeof(s));
    s.list = "0-1\n";
    s.midr[0] = s.midr[1] = T_A53;
    T_CHECK(t_cached(&cache, &s) == PFFFT_ARM_CLASS_A53 && s.list_reads == 1 && s.midr_reads == 2);
    T_CHECK(cache == (PFFFT_ARM_CLASS_A53 | PFFFT_ARM_ONLY_A53));
    T_CHECK(pffft_arm_cached_info(&cache, NULL) == (PFFFT_ARM_CLASS_A53 | PFFFT_ARM_ONLY_A53));
    /* no further reads, also when the system would now say otherwise */
    s.midr[1] = T_A72;
    T_CHECK(t_cached(&cache, &s) == PFFFT_ARM_CLASS_A53 && s.list_reads == 1 && s.midr_reads == 2);
    /* an OTHER result is kept the same way */
    cache = PFFFT_ARM_CLASS_UNKNOWN;
    s.list_reads = s.midr_reads = 0;
    T_CHECK(t_cached(&cache, &s) == PFFFT_ARM_CLASS_OTHER && s.list_reads == 1);
    s.midr[1] = T_A53;
    T_CHECK(t_cached(&cache, &s) == PFFFT_ARM_CLASS_OTHER && s.list_reads == 1);
}
#endif

#if T_THREADS
/* two first callers whose scans overlap (each waits in its list read until
   both are in it) and see different systems: both must get the class that
   was published */
typedef struct {
    t_system sys;
    int* cache;
    int* arrived;
    int result;
} t_racer;

static int
t_read_list_waiting(void* ctx, char* buf, int size) {
    t_racer* r = (t_racer*)ctx;
    long spins = 0;
    __atomic_add_fetch(r->arrived, 1, __ATOMIC_SEQ_CST);
    while (__atomic_load_n(r->arrived, __ATOMIC_SEQ_CST) < 2 && ++spins < 2000000000L) {}
    return t_read_list(&r->sys, buf, size);
}

static int
t_read_midr_racer(void* ctx, int cpu, char* buf, int size) {
    return t_read_midr(&((t_racer*)ctx)->sys, cpu, buf, size);
}

static void*
t_race(void* arg) {
    t_racer* r = (t_racer*)arg;
    pffft_arm_cpu_ops ops;
    ops.read_cpu_list = t_read_list_waiting;
    ops.read_cpu_midr = t_read_midr_racer;
    ops.ctx = r;
    r->result = pffft_arm_cached_class(r->cache, &ops);
    return NULL;
}

static void
test_concurrent_first_calls(void) {
    int round;
    for (round = 0; round < 50; ++round) {
        int cache = PFFFT_ARM_CLASS_UNKNOWN, arrived = 0, k;
        t_racer r[2];
        pthread_t th[2];
        int started[2];
        memset(r, 0, sizeof(r));
        for (k = 0; k < 2; ++k) {
            r[k].sys.list = "0\n";
            r[k].sys.midr[0] = k ? T_A72 : T_A53; /* opposite classes */
            r[k].cache = &cache;
            r[k].arrived = &arrived;
            started[k] = pthread_create(&th[k], NULL, t_race, &r[k]) == 0;
        }
        for (k = 0; k < 2; ++k) {
            if (started[k]) {
                (void)pthread_join(th[k], NULL);
            }
        }
        if (!started[0] || !started[1]) {
            t_fail("pthread_create", __LINE__);
            return;
        }
        if (r[0].result != (cache & PFFFT_ARM_CLASS_MASK) || r[1].result != (cache & PFFFT_ARM_CLASS_MASK)
            || cache == PFFFT_ARM_CLASS_UNKNOWN) {
            printf("  (round %d: results %d and %d, published %d)\n", round, r[0].result, r[1].result, cache);
            t_fail("concurrent first calls", __LINE__);
        }
    }
}
#endif

#if T_THREADS && PFFFT_ARM_READ_SYSCALL && !defined(__BIONIC__)
/* a reader in a thread with a cancellation request pending: it must
   finish (no cancellation point between open and close, so no descriptor
   left open), and the thread then ends at the next cancellation point */
typedef struct {
    const char* path;
    int got, reached;
} t_cancel;

static void*
t_cancelled_read(void* arg) {
    t_cancel* c = (t_cancel*)arg;
    char buf[PFFFT_ARM_LIST_BYTES];
    (void)pthread_cancel(pthread_self());
    c->got = pffft_arm_read_file(c->path, buf, (int)sizeof(buf));
    c->reached = 1;
    pthread_testcancel();
    return NULL;
}

static void
test_cancellation(const char* base) {
    char path[PFFFT_ARM_PATH_BYTES];
    t_cancel c;
    pthread_t th;
    void* res = NULL;
    T_CHECK(snprintf(path, sizeof(path), "%s/a53/possible", base) < (int)sizeof(path));
    c.path = path;
    c.got = -2;
    c.reached = 0;
    if (pthread_create(&th, NULL, t_cancelled_read, &c) != 0) {
        t_fail("pthread_create", __LINE__);
        return;
    }
    (void)pthread_join(th, &res);
    T_CHECK(c.reached == 1 && c.got == 4); /* "0-3\n" */
    T_CHECK(res == PTHREAD_CANCELED);
}
#endif

/* text into dir/name, written whole (len bytes, NULs included) */
static int
t_write(const char* dir, const char* name, const char* text, size_t len) {
    char path[PFFFT_ARM_PATH_BYTES];
    if (snprintf(path, sizeof(path), "%s/%s", dir, name) >= (int)sizeof(path)) {
        return 0;
    }
#if defined(_WIN32)
    {
        FILE* f = fopen(path, "wb");
        int ok;
        if (!f) {
            return 0;
        }
        ok = fwrite(text, 1, len, f) == len;
        return fclose(f) == 0 && ok;
    }
#else
    {
        /* readable and writable by the owner only */
        const int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        size_t done = 0;
        int ok = fd >= 0;
        while (ok && done < len) {
            const ssize_t n = write(fd, text + done, len - done);
            ok = n > 0;
            if (ok) {
                done += (size_t)n;
            }
        }
        if (fd >= 0 && close(fd) != 0) {
            ok = 0;
        }
        return ok;
    }
#endif
}

/* what pffft_arm_scan_info() finds on fixture name under base, through
   the sysfs readers */
static int
t_fixture_info(const char* base, const char* name) {
    char dir[PFFFT_ARM_PATH_BYTES];
    pffft_arm_cpu_ops ops;
    if (snprintf(dir, sizeof(dir), "%s/%s", base, name) >= (int)sizeof(dir)) {
        return -2;
    }
    ops.read_cpu_list = pffft_arm_sysfs_cpu_list;
    ops.read_cpu_midr = pffft_arm_sysfs_midr;
    ops.ctx = dir;
    return pffft_arm_scan_info(&ops);
}

/* the class of fixture name */
static int
t_fixture(const char* base, const char* name) {
    const int info = t_fixture_info(base, name);
    return info < 0 ? info : info & PFFFT_ARM_CLASS_MASK;
}

static void
test_fixtures(const char* base) {
    static const struct {
        const char* name;
        int cls;
    } fixtures[] = {
        {"a53", PFFFT_ARM_CLASS_A53},       {"a55", PFFFT_ARM_CLASS_A53},       {"mixed", PFFFT_ARM_CLASS_OTHER},
        {"offline", PFFFT_ARM_CLASS_OTHER}, {"sparse", PFFFT_ARM_CLASS_OTHER},  {"empty", PFFFT_ARM_CLASS_OTHER},
        {"garbage", PFFFT_ARM_CLASS_OTHER}, {"missing", PFFFT_ARM_CLASS_OTHER},
    };

    char dir[PFFFT_ARM_PATH_BYTES], full[PFFFT_ARM_LIST_BYTES];
    size_t i;
    for (i = 0; i < sizeof(fixtures) / sizeof(fixtures[0]); ++i) {
        const int got = t_fixture(base, fixtures[i].name);
        if (got != fixtures[i].cls) {
            printf("  (fixture %s: class %d, expected %d)\n", fixtures[i].name, got, fixtures[i].cls);
            t_fail("fixture", __LINE__);
        }
        /* only the four A53s are only A53s */
        if (((t_fixture_info(base, fixtures[i].name) & PFFFT_ARM_ONLY_A53) != 0) != !strcmp(fixtures[i].name, "a53")) {
            printf("  (fixture %s: PFFFT_ARM_ONLY_A53 wrong)\n", fixtures[i].name);
            t_fail("fixture", __LINE__);
        }
    }
    /* a NUL in the list: the text before it alone would be a valid list
       of one A53 */
    T_CHECK(snprintf(dir, sizeof(dir), "%s/nulbyte", base) < (int)sizeof(dir));
    T_CHECK(t_write(dir, "cpu0/regs/identification/midr_el1", T_A53, strlen(T_A53)));
    T_CHECK(t_write(dir, "possible", "0\n", 2));
    T_CHECK(t_fixture(base, "nulbyte") == PFFFT_ARM_CLASS_A53); /* the control */
    T_CHECK(t_write(dir, "possible", "0\0-1\n", 5));
    T_CHECK(t_fixture(base, "nulbyte") == PFFFT_ARM_CLASS_OTHER);
    /* lists of one A53 repeated, "0,0,...,0": one byte shorter than the
       reader's buffer is read, one that fills it ("0,...,0\n") is not */
    T_CHECK(snprintf(dir, sizeof(dir), "%s/full", base) < (int)sizeof(dir));
    T_CHECK(t_write(dir, "cpu0/regs/identification/midr_el1", T_A53, strlen(T_A53)));
    for (i = 0; i + 2 < sizeof(full); i += 2) {
        full[i] = '0';
        full[i + 1] = ',';
    }
    full[sizeof(full) - 2] = '0';
    full[sizeof(full) - 1] = '\n';
    T_CHECK(t_write(dir, "possible", full, sizeof(full) - 1));
    T_CHECK(t_fixture(base, "full") == PFFFT_ARM_CLASS_A53);
    T_CHECK(t_write(dir, "possible", full, sizeof(full)));
    T_CHECK(t_fixture(base, "full") == PFFFT_ARM_CLASS_OTHER);
}

/* the fixture directory, which tests/CMakeLists.txt writes at configure time */
#ifndef T_ARM_FIXTURES
#error "test_pffft_cpu_arm.c needs T_ARM_FIXTURES"
#endif

int
main(void) {
    test_parsers();
    test_midr_class();
    test_scan();
    test_rows();
#if defined(__GNUC__)
    test_cached();
#endif
#if T_THREADS
    test_concurrent_first_calls();
#endif
    test_fixtures(T_ARM_FIXTURES);
#if defined(__linux__)
    /* the Linux readers make the system calls themselves */
    T_CHECK(PFFFT_ARM_READ_SYSCALL);
#endif
#if T_THREADS && PFFFT_ARM_READ_SYSCALL && !defined(__BIONIC__)
    test_cancellation(T_ARM_FIXTURES);
#endif
    if (fails) {
        printf("%d check(s) failed\n", fails);
        return 1;
    }
    printf("all checks passed\n");
    return 0;
}
