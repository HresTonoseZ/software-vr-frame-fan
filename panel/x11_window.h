// A plain X11 window with an EGL/GLES3 context, feeding input to Dear ImGui.
// On the Steam Frame the "+" menu shows it as a regular panel with the system
// close and keyboard buttons; in Desktop Mode it is an ordinary window.
#pragma once

// EGL_NO_X11 (set in CMake) keeps Xlib's macros (None, Bool, ...) out of every
// file that includes EGL; only x11_window.cpp includes Xlib itself.
#include <EGL/egl.h>

struct ImGuiIO;

class X11Window {
 public:
  bool open(int width, int height, const char* title);
  void close();

  // Processes pending events into `io`. Returns false once the window was closed.
  // `had_input` is set when anything user-visible happened.
  bool pump(ImGuiIO& io, bool* had_input);
  // Waits up to `timeout_ms` for the next event (to idle cheaply).
  void wait(int timeout_ms);
  void swap();

  int width() const { return w_; }
  int height() const { return h_; }
  unsigned long id() const { return win_; }

  // Steam app id that gamescope assigned to this window (STEAM_GAME), 0 if none.
  unsigned long steam_app_id() const;

  // Asks another FrameFX window to quit (WM_DELETE_WINDOW).
  static void request_close(unsigned long window_id);

 private:
  void* dpy_ = nullptr;  // Display*
  unsigned long win_ = 0;
  unsigned long wm_delete_ = 0;
  void* im_ = nullptr;   // XIM
  void* ic_ = nullptr;   // XIC
  EGLDisplay egl_dpy_ = EGL_NO_DISPLAY;
  EGLContext egl_ctx_ = EGL_NO_CONTEXT;
  EGLSurface egl_surf_ = EGL_NO_SURFACE;
  int w_ = 0, h_ = 0;
};
