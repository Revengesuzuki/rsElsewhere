// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: Apache-2.0

// Loaded into the test command with LD_PRELOAD. Adds a fixed number of seconds to
// the date a program reads, and to nothing else: the system clock is never set and
// timers keep their speed. Linux with 64-bit time only.
//
// File times move along. Otherwise a file written a moment ago would look years old.
// On disk they stay right.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>
#include <utime.h>

static long long offset;

// These compare file times with ones they wrote down in an earlier run.
static const char* const kBuildTools[] = {
    "ninja", "make", "gmake", "cmake", "cargo", "rustc", "cc1", "cc1plus", "gcc", "g++", "cc", "c++", "clang", "clang++",
    "lto1", "collect2", "as", "ld", "ld.bfd", "ld.gold", "ld.lld", "lld", "mold", "ar", "ccache", "sccache", "rustdoc",
    "swift-package", "swift-build", "swift-driver", "swift-frontend"};

// Also with the platform in front and a version behind, as in x86_64-linux-gnu-gcc-13.
static int is_build_tool(const char* name) {
    // The build scripts of cargo can leave the date in what they build.
    if (!strncmp(name, "build-script-", 13)) return 1;
    if (strstr(name, "-linux-")) name = strstr(name, "-linux-") + 7;
    size_t length = strlen(name);
    const size_t version = strspn(name + strcspn(name, "0123456789"), "0123456789.");
    if (version && strcspn(name, "0123456789") + version == length && length > version + 1 && name[length - version - 1] == '-')
        length -= version + 1;
    for (size_t i = 0; i < sizeof kBuildTools / sizeof *kBuildTools; ++i) {
        const size_t n = strlen(kBuildTools[i]);
        if (n > length || strncmp(name + length - n, kBuildTools[i], n)) continue;
        if (n == length || (name[length - n - 1] == '-' && (!strncmp(name, "gnu", 3) || !strncmp(name, "musl", 4)))) return 1;
    }
    return 0;
}

// The same for build tools that run in Java. In a later year Gradle would also delete the
// downloads of other projects, because they look unused. The tests run in a program of
// their own and do get the date. "java -version" is left out so that it does not count as one.
static const char* const kJavaBuildTools[] = {
    "-Dorg.gradle.appname=", "org.gradle.launcher.", "org.gradle.wrapper.", "org.codehaus.plexus.classworlds.launcher.Launcher",
    "org.jetbrains.kotlin.daemon."};

static int is_java_build_tool(void) {
    static char line[131072];
    const int fd = open("/proc/self/cmdline", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    size_t n = 0;
    for (ssize_t r; n < sizeof line - 1 && (r = read(fd, line + n, sizeof line - 1 - n)) > 0;) n += (size_t)r;
    close(fd);
    const char* first = line + strlen(line) + 1;
    if (first < line + n && (!strcmp(first, "-version") || !strcmp(first, "--version"))) return 1;
    for (const char* a = line; a < line + n; a += strlen(a) + 1) {
        for (size_t i = 0; i < sizeof kJavaBuildTools / sizeof *kJavaBuildTools; ++i)
            if (!strncmp(a, kJavaBuildTools[i], strlen(kJavaBuildTools[i]))) return 1;
    }
    return 0;
}

static int started;

__attribute__((constructor)) static void start(void) {
    if (started) return;
    started = 1;
    const char* by = getenv("RSELSEWHERE_CLOCK");
    if (!by) return;
    char exe[4096];
    const ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (n > 0) {
        exe[n] = 0;
        const char* name = strrchr(exe, '/');
        name = name ? name + 1 : exe;
        if (is_build_tool(name) || (!strcmp(name, "java") && is_java_build_tool())) return;
        // Tells rselsewhere which programs got the new date.
        const char* seen = getenv("RSELSEWHERE_CLOCK_SEEN");
        const int fd = seen ? open(seen, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600) : -1;
        if (fd >= 0) {
            exe[n] = '\n';
            if (write(fd, exe, (size_t)n + 1) < 0) {}
            close(fd);
        }
    }
    // strtoll() has a new name in glibc 2.38, and then older systems could not load this.
    long long seconds = 0;
    for (const char* c = by + (*by == '-'); *c >= '0' && *c <= '9'; ++c) seconds = seconds * 10 + (*c - '0');
    offset = *by == '-' ? -seconds : seconds;
}

// A shared library of the program can ask for the date before start() ran.
static long long moved_by(void) {
    if (!started) start();
    return offset;
}

// The next definition of a function, which is the C library's. Our own have other
// names in C, so that no header gets in the way.
#define REAL(ret, name, ...)                                         \
    static ret (*real)(__VA_ARGS__);                                 \
    if (!real) real = (ret(*)(__VA_ARGS__))find(#name)
#define REPLACES(name) __asm__(#name) __attribute__((visibility("default")))

static __thread int finding;

// musl has no dlvsym() and would refuse to load this without "weak".
#ifdef __GLIBC__
extern __typeof__(dlvsym) dlvsym __attribute__((weak));
#endif

static void* find(const char* name) {
    void* f = NULL;
    ++finding;
#if defined(__x86_64__) && defined(__GLIBC__)
    // Without a version this can return a condition variable from before 2003.
    if (dlvsym && !strncmp(name, "pthread_cond_", 13)) f = dlvsym(RTLD_NEXT, name, "GLIBC_2.3.2");
#endif
    if (!f) f = dlsym(RTLD_NEXT, name);
    --finding;
    return f;
}

#define MISSING(value) \
    if (!real) return errno = ENOSYS, (value)

static int is_date(clockid_t c) { return c == CLOCK_REALTIME || c == CLOCK_REALTIME_COARSE || c == CLOCK_TAI; }

// ---- reading the clock

static int raw_clock_gettime(clockid_t c, struct timespec* t) {
#if defined(__x86_64__)
    long r;
    __asm__ volatile("syscall" : "=a"(r) : "0"((long)SYS_clock_gettime), "D"((long)c), "S"(t) : "rcx", "r11", "memory");
#elif defined(__aarch64__)
    register long n __asm__("x8") = SYS_clock_gettime;
    register long r __asm__("x0") = c;
    register void* p __asm__("x1") = t;
    __asm__ volatile("svc 0" : "+r"(r) : "r"(n), "r"(p) : "memory");
#else
#error "CMakeLists.txt builds this for the two above only"
#endif
    return r ? -1 : 0;
}

int my_clock_gettime(clockid_t c, struct timespec* t) REPLACES(clock_gettime);
int my_clock_gettime(clockid_t c, struct timespec* t) {
    // A sanitizer reads the clock in free(), and dlsym() calls free().
    if (finding) return raw_clock_gettime(c, t);
    REAL(int, clock_gettime, clockid_t, struct timespec*);
    MISSING(-1);
    const int r = real(c, t);
    if (!r && is_date(c)) t->tv_sec += moved_by();
    return r;
}

int my_gettimeofday(struct timeval* t, void* zone) REPLACES(gettimeofday);
int my_gettimeofday(struct timeval* t, void* zone) {
    REAL(int, gettimeofday, struct timeval*, void*);
    MISSING(-1);
    const int r = real(t, zone);
    if (!r && t) t->tv_sec += moved_by();
    return r;
}

time_t my_time(time_t* out) REPLACES(time);
time_t my_time(time_t* out) {
    struct timespec t = {0, 0};
    my_clock_gettime(CLOCK_REALTIME_COARSE, &t);
    if (out) *out = t.tv_sec;
    return t.tv_sec;
}

int my_timespec_get(struct timespec* t, int base) REPLACES(timespec_get);
int my_timespec_get(struct timespec* t, int base) {
    if (base != 1) return 0;  // TIME_UTC
    return my_clock_gettime(CLOCK_REALTIME, t) ? 0 : base;
}

// A test that runs as root and sets the clock from the date it reads would really set
// it, years ahead.
#define FORBID(name, A, B)                                           \
    int my_##name(A a, B b) REPLACES(name);                          \
    int my_##name(A a, B b) {                                        \
        REAL(int, name, A, B);                                       \
        MISSING(-1);                                                 \
        return moved_by() ? (errno = EPERM, -1) : real(a, b);        \
    }
FORBID(clock_settime, clockid_t, const struct timespec*)
FORBID(settimeofday, const struct timeval*, const void*)
FORBID(adjtime, const struct timeval*, struct timeval*)

// ---- waiting until a date

// Some of these take a time since boot, which is far smaller than any date.
static const struct timespec* back(const struct timespec* t, struct timespec* copy) {
    if (!t || !moved_by() || t->tv_sec < 1000000000) return t;
    *copy = *t;
    if (__builtin_sub_overflow(t->tv_sec, moved_by(), &copy->tv_sec)) copy->tv_sec = t->tv_sec;
    if (copy->tv_sec < 0) copy->tv_sec = 0;
    return copy;
}

#define WAIT2(name, A)                                               \
    int my_##name(A a, const struct timespec* t) REPLACES(name);     \
    int my_##name(A a, const struct timespec* t) {                   \
        REAL(int, name, A, const struct timespec*);                  \
        if (!real) return ENOSYS;                                    \
        struct timespec copy;                                        \
        return real(a, back(t, &copy));                              \
    }
#define WAIT3(name, A, B)                                            \
    int my_##name(A a, B b, const struct timespec* t) REPLACES(name); \
    int my_##name(A a, B b, const struct timespec* t) {              \
        REAL(int, name, A, B, const struct timespec*);               \
        if (!real) return ENOSYS;                                    \
        struct timespec copy;                                        \
        return real(a, b, back(t, &copy));                           \
    }
WAIT3(pthread_cond_timedwait, pthread_cond_t*, pthread_mutex_t*)
WAIT2(pthread_mutex_timedlock, pthread_mutex_t*)
WAIT3(pthread_mutex_clocklock, pthread_mutex_t*, clockid_t)
WAIT2(pthread_rwlock_timedrdlock, pthread_rwlock_t*)
WAIT2(pthread_rwlock_timedwrlock, pthread_rwlock_t*)
WAIT3(pthread_rwlock_clockrdlock, pthread_rwlock_t*, clockid_t)
WAIT3(pthread_rwlock_clockwrlock, pthread_rwlock_t*, clockid_t)
WAIT3(pthread_timedjoin_np, pthread_t, void**)
WAIT2(sem_timedwait, sem_t*)
WAIT3(sem_clockwait, sem_t*, clockid_t)
WAIT3(cnd_timedwait, void*, void*)
WAIT2(mtx_timedlock, void*)

int my_pthread_clockjoin_np(pthread_t, void**, clockid_t, const struct timespec*) REPLACES(pthread_clockjoin_np);
int my_pthread_clockjoin_np(pthread_t h, void** out, clockid_t clock, const struct timespec* t) {
    REAL(int, pthread_clockjoin_np, pthread_t, void**, clockid_t, const struct timespec*);
    if (!real) return ENOSYS;
    struct timespec copy;
    return real(h, out, clock, back(t, &copy));
}

long my_mq_timedreceive(int, char*, size_t, unsigned*, const struct timespec*) REPLACES(mq_timedreceive);
long my_mq_timedreceive(int q, char* p, size_t n, unsigned* prio, const struct timespec* t) {
    REAL(long, mq_timedreceive, int, char*, size_t, unsigned*, const struct timespec*);
    MISSING(-1);
    struct timespec copy;
    return real(q, p, n, prio, back(t, &copy));
}

int my_mq_timedsend(int, const char*, size_t, unsigned, const struct timespec*) REPLACES(mq_timedsend);
int my_mq_timedsend(int q, const char* p, size_t n, unsigned prio, const struct timespec* t) {
    REAL(int, mq_timedsend, int, const char*, size_t, unsigned, const struct timespec*);
    MISSING(-1);
    struct timespec copy;
    return real(q, p, n, prio, back(t, &copy));
}

int my_pthread_cond_clockwait(pthread_cond_t*, pthread_mutex_t*, clockid_t, const struct timespec*) REPLACES(pthread_cond_clockwait);
int my_pthread_cond_clockwait(pthread_cond_t* c, pthread_mutex_t* m, clockid_t clock, const struct timespec* t) {
    REAL(int, pthread_cond_clockwait, pthread_cond_t*, pthread_mutex_t*, clockid_t, const struct timespec*);
    if (!real) return ENOSYS;
    struct timespec copy;
    return real(c, m, clock, back(t, &copy));
}

int my_clock_nanosleep(clockid_t, int, const struct timespec*, struct timespec*) REPLACES(clock_nanosleep);
int my_clock_nanosleep(clockid_t c, int flags, const struct timespec* t, struct timespec* left) {
    REAL(int, clock_nanosleep, clockid_t, int, const struct timespec*, struct timespec*);
    if (!real) return ENOSYS;
    struct timespec copy;
    return real(c, flags, flags & TIMER_ABSTIME ? back(t, &copy) : t, left);
}

static const struct itimerspec* back_timer(int flags, const struct itimerspec* t, struct itimerspec* copy) {
    if (!t || !(flags & 1)) return t;  // TIMER_ABSTIME and TFD_TIMER_ABSTIME are both 1
    *copy = *t;
    copy->it_value = *back(&t->it_value, &copy->it_value);
    return copy;
}

int my_timerfd_settime(int, int, const struct itimerspec*, struct itimerspec*) REPLACES(timerfd_settime);
int my_timerfd_settime(int fd, int flags, const struct itimerspec* t, struct itimerspec* old) {
    REAL(int, timerfd_settime, int, int, const struct itimerspec*, struct itimerspec*);
    MISSING(-1);
    struct itimerspec copy;
    return real(fd, flags, back_timer(flags, t, &copy), old);
}

int my_timer_settime(timer_t, int, const struct itimerspec*, struct itimerspec*) REPLACES(timer_settime);
int my_timer_settime(timer_t id, int flags, const struct itimerspec* t, struct itimerspec* old) {
    REAL(int, timer_settime, timer_t, int, const struct itimerspec*, struct itimerspec*);
    MISSING(-1);
    struct itimerspec copy;
    return real(id, flags, back_timer(flags, t, &copy), old);
}

// ---- file times

static int move_stat(int r, struct stat* s) {
    if (!r && s) s->st_atim.tv_sec += moved_by(), s->st_mtim.tv_sec += moved_by(), s->st_ctim.tv_sec += moved_by();
    return r;
}

#define STAT2(name, A)                                               \
    int my_##name(A a, struct stat* s) REPLACES(name);               \
    int my_##name(A a, struct stat* s) {                             \
        REAL(int, name, A, struct stat*);                            \
        MISSING(-1);                                                 \
        return move_stat(real(a, s), s);                             \
    }
#define STAT3(name, A)  /* programs built for glibc before 2.33 */   \
    int my_##name(int v, A a, struct stat* s) REPLACES(name);        \
    int my_##name(int v, A a, struct stat* s) {                      \
        REAL(int, name, int, A, struct stat*);                       \
        MISSING(-1);                                                 \
        return move_stat(real(v, a, s), s);                          \
    }
STAT2(stat, const char*)
STAT2(stat64, const char*)
STAT2(lstat, const char*)
STAT2(lstat64, const char*)
STAT2(fstat, int)
STAT2(fstat64, int)
STAT3(__xstat, const char*)
STAT3(__xstat64, const char*)
STAT3(__lxstat, const char*)
STAT3(__lxstat64, const char*)
STAT3(__fxstat, int)
STAT3(__fxstat64, int)

#define STATAT(name)                                                 \
    int my_##name(int d, const char* p, struct stat* s, int f) REPLACES(name); \
    int my_##name(int d, const char* p, struct stat* s, int f) {     \
        REAL(int, name, int, const char*, struct stat*, int);        \
        MISSING(-1);                                                 \
        return move_stat(real(d, p, s, f), s);                       \
    }
STATAT(fstatat)
STATAT(fstatat64)
#define XSTATAT(name)                                                \
    int my_##name(int v, int d, const char* p, struct stat* s, int f) REPLACES(name); \
    int my_##name(int v, int d, const char* p, struct stat* s, int f) { \
        REAL(int, name, int, int, const char*, struct stat*, int);   \
        MISSING(-1);                                                 \
        return move_stat(real(v, d, p, s, f), s);                    \
    }
XSTATAT(__fxstatat)
XSTATAT(__fxstatat64)

// Same layout everywhere, but the headers of glibc 2.17 do not know it.
struct kernel_statx_time {
    long long sec;
    unsigned nsec;
    int pad;
};
struct kernel_statx {
    unsigned mask, blksize;
    unsigned long long attributes;
    unsigned nlink, uid, gid;
    unsigned short mode, pad;
    unsigned long long ino, size, blocks, attributes_mask;
    struct kernel_statx_time atime, btime, ctime, mtime;
};

static long move_statx(long r, struct kernel_statx* s) {
    if (r || !s) return r;
    if (s->mask & 0x20) s->atime.sec += moved_by();
    if (s->mask & 0x40) s->mtime.sec += moved_by();
    if (s->mask & 0x80) s->ctime.sec += moved_by();
    if (s->mask & 0x800) s->btime.sec += moved_by();
    return r;
}

int my_statx(int, const char*, int, unsigned, struct kernel_statx*) REPLACES(statx);
int my_statx(int d, const char* p, int flags, unsigned mask, struct kernel_statx* s) {
    REAL(int, statx, int, const char*, int, unsigned, struct kernel_statx*);
    MISSING(-1);
    return (int)move_statx(real(d, p, flags, mask, s), s);
}

static const struct timespec* back_file(const struct timespec* t, struct timespec* copy) {
    if (!t) return t;
    for (int i = 0; i < 2; ++i) {
        copy[i] = t[i];
        if (t[i].tv_nsec != UTIME_NOW && t[i].tv_nsec != UTIME_OMIT) copy[i].tv_sec -= moved_by();
    }
    return copy;
}

int my_utimensat(int, const char*, const struct timespec*, int) REPLACES(utimensat);
int my_utimensat(int d, const char* p, const struct timespec* t, int flags) {
    REAL(int, utimensat, int, const char*, const struct timespec*, int);
    MISSING(-1);
    struct timespec copy[2];
    return real(d, p, back_file(t, copy), flags);
}

int my_futimens(int, const struct timespec*) REPLACES(futimens);
int my_futimens(int fd, const struct timespec* t) {
    REAL(int, futimens, int, const struct timespec*);
    MISSING(-1);
    struct timespec copy[2];
    return real(fd, back_file(t, copy));
}

int my_utime(const char*, const struct utimbuf*) REPLACES(utime);
int my_utime(const char* p, const struct utimbuf* t) {
    REAL(int, utime, const char*, const struct utimbuf*);
    MISSING(-1);
    struct utimbuf copy;
    if (t) copy.actime = t->actime - moved_by(), copy.modtime = t->modtime - moved_by();
    return real(p, t ? &copy : t);
}

static const struct timeval* back_old(const struct timeval* t, struct timeval* copy) {
    if (!t) return t;
    copy[0] = t[0], copy[1] = t[1];
    copy[0].tv_sec -= moved_by(), copy[1].tv_sec -= moved_by();
    return copy;
}

#define UTIMES(name, A)                                              \
    int my_##name(A a, const struct timeval* t) REPLACES(name);      \
    int my_##name(A a, const struct timeval* t) {                    \
        REAL(int, name, A, const struct timeval*);                   \
        MISSING(-1);                                                 \
        struct timeval copy[2];                                      \
        return real(a, back_old(t, copy));                           \
    }
UTIMES(utimes, const char*)
UTIMES(lutimes, const char*)
UTIMES(futimes, int)

// Java sets file times with this one, up to 11 for all files and up to 21 when it copies.
int my_futimesat(int, const char*, const struct timeval*) REPLACES(futimesat);
int my_futimesat(int d, const char* p, const struct timeval* t) {
    REAL(int, futimesat, int, const char*, const struct timeval*);
    MISSING(-1);
    struct timeval copy[2];
    return real(d, p, back_old(t, copy));
}

// ---- the same calls made by number, as libuv and some Rust crates do

static long my_syscall_utimensat(long (*real)(long, ...), const long* a) {
    struct timespec copy[2];
    return real(SYS_utimensat, a[0], a[1], back_file((const struct timespec*)a[2], copy), a[3]);
}

#if defined(__x86_64__)  // the headers of glibc 2.17 do not know it
#define NR_STATX 332
#elif SYS_clock_gettime == 113
#define NR_STATX 291
#else
#define NR_STATX SYS_statx
#endif

long my_syscall(long, ...) REPLACES(syscall);
long my_syscall(long n, ...) {
    va_list ap;
    va_start(ap, n);
    long a[6];
    for (int i = 0; i < 6; ++i) a[i] = va_arg(ap, long);
    va_end(ap);
    REAL(long, syscall, long, ...);
    MISSING(-1);
    if (moved_by()) {
        if (n == SYS_clock_gettime) return my_clock_gettime((clockid_t)a[0], (struct timespec*)a[1]);
        if (n == SYS_gettimeofday) return my_gettimeofday((struct timeval*)a[0], (void*)a[1]);
#ifdef SYS_time
        if (n == SYS_time) return my_time((time_t*)a[0]);
#endif
        if (n == SYS_clock_settime || n == SYS_settimeofday) return errno = EPERM, -1;
        if (n == NR_STATX)
            return move_statx(real(n, a[0], a[1], a[2], a[3], a[4]), (struct kernel_statx*)a[4]);
        if (n == SYS_newfstatat) return move_stat((int)real(n, a[0], a[1], a[2], a[3]), (struct stat*)a[2]);
        if (n == SYS_fstat) return move_stat((int)real(n, a[0], a[1]), (struct stat*)a[1]);
#ifdef SYS_stat
        if (n == SYS_stat || n == SYS_lstat) return move_stat((int)real(n, a[0], a[1]), (struct stat*)a[1]);
#endif
        if (n == SYS_utimensat) return my_syscall_utimensat(real, a);
        struct timespec copy;
        struct itimerspec timer;
        if (n == SYS_clock_nanosleep && (a[1] & TIMER_ABSTIME)) a[2] = (long)back((const struct timespec*)a[2], &copy);
        if (n == SYS_timerfd_settime || n == SYS_timer_settime)
            a[2] = (long)back_timer((int)a[1], (const struct itimerspec*)a[2], &timer);
        // FUTEX_CLOCK_REALTIME, or FUTEX_LOCK_PI, which always takes a date
        if (n == SYS_futex && ((a[1] & 256) || (a[1] & 127) == 6))
            a[3] = (long)back((const struct timespec*)a[3], &copy);
        return real(n, a[0], a[1], a[2], a[3], a[4], a[5]);
    }
    return real(n, a[0], a[1], a[2], a[3], a[4], a[5]);
}
