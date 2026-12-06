// SPDX-License-Identifier: Apache-2.0
//
// libGLESv2.so and libGLESv1_CM.so for titles that look GL up in the library
// rather than link it: apkenv does dlopen("libGLESv2.so") (or
// "libGLESv1_CM.so", then "libGLESv1_CM.so.1") and takes every GL function
// with dlsym on that handle, which searches the library and what it needs,
// never the libraries loaded in front of it. The frame's wrappers (libgles2frame
// for GLES 2, libGLES_CM for GLES 1; framebuffer 0 bound to the frame, the
// viewport put on it) were then never called: apkenv drew to the window, and
// the frame, empty, was presented over it.
//
// Neither library has code. libGLESv2.so needs libgles2frame.so first and the
// real libGLESv2.so.2 second; libGLESv1_CM.so needs libGLES_CM.so, which needs
// the real libGLESv1_CM.so.1. A lookup on either's handle finds a wrapper
// where there is one and the GL library's own function otherwise. pdk-run puts
// their folder in front for the titles that need it.
