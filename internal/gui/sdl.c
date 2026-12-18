// C helpers for ng's SDL3 window. Kept in C because SDL_Event is a union
// and several SDL macros are not usable from cgo directly.
#include <string.h>
#include "sdl.h"



#ifdef __APPLE__
// num_lock_on keeps the keypad typing digits, as it always does on macOS.
// SDL starts with NumLock off there, which hide_numpad (see ng_init) turns
// into Home, End and the arrows.
static void num_lock_on(void) {
	SDL_SetModState(SDL_GetModState() | SDL_KMOD_NUM);
}
#endif

void ng_flatten(const SDL_Event *e, ng_event *o) {
	memset(o, 0, sizeof(*o));
	o->type = e->type;
	Uint64 now = SDL_GetTicksNS();
	o->age_ns = now > e->common.timestamp ? now - e->common.timestamp : 0;
	o->timestamp = e->common.timestamp;
	switch (e->type) {
	case SDL_EVENT_KEY_DOWN:
	case SDL_EVENT_KEY_UP:
#ifdef __APPLE__
		if (e->key.scancode == SDL_SCANCODE_NUMLOCKCLEAR)
			num_lock_on(); // SDL toggles NumLock at the keypad's Clear key
#endif
		o->key = e->key.key;
		o->mod = e->key.mod;
		// e->key.key does not include Shift (Shift+; is ';'). Ask the
		// keyboard layout what the key types with the modifiers that
		// change characters.
		o->typed = SDL_GetKeyFromScancode(e->key.scancode,
			e->key.mod & (SDL_KMOD_SHIFT | SDL_KMOD_CAPS | SDL_KMOD_MODE), false);
		// SDL_GetKeyFromScancode ignores hide_numpad (see ng_init), but
		// the event's key does not.
		if (o->typed & SDLK_SCANCODE_MASK)
			o->typed = o->key;
		o->repeat = e->key.repeat;
		o->keyboard = e->key.which;
		o->scancode = (int)e->key.scancode;
		break;
	case SDL_EVENT_TEXT_EDITING:
		o->edit_start = e->edit.start;
		o->edit_length = e->edit.length;
		break;
	case SDL_EVENT_MOUSE_BUTTON_DOWN:
	case SDL_EVENT_MOUSE_BUTTON_UP:
		o->x = e->button.x;
		o->y = e->button.y;
		o->button = e->button.button;
		break;
	case SDL_EVENT_MOUSE_MOTION:
		o->x = e->motion.x;
		o->y = e->motion.y;
		o->state = e->motion.state;
		break;
	case SDL_EVENT_MOUSE_WHEEL:
		o->x = e->wheel.mouse_x;
		o->y = e->wheel.mouse_y;
		// Fractions of a step from a touchpad or a high-resolution
		// wheel. Not integer_x/y: they are new in SDL 3.2.12, newer
		// than the SDL of Debian 13.
		o->wheel_x = e->wheel.x;
		o->wheel_y = e->wheel.y;
#ifndef __APPLE__
		// On macOS the deltas already follow the "Natural scrolling"
		// setting, and FLIPPED only reports that it is on: undoing it
		// would scroll against the user's choice.
		if (e->wheel.direction == SDL_MOUSEWHEEL_FLIPPED) {
			o->wheel_x = -o->wheel_x;
			o->wheel_y = -o->wheel_y;
		}
#endif
		break;
	}
}

// Drop events carry a file name that may be longer than ng_event.text.
char *ng_drop_data(const SDL_Event *e) {
	return e->drop.data ? SDL_strdup(e->drop.data) : NULL;
}

// Text of a text input (committed) or text editing (preedit) event, of
// any length (an input method may commit a whole sentence).
char *ng_event_text(const SDL_Event *e) {
	const char *t = NULL;
	if (e->type == SDL_EVENT_TEXT_INPUT)
		t = e->text.text;
	else if (e->type == SDL_EVENT_TEXT_EDITING)
		t = e->edit.text;
	return t ? SDL_strdup(t) : NULL;
}

// Tells the input method where the text being composed is, in window
// coordinates, so that it puts its candidate window there. cursor is the
// offset of the text cursor from x.
bool ng_set_text_input_area(SDL_Window *w, int x, int y, int width, int height, int cursor) {
	SDL_Rect r = { x, y, width, height };
	return SDL_SetTextInputArea(w, &r, cursor);
}

static Uint32 ng_wake_type = 0;

// SDL's Wayland backend takes the Compose locale from the first of
// LC_ALL, LC_CTYPE and LANG that is set, even to the empty string, which
// POSIX treats as unset; xkbcommon then reports "couldn't find a Compose
// file for locale """ and dead keys and the Compose key do nothing. Drop
// the empty ones from SDL's copy of the environment (which SDL_getenv
// reads) so that the next one is used. Neovim's environment is not
// changed.
static void ng_drop_empty_locale(void) {
	static const char *const names[] = { "LC_ALL", "LC_CTYPE", "LANG" };
	SDL_Environment *env = SDL_GetEnvironment();
	if (!env)
		return;
	for (int i = 0; i < (int)SDL_arraysize(names); i++) {
		const char *v = SDL_GetEnvironmentVariable(env, names[i]);
		if (v && !*v)
			SDL_UnsetEnvironmentVariable(env, names[i]);
	}
}

bool ng_init(void) {
	ng_drop_empty_locale();
	// The identifier becomes the Wayland app_id and the X11 WM_CLASS.
	SDL_SetAppMetadata("ng", NULL, "ng");
	// Prefer Wayland, then X11. SDL may otherwise pick XWayland on
	// compositors without the FIFO protocols (a concern for games that
	// present with vsync, which ng does not), and XWayland made SDL's
	// startup about 100 ms slower in traces. A SDL_VIDEO_DRIVER
	// environment variable still takes precedence over this hint.
#ifdef __linux__
	SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "wayland,x11");
#endif
	// Use EGL on X11 too, not GLX. On an X server whose GLX offers no
	// visual for the window, SDL_CreateWindow failed with "Couldn't
	// find matching GLX visual"; Mesa's EGL draws on X11 without GLX at
	// all. It is also the path that ng takes on Wayland. A
	// SDL_VIDEO_FORCE_EGL=0 environment variable goes back to GLX.
	SDL_SetHint(SDL_HINT_VIDEO_FORCE_EGL, "1");
	// ng draws the preedit text itself, in the grid with its own CJK
	// rendering; the input method still draws its candidate window.
	SDL_SetHint(SDL_HINT_IME_IMPLEMENTED_UI, "composition");
	// Closing the window sends SDL_EVENT_WINDOW_CLOSE_REQUESTED, and SDL
	// by default adds SDL_EVENT_QUIT for the last window: ng sent
	// "confirm qall" twice, so the prompt showed twice and Cancel had to
	// be answered twice. SDL_EVENT_QUIT still comes for signals.
	SDL_SetHint(SDL_HINT_QUIT_ON_LAST_WINDOW_CLOSE, "0");
	// Report keypad keys as the digits and operators they type, or with
	// NumLock off as Home, End, the arrows and so on. SDL's default names
	// them SDLK_KP_*, which ng does not know: in Normal mode, where there
	// are no text events, they did nothing. The other two are SDL's
	// defaults.
	SDL_SetHint(SDL_HINT_KEYCODE_OPTIONS, "hide_numpad,french_numbers,latin_letters");
	if (!SDL_Init(SDL_INIT_VIDEO))
		return false;
#ifdef __APPLE__
	num_lock_on();
#endif
	ng_wake_type = SDL_RegisterEvents(1);
	return ng_wake_type != 0;
}

// ng_wake may be called from any thread.
void ng_wake(void) {
	SDL_Event e;
	SDL_zero(e);
	e.type = ng_wake_type;
	SDL_PushEvent(&e);
}

Uint32 ng_get_wake_type(void) { return ng_wake_type; }

int ng_wait(SDL_Event *e) { return SDL_WaitEvent(e) ? 1 : 0; }
int ng_poll(SDL_Event *e) { return SDL_PollEvent(e) ? 1 : 0; }
int ng_wait_timeout(SDL_Event *e, int ms) { return SDL_WaitEventTimeout(e, ms) ? 1 : 0; }

// ng_preload_gl loads the OpenGL library before the window exists. This
// runs eglInitialize (SDL_EGL_LoadLibrary), the Mesa driver start. The caller unloads it at exit.
bool ng_preload_gl(void) {
	return SDL_GL_LoadLibrary(NULL);
}

// ng_create_window creates the hidden OpenGL window. The attributes are
// read when the window picks its framebuffer configuration (EGL) and when
// the context is created: glr needs OpenGL 3.3 core, and ng draws in 2D,
// so the window needs no depth or stencil buffer.
SDL_Window *ng_create_window(const char *title, int w, int h) {
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
	SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
	SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);
	SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 0);
	return SDL_CreateWindow(title, w, h,
		SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_HIDDEN | SDL_WINDOW_OPENGL);
}

// ng_gl_context creates the window's OpenGL context and makes it current.
// Buffers are swapped without waiting for vertical sync, as SDL_Renderer
// did by default: ng presents only when something changed.
SDL_GLContext ng_gl_context(SDL_Window *w) {
	SDL_GLContext c = SDL_GL_CreateContext(w);
	if (!c)
		return NULL;
	if (!SDL_GL_MakeCurrent(w, c)) {
		SDL_GL_DestroyContext(c);
		return NULL;
	}
	SDL_GL_SetSwapInterval(0);
	return c;
}

// ng_gl_getproc returns SDL_GL_GetProcAddress, for glr.
void *ng_gl_getproc(void) {
	return (void *)SDL_GL_GetProcAddress;
}

float ng_pixel_density(SDL_Window *w) {
	float d = SDL_GetWindowPixelDensity(w);
	return d > 0 ? d : 1.0f;
}

// Returns the clipboard text (free with SDL_free), or NULL.
char *ng_clipboard_text(void) {
	if (!SDL_HasClipboardText())
		return NULL;
	return SDL_GetClipboardText();
}

// ng_set_icon sets the window icon from non-premultiplied RGBA pixels.
// SDL copies them.
bool ng_set_icon(SDL_Window *w, int width, int height, void *rgba) {
#ifdef __APPLE__
	return true; // SDL would replace the Dock icon of ng.app with this one
#endif
	SDL_Surface *s = SDL_CreateSurfaceFrom(width, height, SDL_PIXELFORMAT_RGBA32, rgba, width * 4);
	if (!s) {
		return false;
	}
	bool ok = SDL_SetWindowIcon(w, s);
	SDL_DestroySurface(s);
	return ok;
}

// ng_key_up_queued reports whether the release of the key with this
// scancode is already waiting in the event queue.
bool ng_key_up_queued(int scancode) {
	SDL_Event ev[64];
	int n = SDL_PeepEvents(ev, 64, SDL_PEEKEVENT, SDL_EVENT_KEY_UP, SDL_EVENT_KEY_UP);
	for (int i = 0; i < n; i++) {
		if ((int)ev[i].key.scancode == scancode)
			return true;
	}
	return false;
}
