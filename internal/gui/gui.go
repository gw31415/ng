// Package gui is ng's window: SDL3 for the window and input, package glr
// for drawing with OpenGL 3.3 (Mesa's llvmpipe where there is no GPU),
// and the paint package for what to draw.
package gui

/*
#include <stdlib.h>
#include "sdl.h"
*/
import "C"

import (
	"errors"
	"fmt"
	"io"
	"strings"
	"sync"
	"time"
	"unsafe"

	"github.com/Shougo/ng/internal/atlas"
	"github.com/Shougo/ng/internal/drirc"
	"github.com/Shougo/ng/internal/font"
	"github.com/Shougo/ng/internal/glr"
	"github.com/Shougo/ng/internal/latency"
	"github.com/Shougo/ng/internal/nvim"
	"github.com/Shougo/ng/internal/paint"
	"github.com/Shougo/ng/internal/rpc"
	"github.com/Shougo/ng/internal/screen"
)

// bootstrap runs in Neovim before the UI attaches. ng installs nothing on
// the runtimepath; everything it needs is sent here.
const bootstrap = nvim.Bootstrap

// Options configure Run.
type Options struct {
	Cols, Rows int
	// ServerSize attaches with the server's 'columns' and 'lines' instead
	// of Cols and Rows (a running server, which keeps its size when its
	// UI went away).
	ServerSize bool
	Trace      io.Writer // receives a log of redraws and frames, or nil
	Start      time.Time // when the process started (for startup timing)
	OnShown    func()    // called once the window is first shown, or nil
}

// Connector starts or attaches to Neovim. Run calls it on a goroutine, in
// parallel with creating the window.
type Connector func(onNotify rpc.NotificationHandler) (*nvim.Nvim, error)

// App is the running GUI. All fields are owned by the main thread except
// the redraw queue.
type App struct {
	nv      *nvim.Nvim
	scr     *screen.Screen
	restart *nvim.Restart  // :restart is in progress
	vars    map[string]any // g:ng_* variables

	win *C.SDL_Window
	glc C.SDL_GLContext

	// Drawing (render.go, images.go).
	gl        *glr.Renderer
	screenTex *glr.Texture
	atlasTex  *glr.Texture
	packer    *atlas.Packer
	glyphs    map[*font.Glyph]rect
	upload    []byte
	fonts     *font.Set
	fontKey   string
	imageTex  map[uint32]imageTexture // vim.ui.img images
	drawn     bool                    // painted since the last present
	busySince time.Time               // when Neovim last became busy, zero when it is not

	// Startup.
	attached  bool
	uiEntered bool // Neovim's UIEnter has fired: the config has run
	flushed   bool // at least one complete screen has arrived
	shown     bool // the window is visible
	presented bool // the first frame is out
	onShown   func()

	// The window (window.go).
	title              string
	focused            bool
	pixW, pixH         int
	gridCols, gridRows int         // grid size that fits the window
	reqW, reqH         int         // window size last asked for, in pixels (0: none)
	wmSized            bool        // the window manager overrides ng's window sizes
	settleAt           time.Time   // when to fit the grid to the window, if set
	refreshAt          []time.Time // when to repaint again after a size change; see refreshAfterResize
	fitSentAt          time.Time   // when keepGridFitted last asked Neovim to resize

	// Input (events.go, ime.go, mouse.go).
	pointer      pointer
	textInput    bool   // SDL text input (and so the input method) is on
	suppressText string // the text of a chord already sent: drop its text event, if one comes
	preedit      paint.Preedit
	imeArea      [5]int // last area sent to SDL_SetTextInputArea

	pendingDrops []event // macOS sends the files the app is opened with before attaching

	// --trace (trace.go).
	trace      io.Writer
	traceStart time.Time
	latency    latency.Recorder // keystroke to frame

	// The queue from other goroutines, guarded by mu.
	mu      sync.Mutex
	batches []batch
	ctl     []func() // work posted to the main thread
	closed  bool

	fatal error // ends the loop
}

// New prepares an App for a connection that has not attached yet. Redraw
// notifications must be passed to Enqueue.
func New() *App {
	return &App{glyphs: map[*font.Glyph]rect{}, focused: true, vars: map[string]any{},
		imageTex: map[uint32]imageTexture{}}
}

// Run connects to Neovim, creates the window and runs until Neovim closes
// the connection. It must be called from the main goroutine.
//
// Startup runs in parallel: Neovim starts (and reads the user's config once
// ng has attached), fontconfig loads its caches, and SDL creates the window
// and renderer, all at the same time. The window stays hidden until
// Neovim's UI has entered (the config has run) and the next screen is
// complete, so it appears once, with the fonts and size from the config.
func (a *App) Run(connect Connector, opt Options) error {
	a.trace, a.traceStart = opt.Trace, opt.Start
	a.onShown = opt.OnShown
	// Before Neovim starts and any C code runs (see drirc.Skip).
	drirc.Skip()
	if a.traceStart.IsZero() {
		a.traceStart = time.Now()
	}
	a.mark("run")
	// Connect and attach right away, without waiting for the main thread
	// (busy creating the window): an embedded Neovim reads the user's
	// config only after a UI has attached, so attaching early lets the
	// config run while SDL initializes.
	cols, rows := opt.Cols, opt.Rows
	if opt.ServerSize {
		cols, rows = 0, 0 // see nvim.Prepare
	}
	a.session(connect, cols, rows, func() { a.post(a.showWaiting) }, nil)
	go font.Warmup()

	release := holdForks()
	ok := bool(C.ng_init())
	release()
	if !ok {
		return sdlError("SDL_Init")
	}
	defer C.SDL_Quit()
	a.mark("sdl initialized (video driver " + C.GoString(C.SDL_GetCurrentVideoDriver()) + ")")

	if !C.ng_preload_gl() {
		return sdlError("SDL_GL_LoadLibrary")
	}
	defer C.SDL_GL_UnloadLibrary()
	a.mark("opengl library loaded")

	title := C.CString("ng")
	a.win = C.ng_create_window(title, 800, 600)
	C.free(unsafe.Pointer(title))
	if a.win == nil {
		return sdlError("SDL_CreateWindow")
	}
	defer C.SDL_DestroyWindow(a.win)
	a.setIcon()
	a.mark("window created")
	if a.glc = C.ng_gl_context(a.win); a.glc == nil {
		return sdlError("SDL_GL_CreateContext (OpenGL 3.3 core)")
	}
	defer C.SDL_GL_DestroyContext(a.glc)
	a.mark("opengl context created")
	var err error
	if a.gl, err = glr.New(C.ng_gl_getproc(), glCacheDir()); err != nil {
		return err
	}
	if a.atlasTex = a.gl.NewTexture(atlasSize, atlasSize, false, nil); a.atlasTex == nil {
		return errors.New("glr: cannot make the glyph atlas texture")
	}
	a.packer = atlas.NewPacker(atlasSize, atlasSize)
	a.mark("renderer created (" + a.gl.Info + ")")

	a.scr = screen.New(opt.Cols, opt.Rows)
	a.gridCols, a.gridRows = opt.Cols, opt.Rows
	a.setTextInput(true)
	err = a.loop()
	if a.trace != nil {
		fmt.Fprintf(a.trace, "# latency (key event to present, inside ng)\n# %s\n",
			strings.ReplaceAll(latency.Summary(a.latency.Samples()), "\n", "\n# "))
	}
	return err
}
