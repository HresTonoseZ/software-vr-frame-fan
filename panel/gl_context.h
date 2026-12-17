// Headless OpenGL ES 3 context (EGL surfaceless) with an offscreen target.
#pragma once

#include <EGL/egl.h>
#include <GLES3/gl3.h>

#include <cstdint>
#include <vector>

class GlContext {
 public:
  bool init(int width, int height);
  void shutdown();

  void bind_target();
  GLuint texture() const { return tex_; }

  // Reads the target top row first (for SetOverlayRaw).
  void read_rgba_top_down(std::vector<uint8_t>& out);

  int width() const { return w_; }
  int height() const { return h_; }

 private:
  EGLDisplay dpy_ = EGL_NO_DISPLAY;
  EGLContext ctx_ = EGL_NO_CONTEXT;
  GLuint fbo_ = 0, tex_ = 0;
  int w_ = 0, h_ = 0;
};
