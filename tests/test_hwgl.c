// End-to-end test of src/hwgl: this program is linked against libhwgl.so
// alone, so every EGL and GL call below is encoded, sent to pdk-hwgl and made
// there on the host's EGL (Mesa, surfaceless, pbuffers). Pixels read back
// through the same path show the calls arrived whole.
//   PDK_HWGL_HELPER=<pdk-hwgl> PDK_HWGL_EGL_PLATFORM=surfaceless test_hwgl [--no-gles1]
// --no-gles1 for an EGL without GLES 1 (distributions' Mesa builds; it may
// still list GLES 1 configs, and then fails to make the context).
#define _GNU_SOURCE
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// GLES 1 entry points: its header and GLES 2's do not mix.
#define GL_VERTEX_ARRAY 0x8074
#define GL_COLOR_ARRAY 0x8076
#define GL_TEXTURE_COORD_ARRAY 0x8078
#define GL_PROJECTION 0x1701
#define GL_MODELVIEW 0x1700
GL_APICALL void GL_APIENTRY glEnableClientState(GLenum);
GL_APICALL void GL_APIENTRY glDisableClientState(GLenum);
GL_APICALL void GL_APIENTRY glVertexPointer(GLint, GLenum, GLsizei, const void *);
GL_APICALL void GL_APIENTRY glColorPointer(GLint, GLenum, GLsizei, const void *);
GL_APICALL void GL_APIENTRY glMatrixMode(GLenum);
GL_APICALL void GL_APIENTRY glLoadIdentity(void);

static int s_fail;
#define CHECK(name, cond)                                                       \
    do {                                                                        \
        if (cond)                                                               \
            printf("ok   %s\n", name);                                          \
        else {                                                                  \
            printf("FAIL %s\n", name);                                          \
            s_fail++;                                                           \
        }                                                                       \
    } while (0)

#define W 64
#define H 64

static EGLDisplay s_dpy;

static void px(int x, int y, uint8_t out[4])
{
    glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, out);
}

static int near(const uint8_t p[4], int r, int g, int b)
{
    return abs(p[0] - r) <= 2 && abs(p[1] - g) <= 2 && abs(p[2] - b) <= 2;
}

static EGLConfig config(int version)
{
    const EGLint ca[] = {
        EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
        EGL_RENDERABLE_TYPE, version == 1 ? EGL_OPENGL_ES_BIT : EGL_OPENGL_ES2_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
        EGL_NONE,
    };
    EGLConfig cfg;
    EGLint n = 0;
    return eglChooseConfig(s_dpy, ca, &cfg, 1, &n) && n == 1 ? cfg : NULL;
}

static EGLContext make_context(int version, EGLSurface *surf)
{
    *surf = EGL_NO_SURFACE;
    EGLConfig cfg = config(version);
    if (!cfg)
        return EGL_NO_CONTEXT;
    const EGLint sa[] = { EGL_WIDTH, W, EGL_HEIGHT, H, EGL_NONE };
    *surf = eglCreatePbufferSurface(s_dpy, cfg, sa);
    const EGLint xa[] = { EGL_CONTEXT_CLIENT_VERSION, version, EGL_NONE };
    EGLContext c = eglCreateContext(s_dpy, cfg, EGL_NO_CONTEXT, xa);
    if (*surf == EGL_NO_SURFACE || c == EGL_NO_CONTEXT ||
        !eglMakeCurrent(s_dpy, *surf, *surf, c))
        return EGL_NO_CONTEXT;
    return c;
}

static GLuint shader(GLenum type, const char *src)
{
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    return s;
}

static const char *VS =
    "attribute vec2 pos;\n"
    "attribute vec2 uv;\n"
    "varying vec2 v_uv;\n"
    "void main() { v_uv = uv; gl_Position = vec4(pos, 0.0, 1.0); }\n";
static const char *FS_COLOR =
    "precision mediump float;\n"
    "uniform vec4 color;\n"
    "void main() { gl_FragColor = color; }\n";
static const char *FS_TEX =
    "precision mediump float;\n"
    "varying vec2 v_uv;\n"
    "uniform sampler2D tex;\n"
    "void main() { gl_FragColor = texture2D(tex, v_uv); }\n";

static GLuint program(const char *fs)
{
    GLuint p = glCreateProgram();
    glAttachShader(p, shader(GL_VERTEX_SHADER, VS));
    glAttachShader(p, shader(GL_FRAGMENT_SHADER, fs));
    glBindAttribLocation(p, 0, "pos");
    glBindAttribLocation(p, 1, "uv");
    glLinkProgram(p);
    return p;
}

static void clear(float r, float g, float b)
{
    glClearColor(r, g, b, 1);
    glClear(GL_COLOR_BUFFER_BIT);
}

static void test_gles2(void)
{
    EGLSurface surf;
    EGLContext ctx = make_context(2, &surf);
    CHECK("GLES 2 context on a pbuffer", ctx != EGL_NO_CONTEXT);
    if (ctx == EGL_NO_CONTEXT)
        return;
    const char *ver = (const char *)glGetString(GL_VERSION);
    CHECK("glGetString(GL_VERSION) is OpenGL ES", ver && !strncmp(ver, "OpenGL ES", 9));
    CHECK("glGetString(GL_EXTENSIONS) is there", glGetString(GL_EXTENSIONS) != NULL);
    glViewport(0, 0, W, H);

    uint8_t p[4];
    clear(1, 0, 0);
    px(10, 10, p);
    CHECK("glClear and glReadPixels", near(p, 255, 0, 0));

    glEnable(0xdead);
    CHECK("glGetError reports the helper's error", glGetError() == GL_INVALID_ENUM);
    CHECK("and then none", glGetError() == GL_NO_ERROR);

    GLuint bad = shader(GL_FRAGMENT_SHADER, "this is not GLSL");
    GLint ok = 1;
    glGetShaderiv(bad, GL_COMPILE_STATUS, &ok);
    char log[256] = "";
    GLsizei len = 0;
    glGetShaderInfoLog(bad, sizeof log, &len, log);
    CHECK("a broken shader fails to compile, with a log", !ok && len > 0 && log[0]);
    // a second output larger than the helper's output arena holds
    static char big[1 << 20];
    GLsizei len2 = 0;
    glGetShaderInfoLog(bad, sizeof big, &len2, big);
    CHECK("and the log again into 1 MiB, after the length", len2 == len && !strcmp(big, log));

    GLuint pc = program(FS_COLOR);
    glGetProgramiv(pc, GL_LINK_STATUS, &ok);
    CHECK("program links", ok);
    glUseProgram(pc);
    GLint col = glGetUniformLocation(pc, "color");
    CHECK("glGetUniformLocation finds a uniform", col >= 0);

    // client array, glDrawArrays: the left half green
    static const float left[] = { -1, -1, 0, -1, -1, 1, 0, 1 };
    clear(1, 0, 0);
    glUniform4f(col, 0, 1, 0, 1);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, left);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    px(10, 32, p);
    uint8_t q[4];
    GLint bb = -1;
    px(54, 32, q);
    CHECK("glDrawArrays from a client array", near(p, 0, 255, 0) && near(q, 255, 0, 0));

    // client indices that start past vertex 0: the right half blue
    static const float verts[] = {
        9, 9, 9, 9, 9, 9, 9, 9,                       // vertices 0..3, unused
        0, -1, 1, -1, 0, 1, 1, 1,                     // 4..7, the right half
    };
    static const GLushort idx[] = { 4, 5, 6, 6, 5, 7 };
    clear(1, 0, 0);
    glUniform4f(col, 0, 0, 1, 1);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, verts);
    glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, idx);
    px(54, 32, p);
    px(10, 32, q);
    CHECK("glDrawElements with client indices from vertex 4", near(p, 0, 0, 255) && near(q, 255, 0, 0));

    // indices in a buffer, vertices in a client array (the vertex range must
    // come from the guest's copy of the buffer): the bottom half white
    static const float bottom[] = { -1, -1, 1, -1, -1, 0, 1, 0 };
    static const GLushort quad[] = { 0, 1, 2, 2, 1, 3 };
    GLuint ib;
    glGenBuffers(1, &ib);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ib);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof quad, quad, GL_STATIC_DRAW);
    clear(1, 0, 0);
    glUniform4f(col, 1, 1, 1, 1);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, bottom);
    glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, (const void *)0);
    px(32, 10, p);
    px(32, 54, q);
    CHECK("glDrawElements from an index buffer with a client array",
          near(p, 255, 255, 255) && near(q, 255, 0, 0));

    // the same buffer, changed with glBufferSubData to name vertices 4..7
    static const float both[] = {
        9, 9, 9, 9, 9, 9, 9, 9,
        -1, 0, 1, 0, -1, 1, 1, 1,                     // 4..7, the top half
    };
    static const GLushort top[] = { 4, 5, 6, 6, 5, 7 };
    glBufferSubData(GL_ELEMENT_ARRAY_BUFFER, 0, sizeof top, top);
    clear(1, 0, 0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, both);
    glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, (const void *)0);
    px(32, 54, p);
    px(32, 10, q);
    CHECK("glBufferSubData reaches the guest's copy of an index buffer",
          near(p, 255, 255, 255) && near(q, 255, 0, 0));
    // indices 12 bytes into the buffer: the offset must reach the GL as
    // one, from client arrays and from a vertex buffer alike
    static const GLushort padded[] = { 9, 9, 9, 9, 9, 9, 0, 1, 2, 2, 1, 3 };
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof padded, padded, GL_STATIC_DRAW);
    clear(1, 0, 0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, bottom);
    glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, (const void *)12);
    px(32, 10, p);
    px(32, 54, q);
    CHECK("glDrawElements at an offset into an index buffer, client array",
          near(p, 255, 255, 255) && near(q, 255, 0, 0));
    GLuint vb;
    glGenBuffers(1, &vb);
    glBindBuffer(GL_ARRAY_BUFFER, vb);
    glBufferData(GL_ARRAY_BUFFER, sizeof both, both, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, (const void *)32);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    clear(1, 0, 0);
    glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, (const void *)12);
    px(32, 54, p);
    px(32, 10, q);
    CHECK("glDrawElements at an offset into an index buffer, vertex buffer",
          near(p, 255, 255, 255) && near(q, 255, 0, 0));
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &bb);
    CHECK("glGetVertexAttribiv gives the array's buffer", bb == (GLint)vb);
    glDeleteBuffers(1, &vb);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glDeleteBuffers(1, &ib);

    glDrawElements(GL_TRIANGLES, 3, GL_FLOAT, idx);
    CHECK("glDrawElements with no index type raises GL_INVALID_ENUM", glGetError() == GL_INVALID_ENUM);
    glDrawElements(GL_TRIANGLES, -1, GL_UNSIGNED_SHORT, idx);
    CHECK("and with a negative count GL_INVALID_VALUE", glGetError() == GL_INVALID_VALUE);
    CHECK("then no error", glGetError() == GL_NO_ERROR);

    // array state as the title set it, before any draw sends it
    static const float interleaved[6 * 4];
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_TRUE, 24, interleaved + 2);
    GLint en = 0, sz = 0, st = 0, ty = 0, nm = 0;
    glGetVertexAttribiv(1, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &en);
    glGetVertexAttribiv(1, GL_VERTEX_ATTRIB_ARRAY_SIZE, &sz);
    glGetVertexAttribiv(1, GL_VERTEX_ATTRIB_ARRAY_STRIDE, &st);
    glGetVertexAttribiv(1, GL_VERTEX_ATTRIB_ARRAY_TYPE, &ty);
    glGetVertexAttribiv(1, GL_VERTEX_ATTRIB_ARRAY_NORMALIZED, &nm);
    glGetVertexAttribiv(1, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &bb);
    void *ptr = NULL;
    glGetVertexAttribPointerv(1, GL_VERTEX_ATTRIB_ARRAY_POINTER, &ptr);
    CHECK("glGetVertexAttribiv answers what was set, before a draw",
          en == 1 && sz == 3 && st == 24 && ty == GL_FLOAT && nm == 1 && bb == 0 &&
          ptr == interleaved + 2);
    GLfloat fsz = 0;
    glGetVertexAttribfv(1, GL_VERTEX_ATTRIB_ARRAY_SIZE, &fsz);
    CHECK("glGetVertexAttribfv too", fsz == 3.0f);
    glDisableVertexAttribArray(1);
    glGetVertexAttribiv(1, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &en);
    CHECK("and the disable", en == 0);

    // a 3x2 RGB texture at unpack alignment 1: rows of 9 bytes, not 12
    static const uint8_t texels[] = {
        255, 0, 0,   0, 255, 0,   0, 0, 255,
        255, 255, 0, 0, 255, 255, 255, 0, 255,
    };
    GLuint tex;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, 3, 2, 0, GL_RGB, GL_UNSIGNED_BYTE, texels);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    GLuint pt = program(FS_TEX);
    glUseProgram(pt);
    glUniform1i(glGetUniformLocation(pt, "tex"), 0);
    static const float full[] = { -1, -1, 1, -1, -1, 1, 1, 1 };
    static const float uvs[] = { 0, 0, 1, 0, 0, 1, 1, 1 };
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, full);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 0, uvs);
    clear(0, 0, 0);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    uint8_t a[4], b[4];
    px(5, 5, a);     // texel (0, 0): red
    px(58, 58, b);   // texel (2, 1): magenta
    CHECK("glTexImage2D at unpack alignment 1", near(a, 255, 0, 0) && near(b, 255, 0, 255));
    glDisableVertexAttribArray(1);

    // a draw far larger than the 256 KB the wire flushes at
    enum { N = 60000 };
    float *many = malloc(sizeof(float) * 2 * N);
    for (int i = 0; many && i < N; i++) {
        many[2 * i] = (i & 1) ? 1.0f : -1.0f;
        many[2 * i + 1] = -1.0f + 2.0f * (float)(i / 2) / (float)(N / 2 - 1);
    }
    glUseProgram(pc);
    glUniform4f(col, 0, 1, 1, 1);
    clear(0, 0, 0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, many);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, N);
    free(many);
    px(32, 32, p);
    CHECK("a 480 KB client array", near(p, 0, 255, 255));

    // client-array state is the context's own: another context starts with
    // none, and this one's is there again when it is made current again
    glEnableVertexAttribArray(3);
    GLuint ib1;                              // the top half's indices, kept
    glGenBuffers(1, &ib1);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ib1);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof top, top, GL_STATIC_DRAW);
    EGLSurface surf2;
    EGLContext ctx2 = make_context(2, &surf2);
    en = -1;
    glGetVertexAttribiv(3, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &en);
    GLint en0 = -1;
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &en0);
    CHECK("a second context has no arrays enabled", ctx2 != EGL_NO_CONTEXT && en == 0 && en0 == 0);
    GLint version = 0;
    eglQueryContext(s_dpy, ctx2, EGL_CONTEXT_CLIENT_VERSION, &version);
    CHECK("eglQueryContext gives its GLES version", version == 2);

    // buffer names are per share group: this context's index buffer is its
    // own even when it has the first one's name
    glViewport(0, 0, W, H);
    GLuint pc2 = program(FS_COLOR), ib2;
    glUseProgram(pc2);
    glUniform4f(glGetUniformLocation(pc2, "color"), 1, 1, 1, 1);
    glGenBuffers(1, &ib2);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ib2);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof quad, quad, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, bottom);
    clear(1, 0, 0);
    glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, (const void *)0);
    px(32, 10, p);
    px(32, 54, q);
    CHECK("an index buffer in an unshared context", near(p, 255, 255, 255) && near(q, 255, 0, 0));
    if (ib2 != ib1)
        printf("note: the two contexts' index buffers are %u and %u, not one name\n", ib1, ib2);

    eglMakeCurrent(s_dpy, surf, surf, ctx);
    en = -1;
    glGetVertexAttribiv(3, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &en);
    CHECK("and the first context's are as it left them", en == 1);
    glDisableVertexAttribArray(3);
    glUniform4f(col, 1, 1, 1, 1);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, both);
    clear(1, 0, 0);
    glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, (const void *)0);
    px(32, 54, p);
    px(32, 10, q);
    CHECK("and so is its index buffer", near(p, 255, 255, 255) && near(q, 255, 0, 0));
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glDeleteBuffers(1, &ib1);
    glDisableVertexAttribArray(0);
    CHECK("the second context destroyed", eglDestroyContext(s_dpy, ctx2) && eglDestroySurface(s_dpy, surf2));
    CHECK("eglQueryContext on it then fails",
          !eglQueryContext(s_dpy, ctx2, EGL_CONTEXT_CLIENT_VERSION, &version) &&
          eglGetError() == EGL_BAD_CONTEXT);

    glFinish();
    CHECK("eglMakeCurrent none", eglMakeCurrent(s_dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT));
    CHECK("eglDestroyContext", eglDestroyContext(s_dpy, ctx));
    CHECK("eglDestroySurface", eglDestroySurface(s_dpy, surf));
}

static void test_gles1(void)
{
    EGLSurface surf;
    EGLContext ctx = make_context(1, &surf);
    CHECK("GLES 1 context on a pbuffer", ctx != EGL_NO_CONTEXT);
    if (ctx == EGL_NO_CONTEXT)
        return;
    glViewport(0, 0, W, H);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    static const float pos[] = { -1, -1, 0, -1, -1, 1, 0, 1 };
    static const uint8_t col[] = { 0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255, 255 };
    clear(1, 0, 0);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
    glVertexPointer(2, GL_FLOAT, 0, pos);
    glColorPointer(4, GL_UNSIGNED_BYTE, 0, col);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    uint8_t p[4], q[4];
    px(10, 32, p);
    px(54, 32, q);
    CHECK("GLES 1 client vertex and colour arrays", near(p, 0, 0, 255) && near(q, 255, 0, 0));
    glDisableClientState(GL_COLOR_ARRAY);
    glDisableClientState(GL_VERTEX_ARRAY);
    eglMakeCurrent(s_dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    CHECK("GLES 1 context destroyed", eglDestroyContext(s_dpy, ctx) && eglDestroySurface(s_dpy, surf));
}

int main(int argc, char **argv)
{
    const int gles1 = !(argc > 1 && !strcmp(argv[1], "--no-gles1"));
    s_dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    EGLint major = 0, minor = 0;
    CHECK("eglInitialize through the helper", s_dpy != EGL_NO_DISPLAY && eglInitialize(s_dpy, &major, &minor));
    CHECK("EGL 1.4 or later", major > 1 || (major == 1 && minor >= 4));
    test_gles2();
    if (gles1)
        test_gles1();
    else
        printf("SKIP GLES 1: --no-gles1\n");
    CHECK("eglTerminate", eglTerminate(s_dpy));
    printf("%s\n", s_fail ? "test_hwgl: FAILED" : "test_hwgl: all passed");
    return s_fail ? 1 : 0;
}
