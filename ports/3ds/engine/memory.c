/* Memory for image pixels: an arena of their own.
 *
 * Ruby's objects and the images' pixels used to share the heap, and after
 * a while its free memory was in pieces between Ruby's objects: 10 MB free
 * in total, but no single 0.9 MB block for a picture (seen on a real
 * original 3DS: "failed to create bitmap (544x416)"). So pixel buffers of
 * 64 KB and more get an arena that is taken from the heap once at startup
 * (40%: about 15 MB on an original 3DS; for games with very big scripts
 * from the graphics memory instead: mem_init) and holds nothing else: freed
 * images leave holes that merge again, and Ruby can't fill them with small
 * objects. When the arena is full, images not used lately let go of their
 * pixels (bitmap.c: mem_release) until the new one fits; only then does a
 * buffer go into the normal heap.
 *
 * (A heap that grows and shrinks with svcControlMemory, pixels in their own
 * mappings, was tried first: in the emulator writes to freshly mapped pages
 * were sometimes lost, so the memory is only arranged once, at startup.) */
#include "engine.h"
#include <3ds.h>
#include <malloc.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define GRAIN 4096u /* arena blocks are multiples of this */
#define ROUND(n) (((n) + GRAIN - 1) & ~(GRAIN - 1))

static char *arena;
static size_t arena_size;
unsigned mem_px_maps;  /* pixel buffers in the arena (for the log) */
size_t mem_stack_bytes; /* of which fiber stacks */
/* pixel memory allocated (+) and freed (-) since Ruby was last told: its
 * garbage collector runs sooner when much memory was allocated, and pixel
 * buffers aren't Ruby's own allocations. Told only at safe points
 * (mem_tell_ruby), because that may start the collector right away. */
static long untold;

void mem_tell_ruby(void)
{
	long d = untold;
	untold = 0;
	if (d)
		rb_gc_adjust_memory_usage(d);
}
size_t mem_px_bytes;

typedef struct { u32 a, n; } Range;
static Range holes[512]; /* free parts of the arena */
static int nholes;

size_t heap_free(void)
{
	/* not yet taken from the system (libctru's heap ends at fake_heap_end),
	 * and malloc's free blocks */
	extern char *fake_heap_end;
	char *top = sbrk(0);
	struct mallinfo mi = mallinfo();
	return (size_t) (fake_heap_end > top ? fake_heap_end - top : 0) + mi.fordblks;
}

/* the arena: a share of the free heap (once, after Ruby has started) */
bool mem_tight;
#define LINEAR_ARENA (7u * 1024 * 1024)
void mem_init(int percent, size_t for_ruby)
{
	size_t total = heap_free();
	size_t want = total / 100 * percent;
	if (want > 48u * 1024 * 1024)
		want = 48u * 1024 * 1024;
	want &= ~(GRAIN - 1);
	/* a game whose scripts need most of the normal memory: the arena from
	 * the graphics memory (18 MB free; Pokemon Essentials' textures take
	 * 3 to 8 MB of it), all of the normal memory for Ruby */
	const char *where = "";
	if (for_ruby && total - want < for_ruby && linearSpaceFree() >= LINEAR_ARENA + 8u * 1024 * 1024 &&
	    (arena = linearMemAlign(LINEAR_ARENA, GRAIN))) {
		want = LINEAR_ARENA;
		mem_tight = true;
		where = " (graphics memory)";
	}
	while (!arena && want >= 2u * 1024 * 1024 && !(arena = memalign(GRAIN, want)))
		want -= 1024 * 1024;
	if (!arena)
		return;
	arena_size = want;
	holes[0] = (Range) { (u32) arena, (u32) want };
	nholes = 1;
	log_only("memory: %lu KB for images%s, %lu KB for the rest\n", (unsigned long) (want / 1024), where,
	         (unsigned long) (heap_free() / 1024));
}

/* (tests) the largest block malloc could hand out now: tried by halving */
size_t mem_largest_free(void)
{
	size_t lo = 0, hi = heap_free();
	while (hi - lo > 16 * 1024) {
		size_t mid = lo + (hi - lo) / 2;
		void *p = malloc(mid);
		if (p) { free(p); lo = mid; } else hi = mid;
	}
	return lo;
}

size_t mem_arena_free(void)
{
	size_t n = 0;
	for (int i = 0; i < nholes; i++)
		n += holes[i].n;
	return n;
}

/* would a pixel buffer of this size fit without letting go of others? */
bool mem_arena_fits(size_t bytes)
{
	for (int i = 0; i < nholes; i++)
		if (holes[i].n >= bytes)
			return true;
	return false;
}

static bool in_arena(const void *p)
{
	return arena && (const char *) p >= arena && (const char *) p < arena + arena_size;
}

/* (pixel buffers and fiber stacks start at a multiple of GRAIN, malloc's
 * big blocks BIG_HEAD bytes after one: px_alloc's fallback malloc can give
 * one of those) */
#define BIG_HEAD 32 /* (keeps malloc's 32-byte alignment) */
static bool in_arena_raw(const void *p)
{
	return in_arena(p) && !((u32) p & (GRAIN - 1));
}

static bool in_arena_big(const void *p)
{
	return in_arena(p) && ((u32) p & (GRAIN - 1)) == BIG_HEAD;
}

static void *arena_take(size_t bytes)
{
	u32 n = ROUND(bytes);
	/* the lowest hole that fits: images from files pack at the bottom (the
	 * ones that stay come from the top: arena_take_high) */
	int best = -1;
	for (int i = 0; i < nholes; i++)
		if (holes[i].n >= n && (best < 0 || holes[i].a < holes[best].a))
			best = i;
	if (best < 0)
		return NULL;
	u32 a = holes[best].a;
	holes[best].a += n;
	holes[best].n -= n;
	if (!holes[best].n)
		holes[best] = holes[--nholes];
	mem_px_maps++;
	mem_px_bytes += n;
	return (void *) a;
}

/* from the top end of the highest hole that fits: for fiber stacks, which
 * live long and can't be let go of, so they don't split the space images
 * need (those come from the best-fitting hole, mostly lower down) */
static void *arena_take_high(size_t bytes)
{
	u32 n = ROUND(bytes);
	int best = -1;
	for (int i = 0; i < nholes; i++)
		if (holes[i].n >= n && (best < 0 || holes[i].a > holes[best].a))
			best = i;
	if (best < 0)
		return NULL;
	holes[best].n -= n;
	u32 a = holes[best].a + holes[best].n;
	if (!holes[best].n)
		holes[best] = holes[--nholes];
	mem_px_maps++;
	mem_px_bytes += n;
	return (void *) a;
}

static void arena_give(void *p, size_t bytes)
{
	u32 a = (u32) p, n = ROUND(bytes);
	mem_px_maps--;
	mem_px_bytes -= n;
	/* merge with the neighbours (holes never touch each other) */
	for (int i = 0; i < nholes; i++) {
		if (holes[i].a + holes[i].n == a) {
			a = holes[i].a;
			n += holes[i].n;
			holes[i--] = holes[--nholes];
		} else if (a + n == holes[i].a) {
			n += holes[i].n;
			holes[i--] = holes[--nholes];
		}
	}
	if (nholes < (int) (sizeof holes / sizeof holes[0]))
		holes[nholes++] = (Range) { a, n };
	/* (else that part of the arena is lost; 512 holes don't happen) */
}

/* pixels (bytes = w * h * 4); zero: cleared; NULL: no memory even after
 * letting go of images not used lately */
static void *arena_take_high(size_t bytes);

void *px_alloc(size_t bytes, bool zero)
{
	return px_alloc_at(bytes, zero, false);
}

/* keep: memory that can't be let go of (bitmaps the game draws into): from
 * the arena's top end, like the fiber stacks; images read from files (which
 * can always be read again) from the best-fitting hole, mostly at the
 * bottom. Letting go of file images then frees one connected area (the
 * console once had 8.8 MB free in pieces and no 6 MB block) */
void *px_alloc_at(size_t bytes, bool zero, bool keep)
{
	void *p = NULL;
	if (bytes >= PX_MAP_MIN && arena) {
		void *(*take)(size_t) = keep ? arena_take_high : arena_take;
		p = take(bytes);
		for (int tries = 0; !p && tries < 256 && mem_release(bytes, true); tries++)
			p = take(bytes);
		if (p) {
			if (zero)
				memset(p, 0, bytes);
			untold += (long) bytes;
			return p;
		}
	}
	p = zero ? calloc(1, bytes) : malloc(bytes);
	for (int tries = 0; !p && tries < 256 && mem_release(bytes, false); tries++)
		p = zero ? calloc(1, bytes) : malloc(bytes);
	if (p)
		untold += (long) bytes;
	return p;
}

void px_free(void *p, size_t bytes)
{
	if (!p)
		return;
	untold -= (long) bytes;
	if (in_arena_raw(p))
		arena_give(p, bytes);
	else
		free(p);
}

bool px_in_arena(const void *p) { return p && in_arena(p); }

/* Big blocks for malloc (ruby-compat's malloc wrapper), when the normal heap
 * has none that big: it gets cut up, and after a reset in Changed the save
 * needed a 512 KB table while the biggest free block was 227 KB (5 MB free
 * in 200 pieces; "NoMemoryError" on an original 3DS). From the arena's top
 * end like the fiber stacks, letting go of images if needed; only on the
 * main thread (the arena has no lock). The size is kept in front. */
size_t mem_big_bytes;
unsigned mem_big_n;

void *mkxpz_big_alloc(size_t n)
{
	static bool busy; /* (malloc inside letting go of images: not again) */
	if (!arena || busy || threadGetCurrent() != NULL)
		return NULL;
	busy = true;
	size_t bytes = n + BIG_HEAD;
	void *p = arena_take_high(bytes);
	for (int tries = 0; !p && tries < 256 && mem_release(bytes, true); tries++)
		p = arena_take_high(bytes);
	busy = false;
	if (!p)
		return NULL;
	*(size_t *) p = n;
	mem_big_bytes += ROUND(bytes);
	mem_big_n++;
	return (char *) p + BIG_HEAD;
}

/* (free: false when not one of these) */
bool mkxpz_big_free(void *q)
{
	if (!q || !in_arena_big(q))
		return false;
	char *p = (char *) q - BIG_HEAD;
	size_t bytes = *(size_t *) p + BIG_HEAD;
	mem_big_bytes -= ROUND(bytes);
	mem_big_n--;
	arena_give(p, bytes);
	return true;
}

/* (0: not one of these) */
size_t mkxpz_big_size(void *q)
{
	return q && in_arena_big(q) ? *(size_t *) ((char *) q - BIG_HEAD) : 0;
}

/* Ruby's object pages (16 KB, aligned to 16 KB), when the normal heap has no
 * such place: from the arena, at the top end like the other blocks that
 * stay; marked by their place in it */
#define PAGE_16K 16384u
static u32 page_marks[(48u * 1024 * 1024 / PAGE_16K + 32) / 32];
static u32 page_no(const void *p) { return (u32) p / PAGE_16K - (u32) arena / PAGE_16K; }

static void *page_take(void)
{
	int best = -1;
	u32 at = 0;
	for (int i = 0; i < nholes; i++) {
		if (holes[i].n < PAGE_16K)
			continue;
		u32 a = (holes[i].a + holes[i].n - PAGE_16K) & ~(PAGE_16K - 1);
		if (a >= holes[i].a && (best < 0 || a > at)) {
			best = i;
			at = a;
		}
	}
	if (best < 0)
		return NULL;
	u32 before = at - holes[best].a, after = holes[best].a + holes[best].n - at - PAGE_16K;
	if (before && after && nholes == (int) (sizeof holes / sizeof holes[0]))
		return NULL;
	if (before) {
		holes[best].n = before;
		if (after)
			holes[nholes++] = (Range) { at + PAGE_16K, after };
	} else if (after) {
		holes[best] = (Range) { at + PAGE_16K, after };
	} else {
		holes[best] = holes[--nholes];
	}
	mem_px_maps++;
	mem_px_bytes += PAGE_16K;
	return (void *) at;
}

void *mkxpz_page_alloc(size_t align, size_t n)
{
	static bool busy;
	if (!arena || busy || align != PAGE_16K || n > PAGE_16K || threadGetCurrent() != NULL)
		return NULL;
	busy = true;
	void *p = page_take();
	for (int tries = 0; !p && tries < 256 && mem_release(PAGE_16K, true); tries++)
		p = page_take();
	busy = false;
	if (p)
		page_marks[page_no(p) / 32] |= 1u << (page_no(p) % 32);
	return p;
}

bool mkxpz_page_free(void *p)
{
	if (!in_arena(p) || ((u32) p & (PAGE_16K - 1)) || !(page_marks[page_no(p) / 32] >> (page_no(p) % 32) & 1))
		return false;
	page_marks[page_no(p) / 32] &= ~(1u << (page_no(p) % 32));
	arena_give(p, PAGE_16K);
	return true;
}

/* (ruby-compat: an allocation failed for good; the first few are logged) */
void mkxpz_alloc_failed(const char *what, size_t align, size_t n)
{
	static int noted;
	static bool busy;
	if (busy || noted >= 12 || threadGetCurrent() != NULL)
		return;
	busy = true;
	noted++;
	log_only("%s failed: %lu bytes (aligned %lu), %lu KB free, arena %lu KB free\n", what, (unsigned long) n,
	         (unsigned long) align, (unsigned long) (heap_free() / 1024), (unsigned long) (mem_arena_free() / 1024));
	busy = false;
}

/* Ruby's fiber stacks (ruby-compat's mmap; each ~196 KB, event scripts and
 * message boxes run in fibers): from the arena too. In the heap they once
 * found no free block that big after a long play (FiberError). */
void *mkxpz_stack_alloc(size_t bytes)
{
	if (!arena)
		return NULL;
	void *p = arena_take_high(bytes);
	for (int tries = 0; !p && tries < 256 && mem_release(bytes, true); tries++)
		p = arena_take_high(bytes);
	if (p)
		mem_stack_bytes += ROUND(bytes);
	return p;
}

/* (tests) the fiber stacks there are, wherever they came from (compat.c
 * notes them): how deep their C and Ruby stacks have ever gone. A new
 * stack is all zeros and Ruby doesn't clear one it hands out again, so
 * the untouched zeros show the most used. */
static struct { char *p; size_t n; } stk_seen[128];
void mkxpz_stack_note(void *p, size_t n, int add)
{
	for (int i = 0; i < 128; i++) {
		if (add ? stk_seen[i].p == NULL : stk_seen[i].p == p) {
			stk_seen[i].p = add ? p : NULL;
			stk_seen[i].n = n;
			return;
		}
	}
}
/* stride, vm stack size (Ruby's): [stacks, most C stack used, most Ruby stack used] in bytes */
void mkxpz_stack_use(size_t stride, size_t vm, unsigned out[3])
{
	out[0] = out[1] = out[2] = 0;
	for (int i = 0; i < 128; i++) {
		if (!stk_seen[i].p)
			continue;
		for (size_t off = 0; off + stride <= stk_seen[i].n; off += stride) {
			char *base = stk_seen[i].p + off;
			char *m = base + 4096, *v = base + stride - vm;
			size_t z = 0;
			while (m + z < v && m[z] == 0)
				z++;
			size_t mu = (size_t) (v - m) - z;
			size_t run = 0, best = 0;
			for (size_t k = 0; k < vm; k++) {
				run = v[k] == 0 ? run + 1 : 0;
				if (run > best)
					best = run;
			}
			out[0]++;
			if (mu > out[1])
				out[1] = (unsigned) mu;
			if (vm - best > out[2])
				out[2] = (unsigned) (vm - best);
		}
	}
}

bool mkxpz_stack_free(void *p, size_t bytes)
{
	if (!p || !in_arena_raw(p))
		return false;
	mem_stack_bytes -= ROUND(bytes);
	arena_give(p, bytes);
	return true;
}
