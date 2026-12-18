package gui

/*
#include <stdlib.h>
#include "sdl.h"
*/
import "C"

import (
	"fmt"
	"time"
	"unicode/utf8"
	"unsafe"

	"github.com/Shougo/ng/internal/input"
	"github.com/Shougo/ng/internal/paint"
)

// handle processes one SDL event and reports whether the window needs to
// be presented again.
func (a *App) handle(e event) bool {
	if e.typ == C.SDL_EVENT_DROP_FILE && !a.attached {
		a.pendingDrops = append(a.pendingDrops, e)
		return false
	}
	if a.nv == nil {
		return false // not connected yet; the window is still hidden
	}
	switch e.typ {
	case C.SDL_EVENT_QUIT, C.SDL_EVENT_WINDOW_CLOSE_REQUESTED:
		// Let Neovim decide: it asks about unsaved buffers, and ng exits
		// when the connection closes.
		a.nv.Command("confirm qall")
	case C.SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED, C.SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED,
		C.SDL_EVENT_WINDOW_EXPOSED:
		a.windowChanged(e)
		return true
	case C.SDL_EVENT_WINDOW_FOCUS_GAINED, C.SDL_EVENT_WINDOW_FOCUS_LOST:
		a.focused = e.typ == C.SDL_EVENT_WINDOW_FOCUS_GAINED
		if !a.focused {
			a.preedit = paint.Preedit{} // the input method resets on focus loss
		}
		if a.attached {
			a.nv.SetFocus(a.focused)
		}
		return true
	case C.SDL_EVENT_KEY_DOWN:
		a.keyEvent(e)
	case C.SDL_EVENT_KEY_UP:
		if a.trace != nil {
			a.tracef(time.Now(), "keyup   0x%x kbd=%d stamp=%.3f", e.key, e.kbd, e.stamp)
		}
	case C.SDL_EVENT_TEXT_EDITING:
		a.editing(e)
		return true
	case C.SDL_EVENT_TEXT_INPUT:
		return a.commit(e)
	case C.SDL_EVENT_MOUSE_BUTTON_DOWN, C.SDL_EVENT_MOUSE_BUTTON_UP,
		C.SDL_EVENT_MOUSE_MOTION, C.SDL_EVENT_MOUSE_WHEEL:
		a.showMouse()
		a.mouse(e)
	case C.SDL_EVENT_DROP_FILE:
		if e.drop != "" {
			a.nv.Notify("nvim_exec_lua", "vim.cmd.drop(vim.fn.fnameescape(...))", []any{e.drop})
		}
	}
	return false
}

// windowChanged handles a change of the window's size, scale or contents.
func (a *App) windowChanged(e event) {
	switch e.typ {
	case C.SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
		a.updatePixelSize(false)
		if a.trace != nil {
			a.tracef(time.Now(), "window  %dx%d px", a.pixW, a.pixH)
		}
		if a.reqW > 0 {
			// More size changes may follow: answer once they stop.
			a.settleAt = time.Now().Add(settleDelay)
		}
		a.paintDirty()
		a.refreshAfterResize()
	case C.SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
		if err := a.loadOptionFonts(); err == nil {
			a.updatePixelSize(false)
			a.paintDirty()
		}
	}
	// SDL_EVENT_WINDOW_EXPOSED: only present again.
}

// keyEvent handles a key press.
func (a *App) keyEvent(e event) {
	if e.repeat && bool(C.ng_key_up_queued(C.int(e.scan))) {
		// The key was already released. With Fcitx 5 under Wayland, SDL
		// sends, on release, the repeats it thinks are due since the
		// press, although it sent them while the key was held: the
		// cursor jumped by as many keys when a key held on the command
		// line was released. No repeat comes after a release.
		if a.trace != nil {
			a.tracef(time.Now(), "key     0x%x repeat after release, dropped", e.key)
		}
		return
	}
	if a.trace != nil {
		now := time.Now()
		// A repeated key's SDL timestamp can be that of the first press:
		// measure repeats from when ng handled them.
		event := now.Add(-e.age)
		if e.repeat {
			event = now
		}
		a.latency.Key(event, now, fmt.Sprintf("%q", rune(e.typed)))
		a.tracef(now, "key     0x%x typed=%q mod=0x%x repeat=%v kbd=%d stamp=%.3f text-input=%v",
			e.key, rune(e.typed), e.mod, e.repeat, e.kbd, e.stamp, a.textInput)
	}
	if e.key < C.SDLK_LCTRL || e.key > C.SDLK_RGUI {
		// A modifier alone (Alt of Alt+Tab, say) is not typing.
		a.hideMouse()
	}
	a.keyDown(e)
}

// editing takes the input method's preedit text: drawn by ng at the
// cursor, not sent to Neovim until committed (SDL_EVENT_TEXT_INPUT).
func (a *App) editing(e event) {
	cursor := e.editStart
	if cursor < 0 {
		cursor = utf8.RuneCountInString(e.text)
	}
	a.preedit = paint.Preedit{Text: e.text, Cursor: cursor, SelLen: e.editLength}
	a.suppressText = "" // macOS sends no key event for keys the IME takes
	if a.trace != nil {
		a.tracef(time.Now(), "preedit %q cursor=%d sel=%d", e.text, e.editStart, e.editLength)
	}
}

// commit sends text typed or committed by the input method to Neovim and
// reports whether the window needs to be presented (a preedit went away).
func (a *App) commit(e event) bool {
	wasComposing := a.preedit.Text != ""
	a.preedit = paint.Preedit{}
	// Only the chord's own text: an input method may take the key after a
	// chord without a key event and commit text at once, without a
	// preedit (the kana of SKK, a dead key).
	suppressed := a.suppressText != "" && e.text == a.suppressText
	a.suppressText = ""
	if suppressed && !wasComposing {
		return false
	}
	if a.trace != nil {
		now := time.Now()
		a.latency.Key(now.Add(-e.age), now, fmt.Sprintf("%q", e.text))
		a.tracef(now, "commit  %q", e.text)
	}
	a.nv.Input(input.Text(e.text))
	return wasComposing
}

func mods(m uint16) input.Mod {
	var r input.Mod
	if m&C.SDL_KMOD_SHIFT != 0 {
		r |= input.ModShift
	}
	if m&C.SDL_KMOD_CTRL != 0 {
		r |= input.ModCtrl
	}
	if m&C.SDL_KMOD_ALT != 0 {
		r |= input.ModAlt
	}
	if m&C.SDL_KMOD_GUI != 0 {
		r |= input.ModSuper
	}
	return r
}

func specialKey(k uint32) input.Key {
	switch k {
	case C.SDLK_ESCAPE:
		return input.KeyEscape
	case C.SDLK_RETURN, C.SDLK_KP_ENTER:
		return input.KeyEnter
	case C.SDLK_TAB:
		return input.KeyTab
	case C.SDLK_BACKSPACE:
		return input.KeyBackspace
	case C.SDLK_DELETE:
		return input.KeyDelete
	case C.SDLK_INSERT:
		return input.KeyInsert
	case C.SDLK_HOME:
		return input.KeyHome
	case C.SDLK_END:
		return input.KeyEnd
	case C.SDLK_PAGEUP:
		return input.KeyPageUp
	case C.SDLK_PAGEDOWN:
		return input.KeyPageDown
	case C.SDLK_UP:
		return input.KeyUp
	case C.SDLK_DOWN:
		return input.KeyDown
	case C.SDLK_LEFT:
		return input.KeyLeft
	case C.SDLK_RIGHT:
		return input.KeyRight
	case C.SDLK_SPACE:
		return input.KeySpace
	}
	if k >= C.SDLK_F1 && k <= C.SDLK_F12 {
		return input.KeyF1 + input.Key(k-C.SDLK_F1)
	}
	return input.KeyNone
}

func (a *App) keyDown(e event) {
	if a.preedit.Text != "" {
		// The input method is composing: Enter, Escape, arrows and so on
		// belong to it, not to Neovim.
		return
	}
	a.suppressText = ""
	m := mods(e.mod)
	if k := specialKey(e.key); k != input.KeyNone {
		if s := input.SpecialKey(k, m); s != "" {
			a.nv.Input(s)
			// With Shift too: <S-Space> also types a space.
			a.suppressText = string(rune(e.typed))
		} else if k == input.KeySpace && !a.textInput {
			a.nv.Input(" ") // no text input events while it is off
		}
		if k == input.KeyEscape {
			a.leavingTextMode()
		}
		return
	}
	if e.key == '[' && m&input.ModCtrl != 0 {
		defer a.leavingTextMode()
	}
	// Ctrl+Shift+V pastes the clipboard, as in terminal emulators.
	if e.key < C.SDLK_SCANCODE_MASK && input.IsPaste(rune(e.key), m) {
		a.paste()
		a.suppressText = string(rune(e.typed))
		return
	}
	// Ctrl+Shift+C copies, also as in terminal emulators; it must not reach
	// Neovim as <C-c>, which would cancel the command line being copied.
	if e.key < C.SDLK_SCANCODE_MASK && input.IsCopy(rune(e.key), m) {
		a.nv.Copy()
		a.suppressText = string(rune(e.typed))
		return
	}
	// Printable key with Ctrl/Alt/Super: SDL may also send a text event
	// for it (it does with Super), which commit drops.
	if e.key < C.SDLK_SCANCODE_MASK {
		if s := input.ChordKey(rune(e.key), m); s != "" {
			a.nv.Input(s)
			a.suppressText = string(rune(e.typed))
			return
		}
	}
	// With text input off (Normal mode, see updateTextInput) SDL sends no
	// text events: the key's own character is the text.
	if !a.textInput {
		a.nv.Input(input.DirectText(rune(e.typed), m))
	}
}

// paste sends the clipboard to Neovim with nvim_paste.
func (a *App) paste() {
	p := C.ng_clipboard_text()
	if p == nil {
		return
	}
	text := C.GoString(p)
	C.SDL_free(unsafe.Pointer(p))
	// Paste waits for Neovim to store the text; never block the window.
	go a.nv.Paste(text)
}

// setClipboard puts text on the clipboard. ng writes it itself, so
// Ctrl+Shift+C needs no clipboard provider in Neovim.
func setClipboard(text string) {
	cs := C.CString(text)
	defer C.free(unsafe.Pointer(cs))
	C.SDL_SetClipboardText(cs)
}
