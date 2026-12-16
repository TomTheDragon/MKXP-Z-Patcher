/* Faster standard VX Ace events: Game_Event#refresh (with find_proper_page
 * and conditions_met?) in C. On Dazed's street map (108 events) Ruby spent
 * a third of its time there: every switch or variable change asks the map
 * to refresh, and some events change one every frame.
 *
 * Like Sprite_Character#update (scene.c): only while the methods it stands
 * for are the standard ones (boot.rb compares their source text, and asks
 * again for every class it meets: Game_Event subclasses, the classes of
 * $game_switches, $game_variables, $game_self_switches). Conditions it
 * doesn't handle (item, actor, a variable that isn't an Integer) and
 * setup_page call the original Ruby methods. */
#include "engine.h"

static ID id_fast_ok, id_slow_refresh, id_setup_page, id_conditions_met, id_lt,
	gv_switches, gv_variables, gv_self_switches,
	iv_erased, iv_page, iv_event, iv_pages, iv_id, iv_map_id, iv_data, iv_condition,
	iv_switch1_valid, iv_switch1_id, iv_switch2_valid, iv_switch2_id, iv_variable_valid,
	iv_variable_id, iv_variable_value, iv_self_switch_valid, iv_self_switch_ch, iv_item_valid,
	iv_actor_valid;

/* kinds of classes boot.rb checks (MKXPZ_FAST_NEEDS) */
enum { K_EVENT, K_SWITCHES, K_VARIABLES, K_SELF_SWITCHES, K_COUNT };
static const char *const kind_names[K_COUNT] = { "event", "switches", "variables", "self_switches" };

static struct { VALUE klass; int kind; bool ok; } cache[32];
static int ncache;

static bool fast_ok(VALUE obj, int kind)
{
	if (RB_SPECIAL_CONST_P(obj))
		return false;
	VALUE klass = CLASS_OF(obj);
	if (FL_TEST(klass, FL_SINGLETON))
		return false;
	for (int i = 0; i < ncache; i++)
		if (cache[i].klass == klass && cache[i].kind == kind)
			return cache[i].ok;
	bool ok = RTEST(rb_funcall(Qnil, id_fast_ok, 2, klass, ID2SYM(rb_intern(kind_names[kind]))));
	if (ncache < (int) (sizeof cache / sizeof *cache)) {
		rb_gc_register_mark_object(klass);
		cache[ncache].klass = klass;
		cache[ncache].kind = kind;
		cache[ncache++].ok = ok;
	}
	return ok;
}

/* the globals, checked once per refresh of the whole map is enough, but
 * they're cheap: by ID, and their class from the cache */
typedef struct { VALUE sw, var, self_sw; } Globals;

static bool globals(Globals *g)
{
	VALUE s = mkxpz_gvar(gv_switches), v = mkxpz_gvar(gv_variables), ss = mkxpz_gvar(gv_self_switches);
	if (!fast_ok(s, K_SWITCHES) || !fast_ok(v, K_VARIABLES) || !fast_ok(ss, K_SELF_SWITCHES))
		return false;
	g->sw = IV(s, iv_data);
	g->var = IV(v, iv_data);
	g->self_sw = IV(ss, iv_data);
	return RB_TYPE_P(g->sw, T_ARRAY) && RB_TYPE_P(g->var, T_ARRAY) && RB_TYPE_P(g->self_sw, T_HASH);
}

/* $game_switches[id]: @data[id] || false */
static bool switch_on(const Globals *g, VALUE id)
{
	return FIXNUM_P(id) && RTEST(rb_ary_entry(g->sw, FIX2LONG(id)));
}

/* 1 met, 0 not met, -1 ask Ruby */
static int conditions_met(VALUE self, VALUE event, VALUE page, const Globals *g)
{
	VALUE c = IV(page, iv_condition);
	if (!RB_TYPE_P(c, T_OBJECT))
		return -1;
	if (RTEST(IV(c, iv_switch1_valid)) && !switch_on(g, IV(c, iv_switch1_id)))
		return 0;
	if (RTEST(IV(c, iv_switch2_valid)) && !switch_on(g, IV(c, iv_switch2_id)))
		return 0;
	if (RTEST(IV(c, iv_variable_valid))) {
		/* $game_variables[id] < value; @data[id] || 0 */
		VALUE id = IV(c, iv_variable_id), want = IV(c, iv_variable_value);
		if (!FIXNUM_P(id))
			return -1;
		VALUE v = rb_ary_entry(g->var, FIX2LONG(id));
		if (!RTEST(v))
			v = INT2FIX(0);
		if (!FIXNUM_P(v) || !FIXNUM_P(want))
			return -1; /* (Ruby's < for anything else, errors included) */
		if (FIX2LONG(v) < FIX2LONG(want))
			return 0;
	}
	if (RTEST(IV(c, iv_self_switch_valid))) {
		/* $game_self_switches[[@map_id, @event.id, ch]] == true */
		VALUE key = rb_ary_new_from_args(3, IV(self, iv_map_id), IV(event, iv_id), IV(c, iv_self_switch_ch));
		if (rb_hash_lookup2(g->self_sw, key, Qnil) != Qtrue)
			return 0;
	}
	if (RTEST(IV(c, iv_item_valid)) || RTEST(IV(c, iv_actor_valid)))
		return -1;
	return 1;
}

/* find_proper_page: the last page whose conditions are met (nil: none);
 * Qundef: not here (the caller runs the Ruby method) */
static VALUE find_page(VALUE self, const Globals *g)
{
	VALUE event = IV(self, iv_event);
	if (!RB_TYPE_P(event, T_OBJECT))
		return Qundef;
	VALUE pages = IV(event, iv_pages);
	if (!RB_TYPE_P(pages, T_ARRAY))
		return Qundef;
	for (long i = RARRAY_LEN(pages) - 1; i >= 0; i--) {
		VALUE page = RARRAY_AREF(pages, i);
		int met = RB_TYPE_P(page, T_OBJECT) ? conditions_met(self, event, page, g) : -1;
		if (met < 0)
			met = RTEST(rb_funcall(self, id_conditions_met, 1, page));
		if (met)
			return page;
	}
	return Qnil;
}

static VALUE fast_refresh(VALUE self)
{
	Globals g;
	if (!fast_ok(self, K_EVENT) || !globals(&g))
		return rb_funcall(self, id_slow_refresh, 0);
	/* new_page = @erased ? nil : find_proper_page */
	VALUE new_page = RTEST(IV(self, iv_erased)) ? Qnil : find_page(self, &g);
	if (new_page == Qundef)
		return rb_funcall(self, id_slow_refresh, 0);
	/* setup_page(new_page) if !new_page || new_page != @page (RPG pages
	 * compare by identity) */
	if (NIL_P(new_page) || new_page != IV(self, iv_page))
		return rb_funcall(self, id_setup_page, 1, new_page);
	return Qnil;
}

/* VX's standard Game_Event#refresh: the same search (its pages from the
 * last, conditions_met?), then clear_starting, setup and
 * check_event_trigger_auto when the page changed (the game's methods) */
static ID id_clear_starting, id_setup_ev, id_check_auto;
static VALUE fast_refresh_vx(VALUE self)
{
	Globals g;
	if (!fast_ok(self, K_EVENT) || !globals(&g))
		return rb_funcall(self, id_slow_refresh, 0);
	VALUE new_page = RTEST(IV(self, iv_erased)) ? Qnil : find_page(self, &g);
	if (new_page == Qundef)
		return rb_funcall(self, id_slow_refresh, 0);
	if (new_page != IV(self, iv_page)) {
		rb_funcall(self, id_clear_starting, 0);
		rb_funcall(self, id_setup_ev, 1, new_page);
		rb_funcall(self, id_check_auto, 0);
	}
	return Qnil;
}

static VALUE fast_install_events_vx(VALUE self, VALUE klass)
{
	(void) self;
	rb_define_method(klass, "refresh", fast_refresh_vx, 0);
	return Qtrue;
}

/* RPG Maker XP's standard Game_Event#refresh: the conditions inline (no
 * conditions_met?), switches and variables only up to ID 5000; when the
 * page found is the one the event has, it returns there; else (and for
 * values it doesn't handle) the Ruby method does all of it. Middens: 247
 * events refreshed whenever a parallel event sets a switch. */
static int conditions_met_xp(VALUE self, VALUE event, VALUE page, const Globals *g)
{
	VALUE c = IV(page, iv_condition);
	if (!RB_TYPE_P(c, T_OBJECT))
		return -1;
	VALUE ids[2] = { RTEST(IV(c, iv_switch1_valid)) ? IV(c, iv_switch1_id) : Qundef,
	                 RTEST(IV(c, iv_switch2_valid)) ? IV(c, iv_switch2_id) : Qundef };
	for (int i = 0; i < 2; i++) {
		if (ids[i] == Qundef)
			continue;
		/* $game_switches[id] == false: next */
		if (!FIXNUM_P(ids[i]))
			return -1;
		long id = FIX2LONG(ids[i]);
		VALUE v = id <= 5000 ? rb_ary_entry(g->sw, id) : Qnil;
		if (!RTEST(v))
			return 0;
	}
	if (RTEST(IV(c, iv_variable_valid))) {
		/* $game_variables[id] < value: next */
		VALUE id = IV(c, iv_variable_id), want = IV(c, iv_variable_value);
		if (!FIXNUM_P(id))
			return -1;
		VALUE v = FIX2LONG(id) <= 5000 ? rb_ary_entry(g->var, FIX2LONG(id)) : Qnil;
		if (NIL_P(v))
			v = INT2FIX(0);
		if (!FIXNUM_P(v) || !FIXNUM_P(want))
			return -1;
		if (FIX2LONG(v) < FIX2LONG(want))
			return 0;
	}
	if (RTEST(IV(c, iv_self_switch_valid))) {
		/* $game_self_switches[[@map_id, @event.id, ch]] != true: next */
		VALUE key = rb_ary_new_from_args(3, IV(self, iv_map_id), IV(event, iv_id), IV(c, iv_self_switch_ch));
		if (rb_hash_lookup2(g->self_sw, key, Qnil) != Qtrue)
			return 0;
	}
	return 1;
}

static VALUE fast_refresh_xp(VALUE self)
{
	Globals g;
	if (!fast_ok(self, K_EVENT) || !globals(&g))
		return rb_funcall(self, id_slow_refresh, 0);
	VALUE new_page = Qnil;
	if (!RTEST(IV(self, iv_erased))) {
		VALUE event = IV(self, iv_event);
		VALUE pages = RB_TYPE_P(event, T_OBJECT) ? IV(event, iv_pages) : Qnil;
		if (!RB_TYPE_P(pages, T_ARRAY))
			return rb_funcall(self, id_slow_refresh, 0);
		for (long i = RARRAY_LEN(pages) - 1; i >= 0; i--) {
			VALUE page = RARRAY_AREF(pages, i);
			int met = RB_TYPE_P(page, T_OBJECT) ? conditions_met_xp(self, event, page, &g) : -1;
			if (met < 0)
				return rb_funcall(self, id_slow_refresh, 0);
			if (met) {
				new_page = page;
				break;
			}
		}
	}
	/* (new_page == @page: RPG pages compare by identity) */
	if (new_page == IV(self, iv_page))
		return Qnil;
	return rb_funcall(self, id_slow_refresh, 0);
}

static VALUE fast_install_events_xp(VALUE self, VALUE klass)
{
	(void) self;
	rb_define_method(klass, "refresh", fast_refresh_xp, 0);
	return Qtrue;
}

/* (tests: the page the C code finds, to compare with find_proper_page) */
static VALUE fast_find_page(VALUE self)
{
	Globals g;
	if (!globals(&g))
		return Qfalse;
	VALUE p = find_page(self, &g);
	return p == Qundef ? Qfalse : p;
}

/* (boot.rb, once it checked the scripts) */
static VALUE fast_install_events(VALUE self, VALUE klass)
{
	(void) self;
	rb_define_method(klass, "refresh", fast_refresh, 0);
	rb_define_method(klass, "mkxpz_fast_find_page", fast_find_page, 0);
	return Qtrue;
}

/* --- "Anti Lag VX" (Anaryu, used by many VX games, e.g. Changed):
 * Game_Event#on_screen, asked twice per event every frame (Changed: 269
 * events, half of the game's time). boot.rb installs this only while the
 * method's text is the script's (checksum) and Game_Map#display_x/y are
 * plain readers. Values it doesn't handle: the Ruby method. */
static ID id_slow_on_screen, iv_width, iv_height, iv_real_x, iv_real_y, iv_xov, iv_yov, iv_xos, iv_yos,
	iv_display_x, iv_display_y, gv_game_map;
static VALUE antilag_map_class;

static VALUE fast_on_screen(VALUE self)
{
	VALUE w = IV(self, iv_width), h = IV(self, iv_height);
	if (!FIXNUM_P(w) || !FIXNUM_P(h))
		return rb_funcall(self, id_slow_on_screen, 0); /* (sizes not known yet) */
	VALUE xov = IV(self, iv_xov), yov = IV(self, iv_yov);
	if (NIL_P(xov) || NIL_P(yov))
		return Qtrue;
	VALUE gm = mkxpz_gvar(gv_game_map);
	VALUE xos = IV(self, iv_xos), yos = IV(self, iv_yos), rx = IV(self, iv_real_x), ry = IV(self, iv_real_y);
	if (RB_SPECIAL_CONST_P(gm) || CLASS_OF(gm) != antilag_map_class)
		return rb_funcall(self, id_slow_on_screen, 0);
	VALUE dx = IV(gm, iv_display_x), dy = IV(gm, iv_display_y);
	if (!FIXNUM_P(xov) || !FIXNUM_P(yov) || !FIXNUM_P(xos) || !FIXNUM_P(yos) || !FIXNUM_P(rx) || !FIXNUM_P(ry) ||
	    !FIXNUM_P(dx) || !FIXNUM_P(dy))
		return rb_funcall(self, id_slow_on_screen, 0);
	/* (Ruby's integer division rounds down) */
	long hw = FIX2LONG(w) >= 0 ? FIX2LONG(w) / 2 : -((-FIX2LONG(w) + 1) / 2);
	long hh = FIX2LONG(h) >= 0 ? FIX2LONG(h) / 2 : -((-FIX2LONG(h) + 1) / 2);
	long x = FIX2LONG(rx), y = FIX2LONG(ry), d = FIX2LONG(dx), e = FIX2LONG(dy);
	bool xin = x <= d + FIX2LONG(xov) + hw && x >= d - FIX2LONG(xos) - hw;
	bool yin = y <= e + FIX2LONG(yov) + hh && y >= e - FIX2LONG(yos) - hh;
	return xin && yin ? Qtrue : Qfalse;
}

/* "Anti Lag VX"'s per-frame loops: Game_Event#update (with update?) and
 * Spriteset_Map#update_characters, calling the native on_screen, event and
 * sprite updates directly (each ~2 us less than a Ruby call, 3-4 calls per
 * event every frame). Only for classes boot.rb confirms (mkxpz_antilag_ok?):
 * that their methods resolve to exactly these native ones, and that
 * on_old / on_new / character are plain accessors; else a Ruby call. */
VALUE mkxpz_sprite_update_vx(VALUE sprite); /* scene.c */
VALUE mkxpz_event_update_vx(VALUE event);
static ID id_antilag_ok, id_slow_antilag_update, id_slow_update_characters, id_on_screen, id_update_q,
	id_pre_antilag_update, id_update, id_on_old_set, iv_ignore_update, iv_allow_screen_ignore, iv_force_update,
	iv_move_route_forcing, iv_character_sprites, iv_character, iv_on_old, iv_on_new;
enum { A_EVENT, A_ATTRS, A_SPRITE, A_COUNT };
static const char *const antilag_kinds[A_COUNT] = { "event", "attrs", "sprite" };
static struct { VALUE klass; int kind; bool ok; } acache[48];
static int nacache;

static bool antilag_ok(VALUE obj, int kind)
{
	if (RB_SPECIAL_CONST_P(obj))
		return false;
	VALUE klass = CLASS_OF(obj);
	if (FL_TEST(klass, FL_SINGLETON))
		return false;
	for (int i = 0; i < nacache; i++)
		if (acache[i].klass == klass && acache[i].kind == kind)
			return acache[i].ok;
	bool ok = RTEST(rb_funcall(Qnil, id_antilag_ok, 2, klass, ID2SYM(rb_intern(antilag_kinds[kind]))));
	if (nacache < (int) (sizeof acache / sizeof *acache)) {
		rb_gc_register_mark_object(klass);
		acache[nacache].klass = klass;
		acache[nacache].kind = kind;
		acache[nacache++].ok = ok;
	}
	return ok;
}

static VALUE on_screen_of(VALUE chr)
{
	return antilag_ok(chr, A_EVENT) ? fast_on_screen(chr) : rb_funcall(chr, id_on_screen, 0);
}

/* def update; if update?; pre_antilag_update; end; end */
static VALUE fast_antilag_update(VALUE self)
{
	if (!antilag_ok(self, A_EVENT))
		return rb_funcall(self, id_slow_antilag_update, 0);
	/* update?: ignore = ((not @ignore_update) and (on_screen and @allow_screen_ignore))
	 *          @force_update or ignore or @move_route_forcing */
	bool ignore = false;
	if (!RTEST(IV(self, iv_ignore_update))) {
		VALUE on = fast_on_screen(self);
		ignore = RTEST(on) && RTEST(IV(self, iv_allow_screen_ignore));
	}
	if (RTEST(IV(self, iv_force_update)) || ignore || RTEST(IV(self, iv_move_route_forcing)))
		return mkxpz_event_update_vx(self);
	return Qnil;
}

/* for sprite in @character_sprites
 *   on = sprite.character.on_screen
 *   sprite.update if on || sprite.character.on_old = true
 *   sprite.character.on_old = sprite.character.on_new
 * end */
static VALUE fast_update_characters(VALUE self)
{
	VALUE list = IV(self, iv_character_sprites);
	if (!RB_TYPE_P(list, T_ARRAY))
		return rb_funcall(self, id_slow_update_characters, 0);
	for (long i = 0; i < RARRAY_LEN(list); i++) {
		VALUE sprite = RARRAY_AREF(list, i);
		bool direct = antilag_ok(sprite, A_SPRITE);
		VALUE chr = direct ? IV(sprite, iv_character) : rb_funcall(sprite, rb_intern("character"), 0);
		bool attrs = antilag_ok(chr, A_ATTRS);
		VALUE on = on_screen_of(chr);
		if (!RTEST(on)) {
			if (attrs)
				rb_ivar_set(chr, iv_on_old, Qtrue);
			else
				rb_funcall(chr, id_on_old_set, 1, Qtrue);
		}
		if (direct)
			mkxpz_sprite_update_vx(sprite);
		else
			rb_funcall(sprite, id_update, 0);
		if (!direct)
			chr = rb_funcall(sprite, rb_intern("character"), 0);
		else
			chr = IV(sprite, iv_character);
		if (antilag_ok(chr, A_ATTRS))
			rb_ivar_set(chr, iv_on_old, IV(chr, iv_on_new));
		else
			rb_funcall(chr, id_on_old_set, 1, rb_funcall(chr, rb_intern("on_new"), 0));
	}
	return list;
}

/* Game_Map#update_events (VX's standard): each event's update called
 * directly when it is one of the engine's (event_update_kind: which one
 * Game_Event#update is), the common events in Ruby */
VALUE rb_hash_values(VALUE hash); /* (Ruby's hash.c; only in its internal headers) */
static int event_update_kind; /* 0 Ruby, 1 "Anti Lag VX"'s (events.c), 2 VX's (scene.c) */
static ID id_slow_update_events, iv_events, iv_common_events, id_events_direct_ok;
static VALUE event_update_class;
static VALUE common_event_class; /* (Game_CommonEvent when its update is the standard one) */
static ID iv_interpreter;

static VALUE update_event(VALUE e)
{
	if (event_update_kind && !RB_SPECIAL_CONST_P(e) && CLASS_OF(e) == event_update_class)
		return event_update_kind == 1 ? fast_antilag_update(e) : mkxpz_event_update_vx(e);
	return rb_funcall(e, id_update, 0);
}

static VALUE fast_update_events(VALUE self)
{
	VALUE ev = IV(self, iv_events), ce = IV(self, iv_common_events);
	if (!RB_TYPE_P(ev, T_HASH) || !RB_TYPE_P(ce, T_HASH))
		return rb_funcall(self, id_slow_update_events, 0);
	VALUE list = rb_hash_values(ev); /* (a snapshot, as @events.values) */
	for (long i = 0; i < RARRAY_LEN(list); i++)
		update_event(RARRAY_AREF(list, i));
	list = rb_hash_values(ce);
	for (long i = 0; i < RARRAY_LEN(list); i++) {
		VALUE c = RARRAY_AREF(list, i);
		/* (VX's standard Game_CommonEvent#update does nothing without a
		 * parallel process) */
		if (common_event_class && !RB_SPECIAL_CONST_P(c) && CLASS_OF(c) == common_event_class &&
		    NIL_P(IV(c, iv_interpreter)))
			continue;
		rb_funcall(c, id_update, 0);
	}
	RB_GC_GUARD(list);
	return Qnil;
}

/* Game_Map#events_xy (VX's standard): the events at x, y; pos? (standard)
 * read in C for the engine's events */
static ID id_slow_events_xy, id_pos_q, iv_x, iv_y;
static VALUE events_xy_map_class, events_xy_event_class;

static VALUE fast_events_xy(VALUE self, VALUE x, VALUE y)
{
	VALUE gm = mkxpz_gvar(gv_game_map);
	if (RB_SPECIAL_CONST_P(gm) || CLASS_OF(gm) != events_xy_map_class || !FIXNUM_P(x) || !FIXNUM_P(y))
		return rb_funcall(self, id_slow_events_xy, 2, x, y);
	VALUE ev = IV(gm, iv_events);
	if (!RB_TYPE_P(ev, T_HASH))
		return rb_funcall(self, id_slow_events_xy, 2, x, y);
	VALUE result = rb_ary_new(), list = rb_hash_values(ev);
	for (long i = 0; i < RARRAY_LEN(list); i++) {
		VALUE e = RARRAY_AREF(list, i), ex, ey;
		bool at;
		if (!RB_SPECIAL_CONST_P(e) && CLASS_OF(e) == events_xy_event_class && FIXNUM_P(ex = IV(e, iv_x)) &&
		    FIXNUM_P(ey = IV(e, iv_y)))
			at = ex == x && ey == y; /* (fixnums: equal values, equal VALUEs) */
		else
			at = RTEST(rb_funcall(e, id_pos_q, 2, x, y));
		if (at)
			rb_ary_push(result, e);
	}
	RB_GC_GUARD(list);
	return result;
}

static VALUE fast_install_vx_map_more(VALUE self, VALUE common_class, VALUE map_class, VALUE event_class)
{
	(void) self;
	if (RTEST(common_class)) {
		common_event_class = common_class;
		rb_gc_register_mark_object(common_class);
	}
	if (RTEST(map_class)) {
		events_xy_map_class = rb_obj_class(mkxpz_gvar(gv_game_map)) == rb_cNilClass ? map_class
		                                                                          : CLASS_OF(mkxpz_gvar(gv_game_map));
		events_xy_event_class = event_class;
		rb_gc_register_mark_object(map_class);
		rb_gc_register_mark_object(event_class);
		rb_define_method(map_class, "events_xy", fast_events_xy, 2);
	}
	return Qtrue;
}

/* Game_Interpreter#setup_starting_event (VX's standard): the event loop
 * (each event's @starting) in C; refresh, a reserved common event and
 * the autorun common events in Ruby (mkxpz_setup_starting_rest) */
static ID id_slow_setup_starting, id_setup_starting_rest, id_start_event, iv_need_refresh, iv_starting,
	gv_game_temp, iv_common_event_id, id_refresh;
static VALUE starting_map_class, starting_temp_class, starting_event_class;
static bool autorun_native;
static ID gv_data_common_events, gv_game_switches, iv_ce_trigger, iv_ce_switch_id, iv_ce_list, id_aref, id_setup;

/* (below: x, y, direction read directly when the standard readers) */
static bool chr_attrs_native;
static ID iv_ch_x, iv_ch_y, iv_ch_direction;
/* (below: $game_switches / $game_variables read in C) */
static VALUE switches_class, variables_class;
static VALUE gd_get(VALUE obj, VALUE cls, VALUE id, VALUE dflt);
#define SWITCH(id) gd_get(mkxpz_gvar(gv_game_switches), switches_class, (id), Qfalse)
#define VARIABLE(id) gd_get(mkxpz_gvar(gv_game_variables), variables_class, (id), INT2FIX(0))
static ID gv_game_switches, gv_game_variables;

static VALUE fast_setup_starting_event(VALUE self)
{
	VALUE gm = mkxpz_gvar(gv_game_map), gt = mkxpz_gvar(gv_game_temp);
	if (RB_SPECIAL_CONST_P(gm) || CLASS_OF(gm) != starting_map_class || RB_SPECIAL_CONST_P(gt) ||
	    CLASS_OF(gt) != starting_temp_class)
		return rb_funcall(self, id_slow_setup_starting, 0);
	if (RTEST(IV(gm, iv_need_refresh)))
		rb_funcall(gm, id_refresh, 0);
	VALUE ce = IV(gt, iv_common_event_id);
	if (!FIXNUM_P(ce) || FIX2LONG(ce) > 0)
		return rb_funcall(self, id_slow_setup_starting, 0); /* (a reserved common event: all in Ruby) */
	VALUE ev = IV(gm, iv_events);
	if (!RB_TYPE_P(ev, T_HASH))
		return rb_funcall(self, id_slow_setup_starting, 0);
	VALUE list = rb_hash_values(ev);
	for (long i = 0; i < RARRAY_LEN(list); i++) {
		VALUE e = RARRAY_AREF(list, i);
		VALUE st = !RB_SPECIAL_CONST_P(e) && CLASS_OF(e) == starting_event_class ? IV(e, iv_starting)
		                                                                       : rb_funcall(e, rb_intern("starting"), 0);
		if (RTEST(st))
			return rb_funcall(self, id_start_event, 1, e); /* clear_starting; setup(event.list, event.id) */
	}
	RB_GC_GUARD(list);
	if (!autorun_native)
		return rb_funcall(self, id_setup_starting_rest, 0);
	/* the autorun common events (trigger 1) whose switch is on: the first
	 * one set up (the standard code made $data_common_events.compact for it
	 * every frame) */
	VALUE ces = mkxpz_gvar(gv_data_common_events);
	if (!RB_TYPE_P(ces, T_ARRAY))
		return rb_funcall(self, id_setup_starting_rest, 0);
	for (long i = 0; i < RARRAY_LEN(ces); i++) {
		VALUE c = RARRAY_AREF(ces, i);
		if (NIL_P(c))
			continue;
		if (RB_SPECIAL_CONST_P(c) || RB_BUILTIN_TYPE(c) != T_OBJECT)
			return rb_funcall(self, id_setup_starting_rest, 0);
		if (IV(c, iv_ce_trigger) != INT2FIX(1))
			continue;
		VALUE sw = SWITCH(IV(c, iv_ce_switch_id));
		if (sw == Qtrue)
			return rb_funcall(self, id_setup, 1, IV(c, iv_ce_list));
	}
	RB_GC_GUARD(ces);
	return Qnil;
}

static VALUE fast_vx_autorun(VALUE self, VALUE on)
{
	(void) self;
	autorun_native = RTEST(on);
	return on;
}

/* --- Game_Interpreter#update (VX's standard): the loop and the command
 * dispatch (execute_command) in C; the conditional branch (111) for
 * switches, variables and self switches, else (411) and the branch's skip
 * too; every other command is the game's own command_NNN, called as the
 * standard dispatch does (@params and @indent set first). The parallel
 * events of a busy map ran ~40 commands a frame through Ruby. */
static ID iv_i_map_id, iv_i_event_id, iv_i_child, iv_i_message_waiting, iv_i_moving_character, iv_i_wait_count,
	iv_i_list, iv_i_main, iv_i_index, iv_i_params, iv_i_indent, iv_i_branch, iv_i_original_event_id,
	iv_c_code, iv_c_indent, iv_c_parameters, iv_gm_map_id, gv_game_troop, gv_game_variables,
	gv_game_self_switches, id_forcing_battler, id_next_scene, id_move_route_forcing, id_update_i,
	id_setup_starting, id_command_end, id_command_111, id_slow_interp_update;
static VALUE interp_class, interp_map_class;
static VALUE troop_class, temp_class; /* (with the standard forcing_battler / next_scene readers) */
static ID iv_forcing_battler, iv_next_scene;
static ID iv_interp_of_event;
static bool interp_setup_native; /* (the standard setup / clear / command_end) */
static ID command_ids[1000];
static unsigned interp_counts[1000];
/* the codes the standard execute_command calls a method for (others:
 * true) */
static const short command_codes[] = { 101, 102, 402, 403, 103, 111, 411, 112, 413, 113, 115, 117, 118, 119, 121, 122,
	123, 124, 125, 126, 127, 128, 129, 132, 133, 134, 135, 136, 201, 202, 203, 204, 205, 206, 211, 212, 213, 214, 221,
	222, 223, 224, 225, 230, 231, 232, 233, 234, 235, 236, 241, 242, 245, 246, 249, 250, 251, 301, 601, 602, 603, 302,
	303, 311, 312, 313, 314, 315, 316, 317, 318, 319, 320, 321, 322, 323, 331, 332, 333, 334, 335, 336, 337, 339, 340,
	351, 352, 353, 354, 355 };

/* $game_switches / $game_variables: their standard [] and []= read @data
 * here (else the game's methods); dflt: what [] gives for nil */
static ID iv_gd_data, id_aset;
static bool cmd121_native, cmd122_native;

static VALUE gd_get(VALUE obj, VALUE cls, VALUE id, VALUE dflt)
{
	if (cls && !RB_SPECIAL_CONST_P(obj) && CLASS_OF(obj) == cls && FIXNUM_P(id)) {
		VALUE d = IV(obj, iv_gd_data);
		if (RB_TYPE_P(d, T_ARRAY)) {
			VALUE v = rb_ary_entry(d, FIX2LONG(id));
			return NIL_P(v) ? dflt : v;
		}
	}
	return rb_funcall(obj, id_aref, 1, id);
}

static void gd_set(VALUE obj, VALUE cls, VALUE id, VALUE val)
{
	if (cls && !RB_SPECIAL_CONST_P(obj) && CLASS_OF(obj) == cls && FIXNUM_P(id) && FIX2LONG(id) >= 0) {
		VALUE d = IV(obj, iv_gd_data);
		if (RB_TYPE_P(d, T_ARRAY) && !RB_OBJ_FROZEN(d)) {
			if (FIX2LONG(id) <= 5000)
				rb_ary_store(d, FIX2LONG(id), val);
			return;
		}
	}
	rb_funcall(obj, id_aset, 2, id, val);
}
/* Ruby's integer division and remainder (rounded down, the sign of the
 * divisor) */
static long long floordiv(long long a, long long b) { long long q = a / b; return (a % b != 0 && (a < 0) != (b < 0)) ? q - 1 : q; }
static long long floormod(long long a, long long b) { long long m = a % b; return (m != 0 && (m < 0) != (b < 0)) ? m + b : m; }

/* the standard command_121 (control switches); Qundef: the game's */
static VALUE interp_switches(VALUE p)
{
	if (!cmd121_native || !RB_TYPE_P(p, T_ARRAY) || RARRAY_LEN(p) < 3 || !FIXNUM_P(RARRAY_AREF(p, 0)) ||
	    !FIXNUM_P(RARRAY_AREF(p, 1)))
		return Qundef;
	VALUE v = RARRAY_AREF(p, 2) == INT2FIX(0) ? Qtrue : Qfalse, sw = mkxpz_gvar(gv_game_switches);
	bool changed = false;
	for (long i = FIX2LONG(RARRAY_AREF(p, 0)); i <= FIX2LONG(RARRAY_AREF(p, 1)); i++) {
		if (SWITCH(LONG2FIX(i)) != v)
			changed = true;
		gd_set(sw, switches_class, LONG2FIX(i), v);
	}
	/* (the map's events look at their pages again only after a change: the
	 * same values give the same pages; parallel events setting a switch to
	 * what it is every frame refreshed a whole map every frame) */
	if (changed)
		rb_funcall(mkxpz_gvar(gv_game_map), rb_intern("need_refresh="), 1, Qtrue);
	return Qtrue;
}

/* the variables the current map's event pages check (variable_valid): a
 * change of any other one can't change a page (built once per map) */
static unsigned char var_used[5001 / 8 + 1];
static VALUE var_used_events; /* (the map's @events it was built for) */
static long var_used_count;
static int var_used_map = -1;
static ID iv_cond_pages, iv_cond_condition, iv_cond_valid, iv_cond_id, iv_ev_rpg;

static bool variable_checked(long id)
{
	VALUE gm = mkxpz_gvar(gv_game_map);
	VALUE evs = RB_SPECIAL_CONST_P(gm) ? Qnil : IV(gm, iv_events), mid = RB_SPECIAL_CONST_P(gm) ? Qnil : IV(gm, iv_gm_map_id);
	if (!RB_TYPE_P(evs, T_HASH) || !FIXNUM_P(mid) || id < 0 || id > 5000)
		return true;
	if (evs != var_used_events || (long) RHASH_SIZE(evs) != var_used_count || FIX2LONG(mid) != var_used_map) {
		memset(var_used, 0, sizeof var_used);
		VALUE list = rb_hash_values(evs);
		for (long i = 0; i < RARRAY_LEN(list); i++) {
			VALUE e = RARRAY_AREF(list, i), rpg = RB_SPECIAL_CONST_P(e) ? Qnil : IV(e, iv_ev_rpg);
			VALUE pages = RB_SPECIAL_CONST_P(rpg) ? Qnil : IV(rpg, iv_cond_pages);
			if (!RB_TYPE_P(pages, T_ARRAY)) {
				memset(var_used, 0xff, sizeof var_used); /* (unknown: all count) */
				break;
			}
			for (long j = 0; j < RARRAY_LEN(pages); j++) {
				VALUE pg = RARRAY_AREF(pages, j), c = RB_SPECIAL_CONST_P(pg) ? Qnil : IV(pg, iv_cond_condition);
				if (RB_SPECIAL_CONST_P(c)) {
					memset(var_used, 0xff, sizeof var_used);
					break;
				}
				if (!RTEST(IV(c, iv_cond_valid)))
					continue;
				VALUE v = IV(c, iv_cond_id);
				if (FIXNUM_P(v) && FIX2LONG(v) >= 0 && FIX2LONG(v) <= 5000)
					var_used[FIX2LONG(v) >> 3] |= 1 << (FIX2LONG(v) & 7);
				else
					memset(var_used, 0xff, sizeof var_used);
			}
		}
		RB_GC_GUARD(list);
		var_used_events = evs; /* (only compared, never used: no GC mark needed) */
		var_used_count = (long) RHASH_SIZE(evs);
		var_used_map = (int) FIX2LONG(mid);
	}
	return var_used[id >> 3] & (1 << (id & 7));
}

/* VX Ace's standard Game_Switches / Game_Variables / Game_SelfSwitches #[]=:
 * stored, then on_change (the map's refresh) only when the value changed
 * (for a variable: one the map's pages check); the game's on_change, which
 * boot.rb made sure is the standard one */
static ID id_on_change, id_slow_aset;

static VALUE ace_array_set(VALUE self, VALUE id, VALUE val, bool variable)
{
	VALUE d = IV(self, iv_gd_data);
	if (!RB_TYPE_P(d, T_ARRAY) || RB_OBJ_FROZEN(d) || !FIXNUM_P(id) || FIX2LONG(id) < 0)
		return rb_funcall(self, id_slow_aset, 2, id, val);
	VALUE old = rb_ary_entry(d, FIX2LONG(id));
	rb_ary_store(d, FIX2LONG(id), val);
	if (old != val && (!variable || variable_checked(FIX2LONG(id))))
		rb_funcall(self, id_on_change, 0);
	return val;
}
static VALUE ace_switch_set(VALUE self, VALUE id, VALUE val) { return ace_array_set(self, id, val, false); }
static VALUE ace_variable_set(VALUE self, VALUE id, VALUE val) { return ace_array_set(self, id, val, true); }

static VALUE ace_self_switch_set(VALUE self, VALUE key, VALUE val)
{
	VALUE d = IV(self, iv_gd_data);
	if (!RB_TYPE_P(d, T_HASH) || RB_OBJ_FROZEN(d))
		return rb_funcall(self, id_slow_aset, 2, key, val);
	VALUE old = rb_hash_lookup2(d, key, Qundef);
	rb_hash_aset(d, key, val);
	if (old != val)
		rb_funcall(self, id_on_change, 0);
	return val;
}

static VALUE fast_install_ace_gamedata(VALUE self, VALUE sw, VALUE var, VALUE ss)
{
	(void) self;
	if (RTEST(sw))
		rb_define_method(sw, "[]=", ace_switch_set, 2);
	if (RTEST(var))
		rb_define_method(var, "[]=", ace_variable_set, 2);
	if (RTEST(ss))
		rb_define_method(ss, "[]=", ace_self_switch_set, 2);
	return Qtrue;
}

/* the standard command_122 (control variables) for a constant, another
 * variable or a random number; Qundef: the game's */
static VALUE interp_variables(VALUE self, VALUE p)
{
	if (!cmd122_native || !RB_TYPE_P(p, T_ARRAY) || RARRAY_LEN(p) < 5)
		return Qundef;
	VALUE a = RARRAY_AREF(p, 0), b = RARRAY_AREF(p, 1), op = RARRAY_AREF(p, 2), kind = RARRAY_AREF(p, 3);
	if (!FIXNUM_P(a) || !FIXNUM_P(b) || !FIXNUM_P(op) || !FIXNUM_P(kind))
		return Qundef;
	VALUE gv = mkxpz_gvar(gv_game_variables), value;
	/* (all of them whole numbers: else the game's, before any change or
	 * random number) */
	for (long i = FIX2LONG(a); i <= FIX2LONG(b); i++)
		if (!FIXNUM_P(VARIABLE(LONG2FIX(i))))
			return Qundef;
	switch (FIX2LONG(kind)) {
	case 0: value = RARRAY_AREF(p, 4); break;
	case 1: value = VARIABLE(RARRAY_AREF(p, 4)); break;
	case 2: {
		if (RARRAY_LEN(p) < 6 || !FIXNUM_P(RARRAY_AREF(p, 4)) || !FIXNUM_P(RARRAY_AREF(p, 5)))
			return Qundef;
		long lo = FIX2LONG(RARRAY_AREF(p, 4)), hi = FIX2LONG(RARRAY_AREF(p, 5));
		VALUE r = rb_funcall(self, rb_intern("rand"), 1, LONG2NUM(hi - lo + 1)); /* (the game's random numbers) */
		if (!FIXNUM_P(r))
			return Qundef;
		value = LONG2FIX(lo + FIX2LONG(r));
		break;
	}
	case 6: {
		/* a character's x, y, direction, screen_x, screen_y (the game's
		 * get_character and readers); 0 without the character */
		if (RARRAY_LEN(p) < 6 || !FIXNUM_P(RARRAY_AREF(p, 5)))
			return Qundef;
		static const char *const what[] = { "x", "y", "direction", "screen_x", "screen_y" };
		long w = FIX2LONG(RARRAY_AREF(p, 5));
		VALUE ch = rb_funcall(self, rb_intern("get_character"), 1, RARRAY_AREF(p, 4));
		if (w < 0 || w >= 5 || NIL_P(ch))
			value = INT2FIX(0);
		else if (w <= 2 && chr_attrs_native && RB_TYPE_P(ch, T_OBJECT))
			/* (the standard readers; one IV() per variable: each caches its slot) */
			value = w == 0 ? IV(ch, iv_ch_x) : w == 1 ? IV(ch, iv_ch_y) : IV(ch, iv_ch_direction);
		else
			value = rb_funcall(ch, rb_intern(what[w]), 0);
		break;
	}
	case 7: {
		/* map id, party size, gold, steps, play time, timer, save count */
		VALUE o = RARRAY_AREF(p, 4);
		if (!FIXNUM_P(o))
			return Qundef;
		VALUE party = rb_gv_get("$game_party"), sys = rb_gv_get("$game_system");
		switch (FIX2LONG(o)) {
		case 0: value = rb_funcall(mkxpz_gvar(gv_game_map), rb_intern("map_id"), 0); break;
		case 1: value = rb_funcall(rb_funcall(party, rb_intern("members"), 0), rb_intern("size"), 0); break;
		case 2: value = rb_funcall(party, rb_intern("gold"), 0); break;
		case 3: value = rb_funcall(party, rb_intern("steps"), 0); break;
		case 4: {
			VALUE g = rb_const_get(rb_cObject, rb_intern("Graphics"));
			value = rb_funcall(rb_funcall(g, rb_intern("frame_count"), 0), '/', 1, rb_funcall(g, rb_intern("frame_rate"), 0));
			break;
		}
		case 5: {
			VALUE g = rb_const_get(rb_cObject, rb_intern("Graphics"));
			value = rb_funcall(rb_funcall(sys, rb_intern("timer"), 0), '/', 1, rb_funcall(g, rb_intern("frame_rate"), 0));
			break;
		}
		case 6: value = rb_funcall(sys, rb_intern("save_count"), 0); break;
		default: value = INT2FIX(0); break;
		}
		break;
	}
	default: return Qundef;
	}
	if (!FIXNUM_P(value))
		return Qundef;
	long long v = FIX2LONG(value);
	bool changed = false;
	for (long i = FIX2LONG(a); i <= FIX2LONG(b); i++) {
		long long cur = FIX2LONG(VARIABLE(LONG2FIX(i))), r = cur;
		switch (FIX2LONG(op)) {
		case 0: r = v; break;
		case 1: r = cur + v; break;
		case 2: r = cur - v; break;
		case 3: r = cur * v; break;
		case 4: if (v != 0) r = floordiv(cur, v); break;
		case 5: if (v != 0) r = floormod(cur, v); break;
		}
		if (r > 99999999) r = 99999999;
		if (r < -99999999) r = -99999999;
		if (r != cur && variable_checked(i))
			changed = true;
		gd_set(gv, variables_class, LONG2FIX(i), LONG2FIX((long) r));
	}
	if (changed) /* (see interp_switches; only variables a page checks) */
		rb_funcall(mkxpz_gvar(gv_game_map), rb_intern("need_refresh="), 1, Qtrue);
	return Qtrue;
}

static VALUE fast_install_gamedata(VALUE self, VALUE sw, VALUE var, VALUE c121, VALUE c122)
{
	(void) self;
	if (RTEST(sw)) { switches_class = sw; rb_gc_register_mark_object(sw); }
	if (RTEST(var)) { variables_class = var; rb_gc_register_mark_object(var); }
	cmd121_native = RTEST(c121) && RTEST(sw);
	cmd122_native = RTEST(c122) && RTEST(var);
	return Qtrue;
}

/* (the standard command_skip: past the lines indented deeper; nil) */
static VALUE interp_skip(VALUE self, VALUE list, long indent)
{
	VALUE iv = IV(self, iv_i_index);
	if (!FIXNUM_P(iv))
		return rb_funcall(self, rb_intern("command_skip"), 0);
	long i = FIX2LONG(iv), n = RARRAY_LEN(list);
	for (;;) {
		if (i + 1 >= n)
			break;
		VALUE c = RARRAY_AREF(list, i + 1), ci = RB_SPECIAL_CONST_P(c) ? Qnil : IV(c, iv_c_indent);
		if (!FIXNUM_P(ci))
			return rb_funcall(self, rb_intern("command_skip"), 0);
		if (FIX2LONG(ci) <= indent)
			break;
		i++;
	}
	IVSET(self, iv_i_index, LONG2FIX(i));
	return Qnil;
}

/* the conditional branch for switches (0), variables (1), self switches
 * (2); Qundef: another kind (the game's command_111) */
static VALUE interp_condition(VALUE self, VALUE p)
{
	if (!RB_TYPE_P(p, T_ARRAY) || RARRAY_LEN(p) < 3)
		return Qundef;
	VALUE kind = RARRAY_AREF(p, 0);
	if (kind == INT2FIX(0)) {
		VALUE v = SWITCH(RARRAY_AREF(p, 1));
		return rb_equal(v, RARRAY_AREF(p, 2) == INT2FIX(0) ? Qtrue : Qfalse) ? Qtrue : Qfalse;
	}
	if (kind == INT2FIX(1) && RARRAY_LEN(p) >= 5) {
		VALUE a = VARIABLE(RARRAY_AREF(p, 1));
		VALUE b = RARRAY_AREF(p, 2) == INT2FIX(0) ? RARRAY_AREF(p, 3) : VARIABLE(RARRAY_AREF(p, 3));
		VALUE op = RARRAY_AREF(p, 4);
		if (FIXNUM_P(a) && FIXNUM_P(b) && FIXNUM_P(op)) {
			long x = FIX2LONG(a), y = FIX2LONG(b);
			switch (FIX2LONG(op)) {
			case 0: return x == y ? Qtrue : Qfalse;
			case 1: return x >= y ? Qtrue : Qfalse;
			case 2: return x <= y ? Qtrue : Qfalse;
			case 3: return x > y ? Qtrue : Qfalse;
			case 4: return x < y ? Qtrue : Qfalse;
			case 5: return x != y ? Qtrue : Qfalse;
			default: return Qfalse;
			}
		}
		return Qundef;
	}
	if (kind == INT2FIX(2)) {
		VALUE oe = IV(self, iv_i_original_event_id);
		if (!FIXNUM_P(oe))
			return Qundef;
		if (FIX2LONG(oe) <= 0)
			return Qfalse;
		VALUE key = rb_ary_new_from_args(3, IV(self, iv_i_map_id), oe, RARRAY_AREF(p, 1));
		VALUE v = rb_funcall(mkxpz_gvar(gv_game_self_switches), id_aref, 1, key);
		return (RARRAY_AREF(p, 2) == INT2FIX(0)) == (v == Qtrue) ? Qtrue : Qfalse;
	}
	return Qundef;
}

/* the standard execute_command; its result (false: stop for this frame) */
static VALUE interp_execute(VALUE self)
{
	VALUE list = IV(self, iv_i_list), iv = IV(self, iv_i_index);
	if (!RB_TYPE_P(list, T_ARRAY) || !FIXNUM_P(iv))
		return rb_funcall(self, rb_intern("execute_command"), 0);
	long index = FIX2LONG(iv), n = RARRAY_LEN(list);
	if (index >= n - 1) {
		/* (the standard command_end: @list nil; the main interpreter also
		 * unlocks its event: that in Ruby) */
		if (interp_setup_native && !RTEST(IV(self, iv_i_main)))
			IVSET(self, iv_i_list, Qnil);
		else
			rb_funcall(self, id_command_end, 0);
		return Qtrue;
	}
	VALUE c = RARRAY_AREF(list, index);
	if (RB_SPECIAL_CONST_P(c))
		return rb_funcall(self, rb_intern("execute_command"), 0);
	VALUE code = IV(c, iv_c_code), indent = IV(c, iv_c_indent), params = IV(c, iv_c_parameters);
	IVSET(self, iv_i_params, params);
	IVSET(self, iv_i_indent, indent);
	if (!FIXNUM_P(code) || !FIXNUM_P(indent))
		return Qtrue; /* (the standard case: no method for it) */
	long k = FIX2LONG(code);
	if (k >= 0 && k < 1000)
		interp_counts[k]++;
	if (k == 111) {
		VALUE r = interp_condition(self, params);
		if (r == Qundef)
			return rb_funcall(self, id_command_111, 0);
		VALUE br = IV(self, iv_i_branch);
		if (!RB_TYPE_P(br, T_HASH))
			return rb_funcall(self, id_command_111, 0);
		if (r == Qtrue) {
			rb_hash_delete(br, indent); /* (stored and deleted again) */
			return Qtrue;
		}
		rb_hash_aset(br, indent, Qfalse);
		return interp_skip(self, list, FIX2LONG(indent));
	}
	if (k == 411) {
		VALUE br = IV(self, iv_i_branch);
		if (!RB_TYPE_P(br, T_HASH))
			return rb_funcall(self, rb_intern("command_411"), 0);
		if (rb_hash_lookup2(br, indent, Qundef) == Qfalse) {
			rb_hash_delete(br, indent);
			return Qtrue;
		}
		return interp_skip(self, list, FIX2LONG(indent));
	}
	if (k == 121 || k == 122) {
		VALUE r = k == 121 ? interp_switches(params) : interp_variables(self, params);
		if (r != Qundef)
			return r;
	}
	if (k < 0 || k >= 1000 || !command_ids[k])
		return Qtrue;
	return rb_funcall(self, command_ids[k], 0);
}

static VALUE fast_interp_update(VALUE self)
{
	VALUE gm = mkxpz_gvar(gv_game_map);
	if (RB_SPECIAL_CONST_P(gm) || CLASS_OF(gm) != interp_map_class)
		return rb_funcall(self, id_slow_interp_update, 0);
	for (;;) {
		if (!rb_equal(IV(gm, iv_gm_map_id), IV(self, iv_i_map_id)))
			IVSET(self, iv_i_event_id, INT2FIX(0));
		VALUE child = IV(self, iv_i_child);
		if (!NIL_P(child)) {
			rb_funcall(child, id_update_i, 0);
			if (RTEST(rb_funcall(child, rb_intern("running?"), 0)))
				return Qnil;
			IVSET(self, iv_i_child, Qnil);
		}
		if (RTEST(IV(self, iv_i_message_waiting)))
			return Qnil;
		VALUE mc = IV(self, iv_i_moving_character);
		if (!NIL_P(mc)) {
			if (RTEST(rb_funcall(mc, id_move_route_forcing, 0)))
				return Qnil;
			IVSET(self, iv_i_moving_character, Qnil);
		}
		VALUE wc = IV(self, iv_i_wait_count);
		if (FIXNUM_P(wc) && FIX2LONG(wc) > 0) {
			IVSET(self, iv_i_wait_count, LONG2FIX(FIX2LONG(wc) - 1));
			return Qnil;
		} else if (!FIXNUM_P(wc) && RTEST(rb_funcall(wc, '>', 1, INT2FIX(0)))) {
			IVSET(self, iv_i_wait_count, rb_funcall(wc, '-', 1, INT2FIX(1)));
			return Qnil;
		}
		/* (standard attribute readers: their variables read directly) */
		VALUE tr = mkxpz_gvar(gv_game_troop), tp = mkxpz_gvar(gv_game_temp);
		if (!NIL_P(troop_class && !RB_SPECIAL_CONST_P(tr) && CLASS_OF(tr) == troop_class
		               ? IV(tr, iv_forcing_battler) : rb_funcall(tr, id_forcing_battler, 0)))
			return Qnil;
		if (!NIL_P(temp_class && !RB_SPECIAL_CONST_P(tp) && CLASS_OF(tp) == temp_class
		               ? IV(tp, iv_next_scene) : rb_funcall(tp, id_next_scene, 0)))
			return Qnil;
		if (NIL_P(IV(self, iv_i_list))) {
			if (RTEST(IV(self, iv_i_main)))
				rb_funcall(self, id_setup_starting, 0);
			if (NIL_P(IV(self, iv_i_list)))
				return Qnil;
		}
		if (interp_execute(self) == Qfalse)
			return Qnil;
		VALUE i = IV(self, iv_i_index);
		IVSET(self, iv_i_index, FIXNUM_P(i) ? LONG2FIX(FIX2LONG(i) + 1) : rb_funcall(i, '+', 1, INT2FIX(1)));
	}
}

/* the standard setup (and clear) for an event's interpreter (not the main
 * one: its cancel_menu_call does something); the branch hash emptied, not
 * made anew (a parallel event restarts every frame) */
static ID iv_ev_list, iv_ev_event, iv_rpg_id;

static void interp_setup(VALUE it, VALUE list, VALUE event_id)
{
	VALUE br = IV(it, iv_i_branch);
	if (RB_TYPE_P(br, T_HASH) && !RB_OBJ_FROZEN(br))
		rb_hash_clear(br);
	else
		IVSET(it, iv_i_branch, rb_hash_new());
	IVSET(it, iv_i_message_waiting, Qfalse);
	IVSET(it, iv_i_moving_character, Qnil);
	IVSET(it, iv_i_wait_count, INT2FIX(0));
	IVSET(it, iv_i_child, Qnil);
	IVSET(it, iv_i_map_id, IV(mkxpz_gvar(gv_game_map), iv_gm_map_id));
	IVSET(it, iv_i_original_event_id, event_id);
	IVSET(it, iv_i_event_id, event_id);
	IVSET(it, iv_i_list, list);
	IVSET(it, iv_i_index, INT2FIX(0));
}

/* Game_Event#mkxpz_update_interpreter (boot.rb's, for a parallel event):
 * set up again unless running, then the interpreter's update */
static VALUE fast_event_interpreter(VALUE self)
{
	VALUE it = IV(self, iv_interp_of_event);
	VALUE gm = mkxpz_gvar(gv_game_map);
	if (RB_SPECIAL_CONST_P(it) || CLASS_OF(it) != interp_class || RTEST(IV(it, iv_i_main)) ||
	    RB_SPECIAL_CONST_P(gm) || CLASS_OF(gm) != interp_map_class)
		return rb_funcall(self, rb_intern("mkxpz_slow_update_interpreter"), 0);
	if (NIL_P(IV(it, iv_i_list))) {
		VALUE ev = IV(self, iv_ev_event);
		if (RB_SPECIAL_CONST_P(ev))
			return rb_funcall(self, rb_intern("mkxpz_slow_update_interpreter"), 0);
		interp_setup(it, IV(self, iv_ev_list), IV(ev, iv_rpg_id));
	}
	return fast_interp_update(it);
}

static VALUE fast_install_event_interp(VALUE self, VALUE event_class)
{
	(void) self;
	interp_setup_native = true;
	rb_define_method(event_class, "mkxpz_update_interpreter", fast_event_interpreter, 0);
	return Qtrue;
}

static VALUE fast_interp_attrs(VALUE self, VALUE troop, VALUE temp)
{
	(void) self;
	if (RTEST(troop)) { troop_class = troop; rb_gc_register_mark_object(troop); }
	if (RTEST(temp)) { temp_class = temp; rb_gc_register_mark_object(temp); }
	return Qtrue;
}

/* --- small standard VX methods called very often (each only when the
 * standard one; anything unusual: the game's, kept as mkxpz_slow_*) */
static ID iv_ch_real_x, iv_ch_real_y, iv_ch_x, iv_ch_y, iv_ch_jump_count, iv_ch_direction, iv_ev_starting,
	iv_ev_trigger, iv_gm_interpreter, gv_game_player, id_lock, id_running_q;
static bool chr_attrs_native; /* (x, y, direction: the standard readers) */

static VALUE c_moving(VALUE self)
{
	VALUE rx = IV(self, iv_ch_real_x), ry = IV(self, iv_ch_real_y), x = IV(self, iv_ch_x), y = IV(self, iv_ch_y);
	if (!FIXNUM_P(rx) || !FIXNUM_P(ry) || !FIXNUM_P(x) || !FIXNUM_P(y))
		return rb_funcall(self, rb_intern("mkxpz_slow_moving"), 0);
	return FIX2LONG(rx) != FIX2LONG(x) * 256 || FIX2LONG(ry) != FIX2LONG(y) * 256 ? Qtrue : Qfalse;
}

static VALUE c_jumping(VALUE self)
{
	VALUE jc = IV(self, iv_ch_jump_count);
	if (!FIXNUM_P(jc))
		return rb_funcall(self, rb_intern("mkxpz_slow_jumping"), 0);
	return FIX2LONG(jc) > 0 ? Qtrue : Qfalse;
}

/* Game_Interpreter#get_character: -1 the player, 0 this event, else that
 * event of the map (nil without events) */
static VALUE c_get_character(VALUE self, VALUE param)
{
	VALUE gm = mkxpz_gvar(gv_game_map);
	if (!FIXNUM_P(param) || RB_SPECIAL_CONST_P(gm) || CLASS_OF(gm) != interp_map_class)
		return rb_funcall(self, rb_intern("mkxpz_slow_get_character"), 1, param);
	if (param == INT2FIX(-1))
		return mkxpz_gvar(gv_game_player);
	VALUE evs = IV(gm, iv_events);
	if (NIL_P(evs))
		return Qnil;
	if (!RB_TYPE_P(evs, T_HASH))
		return rb_funcall(self, rb_intern("mkxpz_slow_get_character"), 1, param);
	return rb_hash_aref(evs, param == INT2FIX(0) ? IV(self, iv_i_event_id) : param);
}

/* Game_Event#start */
static VALUE c_event_start(VALUE self)
{
	VALUE list = IV(self, iv_ev_list), tr = IV(self, iv_ev_trigger), gm = mkxpz_gvar(gv_game_map);
	if (!RB_TYPE_P(list, T_ARRAY) || !FIXNUM_P(tr) || RB_SPECIAL_CONST_P(gm) || CLASS_OF(gm) != interp_map_class)
		return rb_funcall(self, rb_intern("mkxpz_slow_start"), 0);
	if (RARRAY_LEN(list) <= 1)
		return Qnil;
	IVSET(self, iv_ev_starting, Qtrue);
	if (FIX2LONG(tr) < 3)
		rb_funcall(self, id_lock, 0);
	VALUE it = IV(gm, iv_gm_interpreter);
	bool running = !RB_SPECIAL_CONST_P(it) && CLASS_OF(it) == interp_class ? !NIL_P(IV(it, iv_i_list))
	                                                                       : RTEST(rb_funcall(it, id_running_q, 0));
	if (!running)
		rb_funcall(it, id_setup_starting, 0);
	return Qnil;
}

static VALUE fast_install_small_vx(VALUE self, VALUE chr, VALUE interp, VALUE event, VALUE attrs)
{
	(void) self;
	if (RTEST(chr)) {
		rb_define_method(chr, "moving?", c_moving, 0);
		rb_define_method(chr, "jumping?", c_jumping, 0);
	}
	if (RTEST(interp))
		rb_define_method(interp, "get_character", c_get_character, 1);
	if (RTEST(event))
		rb_define_method(event, "start", c_event_start, 0);
	chr_attrs_native = RTEST(attrs);
	return Qtrue;
}

/* (tests: the commands the native interpreter ran, by code, since the last
 * call) */
static VALUE interp_stats(VALUE self)
{
	(void) self;
	VALUE h = rb_hash_new();
	for (int i = 0; i < 1000; i++)
		if (interp_counts[i])
			rb_hash_aset(h, INT2FIX(i), UINT2NUM(interp_counts[i]));
	memset(interp_counts, 0, sizeof interp_counts);
	return h;
}

static VALUE fast_install_interp(VALUE self, VALUE klass, VALUE map_class)
{
	(void) self;
	interp_class = klass;
	interp_map_class = map_class;
	rb_gc_register_mark_object(klass);
	rb_gc_register_mark_object(map_class);
	for (size_t i = 0; i < sizeof command_codes / sizeof *command_codes; i++) {
		char name[16];
		snprintf(name, sizeof name, "command_%d", command_codes[i]);
		command_ids[command_codes[i]] = rb_intern(name);
	}
	rb_define_method(klass, "update", fast_interp_update, 0);
	return Qtrue;
}

/* Game_Picture#update (VX, VX Ace standard): nothing to do while it doesn't
 * move, change its tone or turn (nearly always); else the game's update */
static ID iv_pic_duration, iv_pic_tone_duration, iv_pic_rotate_speed, id_slow_picture_update;

static VALUE fast_picture_update(VALUE self)
{
	VALUE r = IV(self, iv_pic_rotate_speed);
	if (IV(self, iv_pic_duration) == INT2FIX(0) && IV(self, iv_pic_tone_duration) == INT2FIX(0) &&
	    (r == INT2FIX(0) || (RB_FLOAT_TYPE_P(r) && RFLOAT_VALUE(r) == 0.0)))
		return Qnil;
	return rb_funcall(self, id_slow_picture_update, 0);
}

static VALUE fast_install_picture(VALUE self, VALUE klass)
{
	(void) self;
	rb_define_method(klass, "update", fast_picture_update, 0);
	return Qtrue;
}

static VALUE fast_install_vx_map_loops(VALUE self, VALUE map_class, VALUE interp_class, VALUE temp_class,
                                       VALUE event_class, VALUE kind)
{
	(void) self;
	event_update_kind = NUM2INT(kind);
	event_update_class = event_class;
	rb_gc_register_mark_object(event_class);
	if (RTEST(map_class))
		rb_define_method(map_class, "update_events", fast_update_events, 0);
	if (RTEST(interp_class)) {
		starting_map_class = rb_obj_class(mkxpz_gvar(gv_game_map)) == rb_cNilClass ? map_class
		                                                                         : CLASS_OF(mkxpz_gvar(gv_game_map));
		starting_temp_class = temp_class;
		starting_event_class = event_class;
		rb_gc_register_mark_object(temp_class);
		rb_define_method(interp_class, "setup_starting_event", fast_setup_starting_event, 0);
	}
	return Qtrue;
}

static VALUE fast_install_antilag_loops(VALUE self, VALUE event_class, VALUE spriteset_class)
{
	(void) self;
	if (RTEST(event_class))
		rb_define_method(event_class, "update", fast_antilag_update, 0);
	if (RTEST(spriteset_class))
		rb_define_method(spriteset_class, "update_characters", fast_update_characters, 0);
	return Qtrue;
}

static VALUE fast_install_antilag(VALUE self, VALUE event_class, VALUE map_class)
{
	(void) self;
	antilag_map_class = map_class;
	rb_gc_register_mark_object(map_class);
	rb_define_method(event_class, "on_screen", fast_on_screen, 0);
	return Qtrue;
}

void init_events(void)
{
#define I(v, s) v = rb_intern(s)
	I(id_fast_ok, "mkxpz_fast_ok?"); I(id_slow_refresh, "mkxpz_slow_refresh");
	I(id_setup_page, "setup_page"); I(id_conditions_met, "conditions_met?"); I(id_lt, "<");
	I(gv_switches, "$game_switches"); I(gv_variables, "$game_variables"); I(gv_self_switches, "$game_self_switches");
	I(iv_erased, "@erased"); I(iv_page, "@page"); I(iv_event, "@event"); I(iv_pages, "@pages"); I(iv_id, "@id");
	I(iv_map_id, "@map_id"); I(iv_data, "@data"); I(iv_condition, "@condition");
	I(iv_switch1_valid, "@switch1_valid"); I(iv_switch1_id, "@switch1_id");
	I(iv_switch2_valid, "@switch2_valid"); I(iv_switch2_id, "@switch2_id");
	I(iv_variable_valid, "@variable_valid"); I(iv_variable_id, "@variable_id"); I(iv_variable_value, "@variable_value");
	I(iv_self_switch_valid, "@self_switch_valid"); I(iv_self_switch_ch, "@self_switch_ch");
	I(iv_item_valid, "@item_valid"); I(iv_actor_valid, "@actor_valid");
	rb_define_global_function("mkxpz_fast_install_events_vx", fast_install_events_vx, 1);
	rb_define_global_function("mkxpz_fast_install_events_xp", fast_install_events_xp, 1);
	I(id_clear_starting, "clear_starting"); I(id_setup_ev, "setup"); I(id_check_auto, "check_event_trigger_auto");
	rb_define_global_function("mkxpz_fast_install_events", fast_install_events, 1);
	I(id_slow_on_screen, "mkxpz_slow_on_screen"); I(iv_width, "@width"); I(iv_height, "@height");
	I(iv_real_x, "@real_x"); I(iv_real_y, "@real_y"); I(iv_xov, "@x_offscreen_value");
	I(iv_yov, "@y_offscreen_value"); I(iv_xos, "@x_offscreen_squares"); I(iv_yos, "@y_offscreen_squares");
	I(iv_display_x, "@display_x"); I(iv_display_y, "@display_y"); I(gv_game_map, "$game_map");
	rb_define_global_function("mkxpz_fast_install_antilag", fast_install_antilag, 2);
	I(id_antilag_ok, "mkxpz_antilag_ok?"); I(id_slow_antilag_update, "mkxpz_slow_antilag_update");
	I(id_slow_update_characters, "mkxpz_slow_update_characters"); I(id_on_screen, "on_screen");
	I(id_update_q, "update?"); I(id_pre_antilag_update, "pre_antilag_update"); I(id_update, "update");
	I(id_on_old_set, "on_old="); I(iv_ignore_update, "@ignore_update"); I(iv_allow_screen_ignore, "@allow_screen_ignore");
	I(iv_force_update, "@force_update"); I(iv_move_route_forcing, "@move_route_forcing");
	I(iv_character_sprites, "@character_sprites"); I(iv_character, "@character"); I(iv_on_old, "@on_old");
	I(iv_on_new, "@on_new");
	rb_define_global_function("mkxpz_fast_install_antilag_loops", fast_install_antilag_loops, 2);
	I(id_slow_update_events, "mkxpz_slow_update_events"); I(iv_events, "@events"); I(iv_common_events, "@common_events");
	I(id_events_direct_ok, "mkxpz_events_direct_ok?"); I(id_slow_setup_starting, "mkxpz_slow_setup_starting_event");
	I(id_setup_starting_rest, "mkxpz_setup_starting_rest"); I(id_start_event, "mkxpz_start_event");
	I(iv_need_refresh, "@need_refresh"); I(iv_starting, "@starting"); I(gv_game_temp, "$game_temp");
	I(iv_common_event_id, "@common_event_id"); I(id_refresh, "refresh");
	rb_define_global_function("mkxpz_fast_install_vx_map_loops", fast_install_vx_map_loops, 5);
	rb_define_global_function("mkxpz_fast_install_vx_map_more", fast_install_vx_map_more, 3);
	rb_define_global_function("mkxpz_fast_vx_autorun", fast_vx_autorun, 1);
	rb_define_global_function("mkxpz_fast_install_picture", fast_install_picture, 1);
	rb_define_global_function("mkxpz_fast_install_interp", fast_install_interp, 2);
	rb_define_global_function("mkxpz_interp_stats", interp_stats, 0);
	rb_define_global_function("mkxpz_fast_install_small_vx", fast_install_small_vx, 4);
	I(iv_ch_real_x, "@real_x"); I(iv_ch_real_y, "@real_y"); I(iv_ch_x, "@x"); I(iv_ch_y, "@y");
	I(iv_ch_jump_count, "@jump_count"); I(iv_ch_direction, "@direction"); I(iv_ev_starting, "@starting");
	I(iv_ev_trigger, "@trigger"); I(iv_gm_interpreter, "@interpreter"); I(gv_game_player, "$game_player");
	I(id_lock, "lock"); I(id_running_q, "running?");
	rb_define_global_function("mkxpz_fast_install_ace_gamedata", fast_install_ace_gamedata, 3);
	I(id_on_change, "on_change"); I(id_slow_aset, "mkxpz_slow_aset");
	rb_define_global_function("mkxpz_fast_interp_attrs", fast_interp_attrs, 2);
	I(iv_forcing_battler, "@forcing_battler"); I(iv_next_scene, "@next_scene");
	I(iv_cond_pages, "@pages"); I(iv_cond_condition, "@condition"); I(iv_cond_valid, "@variable_valid");
	I(iv_cond_id, "@variable_id"); I(iv_ev_rpg, "@event");
	rb_define_global_function("mkxpz_fast_install_event_interp", fast_install_event_interp, 1);
	rb_define_global_function("mkxpz_fast_install_gamedata", fast_install_gamedata, 4);
	I(iv_gd_data, "@data"); I(id_aset, "[]=");
	I(iv_interp_of_event, "@interpreter"); I(iv_ev_list, "@list"); I(iv_ev_event, "@event"); I(iv_rpg_id, "@id");
	I(iv_i_map_id, "@map_id"); I(iv_i_event_id, "@event_id"); I(iv_i_child, "@child_interpreter");
	I(iv_i_message_waiting, "@message_waiting"); I(iv_i_moving_character, "@moving_character");
	I(iv_i_wait_count, "@wait_count"); I(iv_i_list, "@list"); I(iv_i_main, "@main"); I(iv_i_index, "@index");
	I(iv_i_params, "@params"); I(iv_i_indent, "@indent"); I(iv_i_branch, "@branch");
	I(iv_i_original_event_id, "@original_event_id"); I(iv_c_code, "@code"); I(iv_c_indent, "@indent");
	I(iv_c_parameters, "@parameters"); I(iv_gm_map_id, "@map_id"); I(gv_game_troop, "$game_troop");
	I(gv_game_variables, "$game_variables"); I(gv_game_self_switches, "$game_self_switches");
	I(id_forcing_battler, "forcing_battler"); I(id_next_scene, "next_scene");
	I(id_move_route_forcing, "move_route_forcing"); I(id_update_i, "update");
	I(id_setup_starting, "setup_starting_event"); I(id_command_end, "command_end");
	I(id_command_111, "command_111"); I(id_slow_interp_update, "mkxpz_slow_interp_update");
	I(gv_data_common_events, "$data_common_events"); I(gv_game_switches, "$game_switches");
	I(iv_ce_trigger, "@trigger"); I(iv_ce_switch_id, "@switch_id"); I(iv_ce_list, "@list");
	I(id_aref, "[]"); I(id_setup, "setup");
	I(iv_pic_duration, "@duration"); I(iv_pic_tone_duration, "@tone_duration");
	I(iv_pic_rotate_speed, "@rotate_speed"); I(id_slow_picture_update, "mkxpz_slow_picture_update");
	I(iv_interpreter, "@interpreter"); I(id_slow_events_xy, "mkxpz_slow_events_xy"); I(id_pos_q, "pos?");
	I(iv_x, "@x"); I(iv_y, "@y");
#undef I
}
