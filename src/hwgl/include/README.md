# Vendored headers

`libhwgl` and `pdk-hwgl` are built against these rather than a sysroot's, so
that the armel library builds from this repository's sysroot (which has no EGL
or Wayland development files) and every build sees the same declarations.

| Files | From | Licence |
|---|---|---|
| `EGL/egl.h`, `EGL/eglext.h`, `EGL/eglplatform.h` | Khronos EGL registry headers (generated 2021-11-16), as shipped by libglvnd 1.7.0 | Apache-2.0 |
| `KHR/khrplatform.h` | Khronos, as shipped by libglvnd 1.7.0 | MIT-style (in the file) |
| `wayland-client*.h`, `wayland-util.h`, `wayland-version.h` | Wayland 1.24.0 | MIT (in each file) |

`../protocol/wayland-android.xml` is libhybris's `android_wlegl` protocol
(Collabora, licence in the file); `../gen/wayland-android-*` are
`wayland-scanner` 1.24.0's output for it.
