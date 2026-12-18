package gui

import (
	"fmt"
	"time"

	"github.com/Shougo/ng/internal/nvim"
	"github.com/Shougo/ng/internal/rpc"
)

// session connects to Neovim and attaches ng's UI on a goroutine. setup,
// if not nil, runs after connecting and before attaching.
func (a *App) session(connect Connector, cols, rows int, onBlocked func(), setup func(*nvim.Nvim)) {
	go func() {
		nv, err := connect(a.Enqueue)
		connectedAt := time.Now()
		if err != nil {
			a.post(func() { a.fatal = err })
			return
		}
		go func() {
			nv.Serve()
			a.markClosed()
		}()
		a.post(func() { a.connected(nv, connectedAt) })
		if setup != nil {
			setup(nv)
		}
		err = nv.Prepare(bootstrap, cols, rows, onBlocked)
		attachedAt := time.Now()
		a.post(func() { a.attachDone(err, attachedAt) })
	}()
}

// restartSession attaches to the server :restart started, keeping the
// window: Neovim sent the "restart" event, then the old server exited.
func (a *App) restartSession() {
	r := a.restart
	a.restart = nil
	a.mu.Lock()
	a.closed = false
	a.mu.Unlock()
	a.attached = false
	a.vars = map[string]any{} // the bootstrap reports them again
	a.scr.ResetGraphics()     // the old server's images are gone with it
	a.updateTextInput()
	a.tracef(time.Now(), "restart attach to %s", r.Addr)
	connect := func(onNotify rpc.NotificationHandler) (*nvim.Nvim, error) {
		return nvim.Connect(r.Addr, onNotify, nil)
	}
	a.session(connect, a.gridCols, a.gridRows, nil, func(nv *nvim.Nvim) {
		// Older Neovim has no nvim_chan_set and sends no config.
		_ = nv.RestoreChannel(r.ChanConfig)
	})
}

// NvimAddr returns the address of the Neovim ng is connected to, or "".
func (a *App) NvimAddr() string {
	if a.nv == nil {
		return ""
	}
	return a.nv.Addr
}

// NvimDone is closed when the connection to Neovim ends (nil before it
// exists).
func (a *App) NvimDone() <-chan struct{} {
	if a.nv == nil {
		return nil
	}
	return a.nv.Done()
}

// connected runs on the main thread once Neovim is reachable.
func (a *App) connected(nv *nvim.Nvim, at time.Time) {
	a.nv = nv
	a.markAt(at, "nvim connected")
}

// attachDone runs on the main thread when nvim.Prepare has finished.
func (a *App) attachDone(err error, at time.Time) {
	if err != nil {
		a.fatal = fmt.Errorf("attach: %w", err)
		return
	}
	a.attached = true
	a.markAt(at, "attached")
	for _, e := range a.pendingDrops {
		a.handle(e)
	}
	a.pendingDrops = nil
	if a.shown && (a.gridCols != a.scr.Width || a.gridRows != a.scr.Height) {
		a.nv.TryResize(a.gridCols, a.gridRows)
	}
	// Errors from startup files that Neovim could not show in a UI.
	a.nv.ReportStartupErrors()
	go a.nv.WarnIfUnsupported()
}
