/* MKXP-Z for the 3DS (experiment): a small RGSS engine.
 *
 * mkxp-z draws with OpenGL shaders, which the 3DS doesn't have, so this is a
 * separate engine: Ruby 3.1 (mkxp-z's) with the RGSS classes written for the
 * 3DS. Everything is drawn in software at the game's resolution and scaled to
 * the top screen. */
#ifndef MKXPZ_3DS_ENGINE_H
#define MKXPZ_3DS_ENGINE_H

#include <stdint.h>
#include <stdbool.h>
#include <ruby.h>

/* pixels: R, G, B, A bytes (little-endian 0xAABBGGRR), straight alpha */
typedef uint32_t px_t;
#define PX(r, g, b, a) ((px_t) (r) | ((px_t) (g) << 8) | ((px_t) (b) << 16) | ((px_t) (a) << 24))
#define PX_R(p) ((p) & 0xff)
#define PX_G(p) (((p) >> 8) & 0xff)
#define PX_B(p) (((p) >> 16) & 0xff)
#define PX_A(p) ((p) >> 24)

/* --- Rect, Color, Tone, Table (types.c) */
typedef struct { int x, y, w, h; } Rect;
typedef struct { double r, g, b, a; } Color;
typedef struct { double r, g, b, gray; } Tone;
typedef struct {
	int dim, xs, ys, zs;
	int16_t *data;
	unsigned version; /* changes with every write (tilemap caches) */
} Table;

extern VALUE cRect, cColor, cTone, cTable;
Rect *rect_get(VALUE v);
Color *color_get(VALUE v);
Tone *tone_get(VALUE v);
Table *table_get(VALUE v);
VALUE rect_new(int x, int y, int w, int h);
VALUE color_new(double r, double g, double b, double a);
VALUE tone_new(double r, double g, double b, double gray);
void init_types(void);

/* --- Bitmap and Font (bitmap.c, font.c) */
typedef struct Bitmap_ {
	int w, h;
	px_t *px;
	VALUE font;
	bool disposed;
	unsigned version; /* changes with every drawing (for caches) */
	void *gpu;        /* its texture (gpu.c) */
	unsigned gpu_version;
	/* loaded from a file: while unchanged (version == file_version), its
	 * pixels can be dropped when memory runs low and read again */
	char *file;
	unsigned file_version;
	bool dropped;
	bool keep_px;    /* its pixels were needed again (a blt source): not let go of right after the upload */
	struct Bitmap_ *lru_prev, *lru_next;
	/* window contents with sharp text (settings: "Window text"): draw_text
	 * only records the text; it's drawn at the top screen's resolution on
	 * the finished picture (gpu.c), from a layer with only the text */
	bool text_native;
	struct TextOp *ops;
	int nops, ops_cap;
	unsigned ops_gen;        /* changes when texts are removed */
	struct Bitmap_ *layer;   /* the text at screen size (C only, no Ruby object) */
	unsigned layer_gen;
	int layer_done;          /* ops already in the layer */
	float layer_sx, layer_sy;
	unsigned layer_epoch; /* (text_layer_epoch when made) */
	float text_mult;      /* its texts this much bigger (wide text boxes; 0: 1) */
	unsigned opaque_ver;  /* bitmap_opaque: for version opaque_ver - 1 */
	bool opaque;
	/* a big .mkxi's compressed data and its blocks' offsets (random access:
	 * bitmap_read_rows); lz_tried: not again after a failure; a tiled one
	 * too big to keep: lz NULL, only the table (tiles read from the file) */
	unsigned char *lz;
	uint32_t *blk;
	int nblk, blk_max;
	bool lz_tried;
	bool packed;     /* drawn by the game, then packed in memory (Bitmap#mkxpz_pack): lz is all there is, no file */
	bool whole;      /* texture in one piece (a tilemap uses it) */
	unsigned char tex_fmt; /* the texture format the file says fits exactly (0 RGBA8; convert-images.py) */
	int mkxi_version; /* (of the kept data: 1 rows, 2 tiles of blk_max; blk: offset, length pairs) */
} Bitmap;
typedef struct TextOp { Rect r; int align; VALUE str, font; } TextOp;
/* the text layer at scale sx, sy (NULL: none); full: also when not native */
Bitmap *bitmap_text_layer(Bitmap *b, float sx, float sy);
void bitmap_text_layers_drop_full(void); /* the scale-1 layers made for a freeze */
extern float font_box_scale; /* font.c: sizes times this (a bitmap's text_mult, set around a call) */
extern float font_box_sx;
void font_box_begin(float mult);
#define WITH_TEXT_MULT(bm, call) do { font_box_begin((bm)->text_mult); call; font_box_begin(1); } while (0)
void font_draw_text_scaled(Bitmap *b, VALUE font, int x, int y, int w, int h, VALUE str, int align, float scale, int xs);

extern VALUE cBitmap, cFont;
Bitmap *bitmap_get(VALUE v); /* raises if disposed */
px_t *bitmap_px(Bitmap *b); /* its pixels (read again if dropped); NULL: no memory */
void bitmap_uploaded(Bitmap *b); /* gpu.c: its texture is up to date */
/* gpu.c: an image that has let go of its pixels, read from its .mkxi file
 * row by row (rows: y0, n rows, their pixels); false: not possible */
/* rows: false = enough (the rest isn't read) */
bool bitmap_opaque(Bitmap *b); /* no transparent pixel (3D: a full-screen picture stays flat) */
bool bitmap_stream_file(Bitmap *b, bool (*rows)(void *ctx, int y0, int n, const px_t *px), void *ctx);
/* rows y0 .. y1-1 of a big .mkxi without reading the rest (false: not
 * possible for this image: then bitmap_stream_file) */
bool bitmap_read_rows(Bitmap *b, int y0, int y1, bool (*rows)(void *ctx, int y0, int n, const px_t *px), void *ctx);
void gpu_preload_begin(void);
void gpu_startup_progress(float frac); /* gpu.c: the loading bar at the start */
bool audio_release_memory(void); /* audio.c: a cached sound effect let go of (textures need room) */
/* audio.c: a movie's sound (movie.c) */
bool audio_movie_open(int rate, int channels);
int16_t *audio_movie_buffer(void);
int audio_movie_buffer_frames(void);
void audio_movie_queue(int frames);
long long audio_movie_played(void);
bool audio_movie_idle(void);
void audio_movie_close(void);
/* gpu.c: a movie frame (a texture filled by the Y2R unit) on the top screen */
void gpu_movie_frame(void *c3d_tex, int w, int h);
void init_movie(void);       /* movie.c: Graphics.play_movie */
bool input_skip_movie(void); /* input.c */
void gpu_preload(Bitmap *b, Rect r); /* gpu.c: the texture (pieces) for r, now */
/* pack.c: the game's files in Game.data */
struct _reent;
struct stat;
void pack_init(const void *sd_devoptab);
bool pack_active(void);
bool pack_is(void *fd);
bool pack_first(const char *path);
bool pack_chdir(const char *path, bool done);
void pack_note_write(const char *path);
bool pack_dir_open(void *it, const char *path);
bool pack_dir_is(void *it);
void pack_dir_seen(void *it, const char *name);
bool pack_dir_next(void *it, char *filename, struct stat *st);
void pack_dir_reset(void *it);
void pack_dir_close(void *it);
int pack_open(struct _reent *r, void *fileStruct, const char *path, int flags);
int pack_close(void *fd);
long pack_read(struct _reent *r, void *fd, char *ptr, size_t len);
long pack_seek(struct _reent *r, void *fd, long pos, int dir);
int pack_fstat(void *fd, struct stat *st);
int pack_stat(const char *path, struct stat *st);
void pack_list(const char *dir, void (*add)(const char *name, void *ctx), void *ctx);
/* a tiled .mkxi's tile (i, j) unpacked (a buffer reused by the next call;
 * NULL: not a tiled image); its size in *tw, *th; *tile its edge length */
const px_t *bitmap_tile(Bitmap *b, int i, int j, int *tw, int *th, int *tile);
int bitmap_tile_alias(Bitmap *b, int k, int piece, int n); /* the first tile with the same data */
void bitmap_tile_size(Bitmap *b, int *tile); /* 0: not a tiled image */
px_t *bitmap_px_alone(Bitmap *b); /* bitmap_px when no other image's pixels are in use */
extern unsigned bitmap_released;
size_t heap_free(void);     /* free normal memory (memory.c) */
/* memory.c: pixel buffers (64 KB and more in an arena of their own) */
#define PX_MAP_MIN (64 * 1024)
void *px_alloc(size_t bytes, bool zero);
void *px_alloc_at(size_t bytes, bool zero, bool keep); /* keep: from the arena's top */
void px_free(void *p, size_t bytes);
bool px_in_arena(const void *p);
void mem_init(int percent, size_t for_ruby); /* for_ruby: what the rest should keep at least */
bool mem_arena_fits(size_t bytes);
extern bool mem_tight; /* little memory for big scripts: the arena is in the graphics memory */
void mem_tell_ruby(void); /* (at safe points: may run Ruby's garbage collector) */
size_t mem_arena_free(void);
size_t mem_largest_free(void);
extern unsigned mkxpz_malloc_retries; /* (ruby-compat: malloc tried again) */
extern size_t mem_big_bytes; /* (malloc blocks in the arena, memory.c) */
extern unsigned mem_big_n;
bool mem_release(size_t need, bool in_arena); /* bitmap.c */
extern unsigned mem_px_maps;
extern size_t mem_px_bytes;
extern size_t mem_stack_bytes;
Bitmap *bitmap_get_maybe(VALUE v); /* NULL for nil or disposed */
VALUE bitmap_new_size(int w, int h);
void bitmap_blt(Bitmap *dst, int dx, int dy, Bitmap *src, Rect sr, int opacity);
void init_bitmap(void);
void init_font(void);
/* text into a bitmap (font.c) */
void font_draw_text(Bitmap *b, VALUE font, int x, int y, int w, int h, VALUE str, int align);
void font_text_size(VALUE font, VALUE str, int *w, int *h);

/* --- drawing onto the screen buffer (scene.c) */
typedef struct {
	px_t *px;          /* software drawing; NULL: the GPU */
	int w, h, stride;
	Rect clip;
	bool gpu;
	const Tone *tone;  /* GPU: the viewport's tone, applied to what's drawn */
} Canvas;

/* draw part of a bitmap: position, zoom, mirror, opacity, blend type,
 * color and tone (NULL: none) */
typedef struct {
	int x, y;          /* where the source rect's top left goes */
	double zx, zy;
	bool mirror;
	int opacity;       /* 0..255 */
	int blend;         /* 0 normal, 1 add, 2 subtract */
	const Color *color;
	const Tone *tone;
	int bush_depth, bush_opacity;
	double angle;      /* GPU only: rotation around (cx, cy) */
	float cx, cy;
} DrawOpts;
void canvas_draw(Canvas *c, Bitmap *src, Rect sr, const DrawOpts *o);
void canvas_effect(Canvas *c, Rect r, const Color *color, const Tone *tone);
void canvas_fill(Canvas *c, Rect r, px_t p);

/* gpu.c */
extern bool gpu_on;
void gpu_init(void);
void gpu_set_screen(int w, int h);
/* fit with wide_text: the picture is this much wider on each side than
 * the game's screen (the sides show only elements marked mkxpz_wide) */
extern int gpu_margin;
void gpu_draw(Canvas *c, Bitmap *src, Rect sr, const DrawOpts *o);
void gpu_fill(Canvas *c, Rect r, const Color *col, int alpha);
void gpu_forget(Bitmap *b);
void gpu_frame_begin(void);
void gpu_frame_begin_sync(bool sync);
void gpu_scene_begin(int which); /* 0: the picture, 1: the frozen picture */
void gpu_present(int frozen_alpha, int brightness);
void gpu_frame_end(void);
/* window.c: a window's contents have recorded texts: drawn sharp on the
 * finished picture (gx, gy: the contents' origin, clip: what shows, in
 * game pixels) */
void gpu_text_layer(Bitmap *cont, int gx, int gy, Rect clip, int opacity);
void gpu_text_forget(Bitmap *b);
extern int gpu_top_xs; /* 2: the top screen in wide mode (800 across) */
bool gpu_wide_possible(void);
bool gpu_snapshot_begin(void);
void gpu_snapshot_end(px_t *dst, int w, int h);
bool gpu_wide_auto(void);    /* what "auto" chooses */
extern unsigned text_layer_epoch; /* bitmap.c: changed, every text layer is made again */
extern int gpu_redraw_frames;     /* gpu.c: frames still drawn in full (none skipped) after 2D/3D changed */
bool gpu_stereo_update(void);
bool gpu_stereo_on(void);
#define STEREO_MAX 4 /* 3D: the most a layer is shifted per eye (game pixels) */
#define WIDE_INSET 8 /* wide text boxes: this far from the screen's edges (game pixels; more than STEREO_MAX) */  /* 3D on or off (setting and slider); true: on */
void gpu_present_eye(int eye, float dx); /* 3D: which eye, its picture moved by dx screen pixels */
bool gpu_frozen_right_ready(void);   /* 3D freeze: the right eye's frozen picture can be made */
void gpu_set_frozen_eyes(bool on);   /* the frozen picture: one per eye (scene 1 and 3) */
void gpu_scene_darken(int brightness); /* the scene just drawn: the screen's brightness into it */
float gpu_scale_x(void);
bool system_is_emulator(void); /* gpu.c: Citra / Azahar */
void gpu_set_wide(void); /* bitmap.c: disposed or freed */
/* loading bar: an extra frame (the last picture and a bar at the top) while
 * something loads for a long time between frames */
void gpu_loading_frame(int frozen_alpha, int brightness, float frac);
bool gpu_in_frame(void);
unsigned long long gpu_last_frame_end(void);
void loading_tick(float frac); /* graphics.c; frac < 0: progress unknown */
/* (the log: loads that took a while, with their name) */
void log_slow_load(const char *what, const char *name, unsigned long long since_tick);
void writing_tick(void);       /* graphics.c: something was written to the SD card */
void gpu_activity_load(void);
void gpu_activity_write(void);
bool gpu_tiles_begin(Canvas *c, Bitmap *b, int opacity);
bool gpu_plane(Canvas *c, Bitmap *b, int bx, int by, double zx, double zy, int opacity, int blend,
               const Color *color, const Tone *tone);
/* vertex buffers (tilemaps): 9 floats per vertex (x y z, u v, r g b a) */
void gpu_untextured_begin(Canvas *c);
void gpu_draw_buffer(const float *verts, int first, int count, float tx, float ty);
void *gpu_alloc(size_t bytes);
void gpu_free(void *p);
void gpu_flush(const void *p, size_t bytes);
void gpu_tile(float sx, float sy, float sw, float sh, float dx, float dy, float dw, float dh);

/* scene elements: sprites, planes, windows, tilemaps; inside a viewport or
 * on the screen. Sorted by z, then by a sprite's y, then by creation. */
typedef struct Element Element;
struct Element {
	int z;
	unsigned id;
	VALUE self;
	VALUE viewport;   /* Viewport or nil */
	bool is_viewport;
	int z_offset;     /* tilemap layers above characters */
	const bool *shown; /* sprites: their visible (false: left out before sorting) */
	const int *sort_y; /* sprites: their y (same z: the lower one in front, as in RGSS2/3) */
	signed char layer; /* 3D: -1 behind the screen (planes: parallax), 1 in front (windows), 0 as its viewport */
	bool wide;        /* mkxpz_wide: may use the screen's sides (gpu_margin) */
	void (*draw)(Element *e, Canvas *c, int ox, int oy);
	void (*draw_z)(Element *e, Canvas *c, int ox, int oy, int layer);
	bool (*bounds)(const Element *e, Rect *r); /* 3D: where it draws (at ox, oy 0), if known */
	bool (*opaque)(const Element *e);         /* 3D: nothing shows through it (NULL: as if so) */
	Element *next;    /* registry */
};
void element_register(Element *e, VALUE self, VALUE viewport);
void element_unregister(Element *e);
void scene_draw(Canvas *c);
/* 3D: the horizontal shift (game pixels) for things behind the screen, on
 * it, in front of it, for the eye being drawn (0: no 3D) */
extern int stereo_shift[3];

extern VALUE cViewport, cSprite, cPlane, cWindow, cTilemap;
void init_scene(void);
void init_fast(void); /* native Sprite_Character#update (scene.c) */
void init_events(void); /* native Game_Event#refresh (events.c) */
void init_window(void);
void init_tilemap(void);

/* --- Graphics, Input, Audio, Kernel */
extern int screen_w, screen_h;
void init_graphics(void);
void init_input(void);
bool input_speedup(void); /* input.c: the speed-up button is held */
float input_reset_hold(void); /* input.c: R held for a reset: 0 not (yet) shown, up to 1 */
void init_audio(void);
bool audio_start(void); /* false: no sound (no DSP firmware) */
void audio_stop(void);
void init_kernel(void);
void input_poll(void); /* once per frame, from Graphics.update */
void engine_check_reset(void);

/* --- helpers */
int num2int(VALUE v);
double num2dbl(VALUE v);
#define CLAMP(v, lo, hi) ((v) < (lo) ? (lo) : (v) > (hi) ? (hi) : (v))
#define DEF_ATTR(klass, name, getter, setter) \
	rb_define_method(klass, name, getter, 0); \
	rb_define_method(klass, name "=", setter, 1)

extern VALUE eRGSSError, eRGSSReset;
/* files.c: the game's files, found through cached folder listings */
bool file_find(const char *path, const char *const *exts, char *out, size_t n);

/* settings.c: START in the game */
typedef struct {
	int music_volume, sound_volume; /* 0..100 */
	int buttons;    /* 0: B confirm, A cancel, Y dash; 1: A confirm, B cancel, X dash */
	int screen;     /* 0 fit, 1 stretch */
	int wide_text;  /* fit: message boxes over the screen's whole width */
	int frame_skip; /* 0 off, 1 auto */
	int same_sound; /* the same sound effect at most this often at once (0: no limit) */
	int text_size;  /* text in the text boxes: percent of the game's size (100..200) */
	int text_width; /* and its letters stretched across: percent (100..200) */
	int show_speed; /* "Bottom log": messages and speed lines on the bottom screen (off) */
	int log_file;   /* mkxpz-3ds.log in the game folder (off; also on with a file mkxpz-log) */
	int overlay;    /* game speed and memory on the bottom screen */
	int sharp_text; /* window text drawn at the top screen's resolution */
	int smooth;     /* the picture shrunk with 4 samples (smoother edges) */
	int battery;    /* battery icon at the top screen's top left */
	int activity_icons; /* CD while loading, floppy after writing (top right) */
	int stereo;      /* 3D with the slider: parallax behind, windows and pictures in front */
	int wide_screen; /* the top screen's 800 columns: 0 off, 1 on, 2 auto (on, but not on
	                  * the original 2DS, which can't, or in an emulator, which shows half) */
	int colors;     /* 0 normal, 1 vivid (more contrast, for the original 3DS's screen) */
} Settings;
extern Settings settings;
void settings_load(void);
extern bool console_force; /* main.c: bottom screen output shown anyway (errors, the menu) */
void log_set_enabled(bool on); /* main.c: open / close mkxpz-3ds.log */
bool log_enabled(void);
void battery_init(void);
bool battery_get(int *percent, bool *charging); /* battery.c; false: unknown */
int settings_menu(void); /* 1: reset the game, 2: quit to the game list */
extern bool from_game_list; /* main.c: started from the game list (MKXP-Z 3DS.3dsx) */
extern bool quit_to_list;   /* main.c: the game quits, then the list again */
extern bool quit_now;       /* main.c: settings "Quit to ...": no question afterwards */
void audio_volumes_changed(void);
/* rbinternal.c: Ruby internals */
/* (index IV_ABSENT: the class had no such variable while its table had
 * absent_n entries; looked up again once the table has grown) */
typedef struct { VALUE klass; uint32_t index, absent_n; } IvCache;
#define IV_ABSENT 0xffffffffu
VALUE mkxpz_ivar(VALUE obj, ID id, IvCache *c);
VALUE mkxpz_gvar(ID id);
/* a C object's instance variables, its table looked up once (IV() looks
 * it up each time); taken again after anything that may add one (a call
 * into Ruby) */
typedef struct { VALUE obj; VALUE *ptr; uint32_t n; VALUE klass; } IvSet;
void mkxpz_ivars(VALUE obj, IvSet *set);
VALUE mkxpz_ivar_from(IvSet *set, ID id, IvCache *c);
static inline VALUE mkxpz_ivar_from_fast(IvSet *set, ID id, IvCache *c)
{
	if (set->ptr && set->klass == c->klass && c->index < set->n) {
		VALUE v = set->ptr[c->index];
		return v == Qundef ? Qnil : v;
	}
	return mkxpz_ivar_from(set, id, c);
}
#define IVS(set, id) ({ static IvCache ivs_c_; mkxpz_ivar_from_fast((set), (id), &ivs_c_); })
VALUE mkxpz_frame_class_name(VALUE frame, bool *singleton);
/* (the common case inline: a plain object of the cached class; else the
 * function, which also fills the cache) */
/* (c->klass holds a class only for plain objects (T_OBJECT); for C objects
 * it's the class with the lowest bit set, so a matching class here means a
 * plain object without looking at the type) */
static inline VALUE mkxpz_ivar_fast(VALUE obj, ID id, IvCache *c)
{
	if (!RB_SPECIAL_CONST_P(obj) && RBASIC(obj)->klass == c->klass) {
		if (c->index >= ROBJECT_NUMIV(obj))
			return c->index == IV_ABSENT ? mkxpz_ivar(obj, id, c) : Qnil;
		VALUE v = ROBJECT_IVPTR(obj)[c->index];
		return v == Qundef ? Qnil : v;
	}
	return mkxpz_ivar(obj, id, c);
}
#define IV(obj, id) ({ static IvCache iv_c_; mkxpz_ivar_fast((obj), (id), &iv_c_); })
/* setting one the same way (the slot cached; else rb_ivar_set) */
void mkxpz_ivar_set(VALUE obj, ID id, VALUE val, IvCache *c);
#define IVSET(obj, id, val) ({ static IvCache iv_s_; mkxpz_ivar_set((obj), (id), (val), &iv_s_); })
int graphics_frame(void);
unsigned stack_used_kb(void); /* main.c: most of the main stack ever used */ /* graphics.c: Graphics.frame_count */
/* profile.c (file mkxpz-profile) */
extern bool prof_on;
void prof_init(void);
void prof_graphics_begin(void);
void prof_graphics_end(void);
void prof_report(int frames);
void prof_caller(char *out, size_t n);
extern unsigned bitmaps_created;
void status_line(const char *text); /* main.c: the bottom screen's first line */
void say(const char *fmt, ...);
bool menu_pick(char *dir, size_t n); /* menu.c: the game list; false: quit */
bool menu_restart(const char *self, const char *dir); /* menu.c: this app again with the same game */
bool menu_relaunch(const char *self); /* menu.c: the list again after this app quits */
extern int menu_games;      /* menu.c: games in the list (1: started at once) */
bool menu_ask(bool error);            /* menu.c: after a game: true = back to the list */
void log_only(const char *fmt, ...); /* mkxpz-3ds.log only */ /* the bottom screen and mkxpz-3ds.log */
extern int rgss_version; /* 1 XP, 2 VX, 3 VX Ace */

#endif
