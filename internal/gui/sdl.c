// C helpers for ng's SDL3 window. Kept in C because SDL_Event is a union
// and several SDL macros are not usable from cgo directly.
#include <string.h>
#include "sdl.h"



void ng_flatten(const SDL_Event *e, ng_event *o) {
	memset(o, 0, sizeof(*o));
	o->type = e->type;
	Uint64 now = SDL_GetTicksNS();
	o->age_ns = now > e->common.timestamp ? now - e->common.timestamp : 0;
	o->timestamp = e->common.timestamp;
	switch (e->type) {
	case SDL_EVENT_KEY_DOWN:
	case SDL_EVENT_KEY_UP:
		o->key = e->key.key;
		o->mod = e->key.mod;
		// e->key.key does not include Shift (Shift+; is ';'). Ask the
		// keyboard layout what the key types with the modifiers that
		// change characters.
		o->typed = SDL_GetKeyFromScancode(e->key.scancode,
			e->key.mod & (SDL_KMOD_SHIFT | SDL_KMOD_CAPS | SDL_KMOD_MODE), false);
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

bool ng_init(void) {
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
	// ng draws the preedit text itself, in the grid with its own CJK
	// rendering; the input method still draws its candidate window.
	SDL_SetHint(SDL_HINT_IME_IMPLEMENTED_UI, "composition");
	// Closing the window sends SDL_EVENT_WINDOW_CLOSE_REQUESTED, and SDL
	// by default adds SDL_EVENT_QUIT for the last window: ng sent
	// "confirm qall" twice, so the prompt showed twice and Cancel had to
	// be answered twice. SDL_EVENT_QUIT still comes for signals.
	SDL_SetHint(SDL_HINT_QUIT_ON_LAST_WINDOW_CLOSE, "0");
	if (!SDL_Init(SDL_INIT_VIDEO))
		return false;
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

SDL_Window *ng_create_window(const char *title, int w, int h) {
	return SDL_CreateWindow(title, w, h,
		SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_HIDDEN);
}

void ng_fill(SDL_Renderer *r, int x, int y, int w, int h, Uint32 rgb) {
	SDL_SetRenderDrawColor(r, (rgb >> 16) & 0xff, (rgb >> 8) & 0xff, rgb & 0xff, 0xff);
	SDL_FRect rect = { (float)x, (float)y, (float)w, (float)h };
	SDL_RenderFillRect(r, &rect);
}

SDL_Texture *ng_create_texture(SDL_Renderer *r, int access, int w, int h) {
	SDL_Texture *t = SDL_CreateTexture(r, SDL_PIXELFORMAT_RGBA32, access, w, h);
	if (t) {
		SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
		SDL_SetTextureScaleMode(t, SDL_SCALEMODE_NEAREST);
	}
	return t;
}

bool ng_update(SDL_Texture *t, int x, int y, int w, int h, const void *pix, int pitch) {
	SDL_Rect rect = { x, y, w, h };
	return SDL_UpdateTexture(t, &rect, pix, pitch);
}

bool ng_blit(SDL_Renderer *r, SDL_Texture *t, int w, int h) {
	SDL_FRect rect = { 0, 0, (float)w, (float)h };
	SDL_SetTextureBlendMode(t, SDL_BLENDMODE_NONE);
	bool ok = SDL_RenderTexture(r, t, &rect, &rect);
	SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
	return ok;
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

// ng_image_texture makes a texture from non-premultiplied RGBA pixels, for
// an image placed with vim.ui.img. SDL copies the pixels.
SDL_Texture *ng_image_texture(SDL_Renderer *r, int w, int h, const void *rgba) {
	SDL_Texture *t = SDL_CreateTexture(r, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, w, h);
	if (!t)
		return NULL;
	SDL_UpdateTexture(t, NULL, rgba, w * 4);
	SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
	SDL_SetTextureScaleMode(t, SDL_SCALEMODE_LINEAR);
	return t;
}

// ng_draw_image draws the source rectangle of t scaled into the destination.
bool ng_draw_image(SDL_Renderer *r, SDL_Texture *t, int sx, int sy, int sw, int sh,
                   int dx, int dy, int dw, int dh) {
	SDL_FRect src = { (float)sx, (float)sy, (float)sw, (float)sh };
	SDL_FRect dst = { (float)dx, (float)dy, (float)dw, (float)dh };
	return SDL_RenderTexture(r, t, &src, &dst);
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
