/* SPDX-License-Identifier: Apache-2.0 */
/* The body of libEGL.so.1, libGLESv1_CM.so.1 and libGLESv2.so.2 in
 * usr/lib/hwgl: nothing. Each needs libhwgl.so, which defines every EGL and
 * GL function, so a title that loads one of these names by path or by
 * dlopen gets the forwarder. */
typedef int hwgl_standin_unused;
