/* stand-ins for what the 3DS C library doesn't have */
#include <errno.h>
#include <stddef.h>
#include <sys/types.h>
#include <sys/mman.h>
pid_t waitpid(pid_t pid, int *status, int options) { (void) pid; (void) status; (void) options; errno = ECHILD; return -1; }
/* memory "mappings": only anonymous ones (Ruby's fiber stacks), from the heap
 * or, when the engine provides it (mkxpz_stack_alloc), from its memory
 * arena, where a freed block isn't cut up by small allocations; no page
 * protection (so no guard pages) */
#include <malloc.h>
#include <reent.h>
#include <stdbool.h>
#include <string.h>
void *mkxpz_stack_alloc(size_t l) __attribute__((weak));
bool mkxpz_stack_free(void *a, size_t l) __attribute__((weak));
void mkxpz_stack_note(void *p, size_t l, int add) __attribute__((weak));
void *mmap(void *a, size_t l, int p, int f, int fd, off_t o)
{
	(void) a; (void) p; (void) o;
	if (!(f & MAP_ANONYMOUS) || fd != -1) {
		errno = ENODEV;
		return MAP_FAILED;
	}
	void *m = mkxpz_stack_alloc ? mkxpz_stack_alloc(l) : NULL;
	if (!m)
		m = memalign(4096, l);
	if (!m) {
		errno = ENOMEM;
		return MAP_FAILED;
	}
	memset(m, 0, l);
	if (mkxpz_stack_note)
		mkxpz_stack_note(m, l, 1);
	return m;
}
int munmap(void *a, size_t l)
{
	if (mkxpz_stack_note)
		mkxpz_stack_note(a, l, 0);
	if (!mkxpz_stack_free || !mkxpz_stack_free(a, l))
		free(a);
	return 0;
}
int mprotect(void *a, size_t l, int p) { (void) a; (void) l; (void) p; return 0; }

/* users, processes, pipes: the 3DS has none of these */
#include <pthread.h>
#include <signal.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>
struct passwd;
int chown(const char *p, uid_t u, gid_t g) { (void) p; (void) u; (void) g; return 0; }
void endpwent(void) {}
struct passwd *getpwnam(const char *n) { (void) n; return NULL; }
int execl(const char *p, const char *a, ...) { (void) p; (void) a; errno = ENOSYS; return -1; }
int execle(const char *p, const char *a, ...) { (void) p; (void) a; errno = ENOSYS; return -1; }
int execv(const char *p, char *const a[]) { (void) p; (void) a; errno = ENOSYS; return -1; }
uid_t getuid(void) { return 0; }
uid_t geteuid(void) { return 0; }
gid_t getgid(void) { return 0; }
gid_t getegid(void) { return 0; }
pid_t getppid(void) { return 0; }
mode_t umask(mode_t m) { (void) m; return 022; }
int getrusage(int who, struct rusage *r) { (void) who; memset(r, 0, sizeof *r); return 0; }
int pthread_kill(pthread_t t, int sig) { (void) t; (void) sig; return 0; }
int sigprocmask(int how, const sigset_t *set, sigset_t *old) { (void) how; (void) set; if (old) memset(old, 0, sizeof *old); return 0; }

/* malloc that doesn't give up while memory is free (linked in place of the
 * C library's with --wrap), in two steps:
 *
 * 1. newlib's malloc (dlmalloc 2.6) keeps a bitmap, "binblocks", of which
 *    groups of 4 bins may hold free chunks, and only searches marked groups.
 *    When a request finds nothing in a group it clears the group's bit,
 *    checking only that the bins *below* its own bin are empty, not the
 *    ones it just searched; the bit is set again only when a chunk goes
 *    into an empty bin. All requests of about 128 KB and more share the
 *    last group, so one request bigger than any free chunk there can hide
 *    the big free chunks from all later ones. The bits are only hints: on
 *    failure all are set and malloc tries again.
 * 2. Still nothing: the normal heap is cut up (after a reset in Changed, a
 *    save needed a 512 KB table and the biggest free block was 227 KB:
 *    NoMemoryError on an original 3DS). Blocks of 16 KB and more then come
 *    from the engine's image arena (memory.c: mkxpz_big_alloc); free,
 *    realloc and malloc_usable_size know them by their address. */
void *__real_malloc(size_t n);
void *__real_calloc(size_t c, size_t n);
void *__real_realloc(void *p, size_t n);
void *__real_memalign(size_t a, size_t n);
void __real_free(void *p);
size_t __real_malloc_usable_size(void *p);
extern void *__malloc_av_[]; /* (av_[1] is bin_at(0)->size: binblocks) */
void __malloc_lock(struct _reent *r);
void __malloc_unlock(struct _reent *r);
void *mkxpz_big_alloc(size_t n) __attribute__((weak));
bool mkxpz_big_free(void *p) __attribute__((weak));
size_t mkxpz_big_size(void *p) __attribute__((weak));
void *mkxpz_page_alloc(size_t align, size_t n) __attribute__((weak));
bool mkxpz_page_free(void *p) __attribute__((weak));
unsigned mkxpz_malloc_retries; /* (for the log) */
#define BIG_MIN (16 * 1024) /* (64 KB before: in Pokemon Essentials 53 KB failed with 3.4 MB free in small pieces) */

/* (engine: a line in the log for a request that failed for good) */
void mkxpz_alloc_failed(const char *what, size_t align, size_t n) __attribute__((weak));
static void *or_log(void *p, const char *what, size_t align, size_t n)
{
	if (!p && mkxpz_alloc_failed)
		mkxpz_alloc_failed(what, align, n);
	return p;
}

static void malloc_unhide(void)
{
	__malloc_lock(_REENT);
	__malloc_av_[1] = (void *) ~0ul;
	__malloc_unlock(_REENT);
	mkxpz_malloc_retries++;
}

static void *big_alloc(size_t n)
{
	return n >= BIG_MIN && mkxpz_big_alloc ? mkxpz_big_alloc(n) : NULL;
}

static size_t big_size(void *p)
{
	return p && mkxpz_big_size ? mkxpz_big_size(p) : 0;
}

void *__wrap_malloc(size_t n)
{
	void *p = __real_malloc(n);
	if (!p && n) {
		malloc_unhide();
		p = __real_malloc(n);
		if (!p)
			p = or_log(big_alloc(n), "malloc", 0, n);
	}
	return p;
}

void *__wrap_calloc(size_t c, size_t n)
{
	void *p = __real_calloc(c, n);
	if (!p && c && n) {
		malloc_unhide();
		p = __real_calloc(c, n);
		if (!p && n <= (size_t) -1 / c && (p = big_alloc(c * n)))
			memset(p, 0, c * n);
		or_log(p, "calloc", 0, c * n);
	}
	return p;
}

void *__wrap_realloc(void *q, size_t n)
{
	size_t old = big_size(q);
	if (old) { /* (moved back into the normal heap when it fits there) */
		if (!n) {
			mkxpz_big_free(q);
			return NULL;
		}
		void *p = __wrap_malloc(n);
		if (p) {
			memcpy(p, q, old < n ? old : n);
			mkxpz_big_free(q);
		}
		return p;
	}
	void *p = __real_realloc(q, n);
	if (!p && n) {
		malloc_unhide();
		p = __real_realloc(q, n);
		if (!p && (p = big_alloc(n))) {
			if (q) {
				size_t had = __real_malloc_usable_size(q);
				memcpy(p, q, had < n ? had : n);
				__real_free(q);
			}
		}
		or_log(p, "realloc", 0, n);
	}
	return p;
}

void *__wrap_memalign(size_t a, size_t n)
{
	void *p = __real_memalign(a, n);
	if (!p && n) {
		malloc_unhide();
		p = __real_memalign(a, n);
		/* (Ruby's 16 KB object pages: 3 MB can be free without one such
		 * aligned place) */
		if (!p && mkxpz_page_alloc)
			p = mkxpz_page_alloc(a, n);
		or_log(p, "memalign", a, n);
	}
	return p;
}

void __wrap_free(void *p)
{
	if (p && mkxpz_big_free && (mkxpz_big_free(p) || mkxpz_page_free(p)))
		return;
	__real_free(p);
}

size_t __wrap_malloc_usable_size(void *p)
{
	size_t n = big_size(p);
	return n ? n : __real_malloc_usable_size(p);
}
