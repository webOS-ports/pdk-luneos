// End-to-end test of src/hwgl: this program is linked against libhwgl.so
// alone, so every EGL and GL call below is encoded, sent to pdk-hwgl and made
// there on the host's EGL (Mesa, surfaceless, pbuffers). Pixels read back
// through the same path show the calls arrived whole.
//   PDK_HWGL_HELPER=<pdk-hwgl> PDK_HWGL_EGL_PLATFORM=surfaceless test_hwgl [--no-gles1]
// --no-gles1 for an EGL without GLES 1 (distributions' Mesa builds; it may
// still list GLES 1 configs, and then fails to make the context).
#define _GNU_SOURCE
#define EGL_EGLEXT_PROTOTYPES
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Extensions, exported by libhwgl itself.
void *glMapBufferOES(GLenum, GLenum);
GLboolean glUnmapBufferOES(GLenum);
void glGetBufferPointervOES(GLenum, GLenum, void **);
void glEGLImageTargetTexture2DOES(GLenum, void *);
void glEGLImageTargetRenderbufferStorageOES(GLenum, void *);
#define GL_WRITE_ONLY_OES 0x88B9
#define GL_BUFFER_MAPPED_OES 0x88BC
#define GL_BUFFER_MAP_POINTER_OES 0x88BD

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
GL_APICALL void GL_APIENTRY glClipPlanef(GLenum, const GLfloat *);
GL_APICALL void GL_APIENTRY glGetClipPlanef(GLenum, GLfloat *);
#define GL_CLIP_PLANE0 0x3000
#define GL_CLIP_PLANE3 0x3003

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

static const float LEFT[] = { -1, -1, 0, -1, -1, 1, 0, 1 };

// GL_OES_mapbuffer: what the title writes into the mapping is drawn.
static void test_mapbuffer(void)
{
    EGLSurface surf;
    EGLContext ctx = make_context(2, &surf);
    CHECK("context for glMapBufferOES", ctx != EGL_NO_CONTEXT);
    GLuint pc = program(FS_COLOR);
    glUseProgram(pc);
    glUniform4f(glGetUniformLocation(pc, "color"), 0, 1, 0, 1);
    GLuint b[2];
    glGenBuffers(2, b);
    glBindBuffer(GL_ARRAY_BUFFER, b[0]);
    glBufferData(GL_ARRAY_BUFFER, sizeof LEFT, NULL, GL_DYNAMIC_DRAW);
    float *m = glMapBufferOES(GL_ARRAY_BUFFER, GL_WRITE_ONLY_OES);
    CHECK("glMapBufferOES gives memory", m != NULL);
    void *mp = NULL;
    GLint mapped = 0;
    glGetBufferPointervOES(GL_ARRAY_BUFFER, GL_BUFFER_MAP_POINTER_OES, &mp);
    glGetBufferParameteriv(GL_ARRAY_BUFFER, GL_BUFFER_MAPPED_OES, &mapped);
    CHECK("glGetBufferPointervOES and GL_BUFFER_MAPPED_OES agree", mp == m && mapped == 1);
    CHECK("and nothing went wrong", glGetError() == GL_NO_ERROR);
    CHECK("a second map fails", glMapBufferOES(GL_ARRAY_BUFFER, GL_WRITE_ONLY_OES) == NULL &&
                                glGetError() == GL_INVALID_OPERATION);
    glBufferSubData(GL_ARRAY_BUFFER, 0, 4, LEFT);
    CHECK("glBufferSubData on a mapped buffer fails", glGetError() == GL_INVALID_OPERATION);
    if (m)
        memcpy(m, LEFT, sizeof LEFT);
    CHECK("glUnmapBufferOES", glUnmapBufferOES(GL_ARRAY_BUFFER) == GL_TRUE);
    glGetBufferParameteriv(GL_ARRAY_BUFFER, GL_BUFFER_MAPPED_OES, &mapped);
    glGetBufferPointervOES(GL_ARRAY_BUFFER, GL_BUFFER_MAP_POINTER_OES, &mp);
    CHECK("then unmapped, with no pointer", mapped == 0 && mp == NULL);
    CHECK("a second unmap fails", glUnmapBufferOES(GL_ARRAY_BUFFER) == GL_FALSE &&
                                  glGetError() == GL_INVALID_OPERATION);
    CHECK("a read mapping is not offered", glMapBufferOES(GL_ARRAY_BUFFER, 0x88B8) == NULL &&
                                           glGetError() == GL_INVALID_ENUM);
    GLint size = 0;
    glGetBufferParameteriv(GL_ARRAY_BUFFER, GL_BUFFER_SIZE, &size);
    CHECK("other buffer parameters come from the helper", size == (GLint)sizeof LEFT);
    clear(1, 0, 0);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, NULL);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    uint8_t p[4], q[4];
    px(10, 32, p);
    px(54, 32, q);
    CHECK("a draw from what was written into the mapping", near(p, 0, 255, 0) && near(q, 255, 0, 0));

    // an index buffer written through a mapping, drawn with a client array:
    // the guest's copy must hold what was written
    static const float verts[] = { 9, 9, 9, 9, 9, 9, 9, 9, 0, -1, 1, -1, 0, 1, 1, 1 };
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, verts);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, b[1]);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, 4 * sizeof(GLushort), NULL, GL_STATIC_DRAW);
    GLushort *ix = glMapBufferOES(GL_ELEMENT_ARRAY_BUFFER, GL_WRITE_ONLY_OES);
    for (GLushort i = 0; ix && i < 4; i++)
        ix[i] = (GLushort)(4 + i);
    glUnmapBufferOES(GL_ELEMENT_ARRAY_BUFFER);
    glUniform4f(glGetUniformLocation(pc, "color"), 0, 0, 1, 1);
    clear(1, 0, 0);
    glDrawElements(GL_TRIANGLE_STRIP, 4, GL_UNSIGNED_SHORT, NULL);
    px(54, 32, p);
    px(10, 32, q);
    CHECK("glDrawElements from a mapped-and-written index buffer, client array",
          near(p, 0, 0, 255) && near(q, 255, 0, 0));
    glDeleteBuffers(2, b);
    eglMakeCurrent(s_dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroyContext(s_dpy, ctx);
    eglDestroySurface(s_dpy, surf);
}

// A context made in one thread, drawn with in another, then given back:
// one thread at a time, as SDL and Android titles do.
static EGLContext s_hand_ctx;
static EGLSurface s_hand_surf;
static int s_hand_ok;

static void *handover_main(void *arg)
{
    (void)arg;
    s_hand_ok = eglGetCurrentContext() == EGL_NO_CONTEXT &&
                eglMakeCurrent(s_dpy, s_hand_surf, s_hand_surf, s_hand_ctx);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, LEFT);
    clear(0, 0, 1);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    uint8_t p[4], q[4];
    px(10, 32, p);
    px(54, 32, q);
    s_hand_ok &= near(p, 255, 255, 0) && near(q, 0, 0, 255);
    s_hand_ok &= eglMakeCurrent(s_dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT) == EGL_TRUE;
    return NULL;
}

static void test_handover(void)
{
    s_hand_ctx = make_context(2, &s_hand_surf);
    GLuint pc = program(FS_COLOR);
    glUseProgram(pc);
    glUniform4f(glGetUniformLocation(pc, "color"), 1, 1, 0, 1);
    eglMakeCurrent(s_dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    pthread_t t;
    pthread_create(&t, NULL, handover_main, NULL);
    pthread_join(t, NULL);
    CHECK("a context drawn with in a second thread after the first let go", s_hand_ok);
    CHECK("and taken back", eglMakeCurrent(s_dpy, s_hand_surf, s_hand_surf, s_hand_ctx));
    GLint en = 0;
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &en);
    uint8_t p[4];
    px(54, 32, p);
    CHECK("with what that thread left in it", en == 1 && near(p, 0, 0, 255));
    eglMakeCurrent(s_dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroyContext(s_dpy, s_hand_ctx);
    eglDestroySurface(s_dpy, s_hand_surf);
}

// Contexts current in two threads at once, their calls interleaved.
static pthread_barrier_t s_bar;
static EGLContext s_main_ctx;
static int s_thread_ok, s_thread_busy, s_thread_cur;

static void *thread_main(void *arg)
{
    (void)arg;
    EGLSurface surf;
    EGLContext ctx = make_context(2, &surf);
    s_thread_busy = eglMakeCurrent(s_dpy, surf, surf, s_main_ctx) == EGL_FALSE &&
                    eglGetError() == EGL_BAD_ACCESS;
    s_thread_cur = eglGetCurrentContext() == ctx && ctx != EGL_NO_CONTEXT;
    GLuint pc = program(FS_COLOR);
    glUseProgram(pc);
    int ok = 1;
    for (int i = 0; i < 200; i++) {
        pthread_barrier_wait(&s_bar);
        clear(0, 0, 1);
        glUniform4f(glGetUniformLocation(pc, "color"), 1, 1, 0, 1);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, LEFT);
        pthread_barrier_wait(&s_bar);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        uint8_t p[4], q[4];
        px(10, 32, p);
        px(54, 32, q);
        ok &= near(p, 255, 255, 0) && near(q, 0, 0, 255);
        pthread_barrier_wait(&s_bar);
    }
    s_thread_ok = ok;
    eglReleaseThread();
    eglDestroyContext(s_dpy, ctx);
    eglDestroySurface(s_dpy, surf);
    return NULL;
}

static void test_threads(void)
{
    EGLSurface surf;
    s_main_ctx = make_context(2, &surf);
    CHECK("context for the main thread", s_main_ctx != EGL_NO_CONTEXT);
    GLuint pc = program(FS_COLOR);
    glUseProgram(pc);
    static const float right[] = { 0, -1, 1, -1, 0, 1, 1, 1 };
    pthread_barrier_init(&s_bar, NULL, 2);
    pthread_t t;
    pthread_create(&t, NULL, thread_main, NULL);
    int ok = 1;
    for (int i = 0; i < 200; i++) {
        pthread_barrier_wait(&s_bar);
        clear(1, 0, 0);
        glUniform4f(glGetUniformLocation(pc, "color"), 0, 1, 0, 1);
        pthread_barrier_wait(&s_bar);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, right);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        uint8_t p[4], q[4];
        px(54, 32, p);
        px(10, 32, q);
        ok &= near(p, 0, 255, 0) && near(q, 255, 0, 0);
        pthread_barrier_wait(&s_bar);
    }
    pthread_join(t, NULL);
    pthread_barrier_destroy(&s_bar);
    CHECK("a context current in another thread cannot be made current", s_thread_busy);
    CHECK("eglGetCurrentContext is the thread's own", s_thread_cur && eglGetCurrentContext() == s_main_ctx);
    CHECK("the other thread draws in its own context", s_thread_ok);
    CHECK("and this one in its own, between those calls", ok);
    eglMakeCurrent(s_dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroyContext(s_dpy, s_main_ctx);
    eglDestroySurface(s_dpy, surf);
}

// A context destroyed while current lives until it is released.
static void test_destroy_current(void)
{
    EGLSurface surf;
    EGLContext ctx = make_context(2, &surf);
    CHECK("eglDestroyContext on the current context", eglDestroyContext(s_dpy, ctx));
    clear(0, 1, 0);
    uint8_t p[4];
    px(5, 5, p);
    CHECK("which still draws until released", near(p, 0, 255, 0));
    CHECK("cannot be destroyed twice", !eglDestroyContext(s_dpy, ctx) && eglGetError() == EGL_BAD_CONTEXT);
    CHECK("is released", eglMakeCurrent(s_dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT));
    EGLint v;
    CHECK("and is then gone", !eglMakeCurrent(s_dpy, surf, surf, ctx) &&
                              !eglQueryContext(s_dpy, ctx, EGL_CONTEXT_CLIENT_VERSION, &v));
    eglDestroySurface(s_dpy, surf);
}

// EGLImages: a texture's image as another texture and as a renderbuffer.
static void test_image(void)
{
    EGLSurface surf;
    EGLContext ctx = make_context(2, &surf);
    const char *ext = eglQueryString(s_dpy, EGL_EXTENSIONS);
    CHECK("EGL_KHR_gl_texture_2D_image is offered", ext && strstr(ext, "EGL_KHR_gl_texture_2D_image"));
    static const uint8_t red[4 * 4] = { 255, 0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255 };
    GLuint tex[2];
    glGenTextures(2, tex);
    glBindTexture(GL_TEXTURE_2D, tex[0]);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, red);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    const EGLint ia[] = { EGL_GL_TEXTURE_LEVEL_KHR, 0, EGL_NONE };
    EGLImageKHR img = eglCreateImageKHR(s_dpy, ctx, EGL_GL_TEXTURE_2D_KHR,
                                        (EGLClientBuffer)(uintptr_t)tex[0], ia);
    CHECK("eglCreateImageKHR of a texture", img != EGL_NO_IMAGE_KHR);
    CHECK("of no texture fails", eglCreateImageKHR(s_dpy, ctx, EGL_GL_TEXTURE_2D_KHR,
                                                   (EGLClientBuffer)(uintptr_t)999, ia) == EGL_NO_IMAGE_KHR &&
                                 eglGetError() != EGL_SUCCESS);
    CHECK("of a native buffer fails", eglCreateImageKHR(s_dpy, EGL_NO_CONTEXT, 0x3140, NULL, NULL) ==
                                      EGL_NO_IMAGE_KHR && eglGetError() == EGL_BAD_PARAMETER);

    glBindTexture(GL_TEXTURE_2D, tex[1]);
    glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, img);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, (void *)(uintptr_t)4000);
    CHECK("glEGLImageTargetTexture2DOES of no image raises GL_INVALID_VALUE", glGetError() == GL_INVALID_VALUE);
    GLuint pt = program(FS_TEX);
    glUseProgram(pt);
    glUniform1i(glGetUniformLocation(pt, "tex"), 0);
    static const float full[] = { -1, -1, 1, -1, -1, 1, 1, 1 };
    static const float uvs[] = { 0, 0, 1, 0, 0, 1, 1, 1 };
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, full);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 0, uvs);
    clear(0, 0, 0);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    uint8_t p[4];
    px(32, 32, p);
    CHECK("glEGLImageTargetTexture2DOES: the image as a second texture", near(p, 255, 0, 0));

    GLuint rb, fb;
    glGenRenderbuffers(1, &rb);
    glBindRenderbuffer(GL_RENDERBUFFER, rb);
    glEGLImageTargetRenderbufferStorageOES(GL_RENDERBUFFER, img);
    glGenFramebuffers(1, &fb);
    glBindFramebuffer(GL_FRAMEBUFFER, fb);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb);
    CHECK("glEGLImageTargetRenderbufferStorageOES: complete framebuffer",
          glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    glViewport(0, 0, 2, 2);
    clear(0, 0, 1);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, W, H);
    clear(0, 0, 0);
    glBindTexture(GL_TEXTURE_2D, tex[0]);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    px(32, 32, p);
    CHECK("what is drawn into the renderbuffer is in the texture", near(p, 0, 0, 255));
    glDisableVertexAttribArray(1);
    CHECK("eglDestroyImageKHR", eglDestroyImageKHR(s_dpy, img));
    CHECK("twice fails", !eglDestroyImageKHR(s_dpy, img) && eglGetError() == EGL_BAD_PARAMETER);
    glBindRenderbuffer(GL_RENDERBUFFER, rb);
    glEGLImageTargetRenderbufferStorageOES(GL_RENDERBUFFER, img);
    CHECK("and a destroyed image is no image", glGetError() == GL_INVALID_VALUE);
    // more than the helper has room for at once; each from a texture of its
    // own, as one that is already an image's (an EGLImage sibling) may not
    // be made one again (Mali says EGL_BAD_ACCESS, Mesa does not)
    int made = 1;
    for (int i = 0; i < 300 && made; i++) {
        GLuint t;
        glGenTextures(1, &t);
        glBindTexture(GL_TEXTURE_2D, t);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, red);
        EGLImageKHR k = eglCreateImageKHR(s_dpy, ctx, EGL_GL_TEXTURE_2D_KHR,
                                          (EGLClientBuffer)(uintptr_t)t, ia);
        made = k != EGL_NO_IMAGE_KHR && eglDestroyImageKHR(s_dpy, k);
        glDeleteTextures(1, &t);
    }
    CHECK("a destroyed image's room is used again", made);
    glDeleteFramebuffers(1, &fb);
    glDeleteRenderbuffers(1, &rb);
    glDeleteTextures(2, tex);
    eglMakeCurrent(s_dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroyContext(s_dpy, ctx);
    eglDestroySurface(s_dpy, surf);
}

// eglBindTexImage: a pbuffer drawn in as a texture.
static void test_bind_tex(void)
{
    const EGLint ca[] = {
        EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
        EGL_BIND_TO_TEXTURE_RGBA, EGL_TRUE, EGL_NONE,
    };
    EGLConfig cfg;
    EGLint n = 0;
    if (!eglChooseConfig(s_dpy, ca, &cfg, 1, &n) || n != 1) {
        printf("SKIP eglBindTexImage: no config binds to a texture\n");
        return;
    }
    EGLSurface main_surf;
    EGLContext ctx = make_context(2, &main_surf);
    const EGLint sa[] = { EGL_WIDTH, 4, EGL_HEIGHT, 4, EGL_TEXTURE_FORMAT, EGL_TEXTURE_RGBA,
                          EGL_TEXTURE_TARGET, EGL_TEXTURE_2D, EGL_NONE };
    EGLSurface pb = eglCreatePbufferSurface(s_dpy, cfg, sa);
    const EGLint xa[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    EGLContext pctx = eglCreateContext(s_dpy, cfg, EGL_NO_CONTEXT, xa);
    CHECK("a pbuffer to bind as a texture", pb != EGL_NO_SURFACE && pctx != EGL_NO_CONTEXT &&
                                            eglMakeCurrent(s_dpy, pb, pb, pctx));
    clear(1, 0, 1);
    glFinish();
    eglMakeCurrent(s_dpy, main_surf, main_surf, ctx);
    GLuint tex;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    CHECK("eglBindTexImage", eglBindTexImage(s_dpy, pb, EGL_BACK_BUFFER));
    GLuint pt = program(FS_TEX);
    glUseProgram(pt);
    glUniform1i(glGetUniformLocation(pt, "tex"), 0);
    static const float full[] = { -1, -1, 1, -1, -1, 1, 1, 1 };
    static const float uvs[] = { 0, 0, 1, 0, 0, 1, 1, 1 };
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, full);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 0, uvs);
    clear(0, 0, 0);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    uint8_t p[4];
    px(32, 32, p);
    CHECK("the pbuffer's pixels as a texture", near(p, 255, 0, 255));
    CHECK("eglReleaseTexImage", eglReleaseTexImage(s_dpy, pb, EGL_BACK_BUFFER));
    CHECK("eglBindTexImage on a window-less non-surface fails",
          !eglBindTexImage(s_dpy, EGL_NO_SURFACE, EGL_BACK_BUFFER) && eglGetError() == EGL_BAD_SURFACE);
    CHECK("eglCreatePixmapSurface: no pixmaps",
          eglCreatePixmapSurface(s_dpy, cfg, 0, NULL) == EGL_NO_SURFACE &&
          eglGetError() == EGL_BAD_NATIVE_PIXMAP);
    glDisableVertexAttribArray(1);
    glDeleteTextures(1, &tex);
    eglMakeCurrent(s_dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroyContext(s_dpy, pctx);
    eglDestroyContext(s_dpy, ctx);
    eglDestroySurface(s_dpy, pb);
    eglDestroySurface(s_dpy, main_surf);
}

// What only a GLES 1 context may do, and what it may not: a new context's
// handle is not the one just freed (a title that kept the old one would
// draw into the new); glGetString answers for its own API, not for the
// context before; a GLES 2 function in it is ignored, where through
// libhybris it jumped to address 0; a clip plane past the driver's (Mali has
// one; PDK_HWGL_CLIP_PLANES=1, set in main, makes Mesa's six one) is off,
// and a call on it raises nothing (Monopoly took the error for a failed font).
static void test_gles1_rules(void)
{
    EGLSurface s2;
    EGLContext c2 = make_context(2, &s2);
    CHECK("GLES 2 context before the GLES 1 one", c2 != EGL_NO_CONTEXT);
    if (c2 == EGL_NO_CONTEXT)
        return;
    char v2[128];
    snprintf(v2, sizeof v2, "%s", (const char *)glGetString(GL_VERSION));
    eglMakeCurrent(s_dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    CHECK("which is destroyed", eglDestroyContext(s_dpy, c2) && eglDestroySurface(s_dpy, s2));

    EGLSurface s1;
    EGLContext c1 = make_context(1, &s1);
    CHECK("GLES 1 context after it", c1 != EGL_NO_CONTEXT);
    if (c1 == EGL_NO_CONTEXT)
        return;
    CHECK("its handle is not the destroyed context's", c1 != c2);
    const char *v1 = (const char *)glGetString(GL_VERSION);
    CHECK("glGetString(GL_VERSION) is the GLES 1 one, not the GLES 2 context's",
          v1 && strncmp(v1, "OpenGL ES-C", 11) == 0 && strcmp(v1, v2) != 0);

    while (glGetError() != GL_NO_ERROR) { }
    const char *src = "void main() {}";
    glShaderSource(1, 1, &src, NULL);
    glUseProgram(0);
    CHECK("GLES 2 functions in a GLES 1 context: ignored, no error", glGetError() == GL_NO_ERROR);
    glViewport(0, 0, W, H);
    clear(0, 1, 0);
    uint8_t p[4];
    px(32, 32, p);
    CHECK("and the context still draws", near(p, 0, 255, 0));

    glEnable(GL_CLIP_PLANE0);
    CHECK("clip plane 0, which the driver has, is enabled", glIsEnabled(GL_CLIP_PLANE0) == GL_TRUE);
    glDisable(GL_CLIP_PLANE0);
    CHECK("and disabled", glIsEnabled(GL_CLIP_PLANE0) == GL_FALSE);
    while (glGetError() != GL_NO_ERROR) { }
    glEnable(GL_CLIP_PLANE3);
    const GLfloat eq[4] = { 1, 2, 3, 4 };
    glClipPlanef(GL_CLIP_PLANE3, eq);
    GLfloat got[4] = { 9, 9, 9, 9 };
    glGetClipPlanef(GL_CLIP_PLANE3, got);
    const GLboolean on = glIsEnabled(GL_CLIP_PLANE3);
    CHECK("a plane past the driver's: off, its equation 0, and no error",
          on == GL_FALSE && got[0] == 0 && got[1] == 0 && got[2] == 0 && got[3] == 0 &&
          glGetError() == GL_NO_ERROR);

    eglMakeCurrent(s_dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    CHECK("GLES 1 context destroyed", eglDestroyContext(s_dpy, c1) && eglDestroySurface(s_dpy, s1));
}

// glGetVertexAttrib*v: GL_CURRENT_VERTEX_ATTRIB fills four values, any other
// name one, and nothing past them (a check of ours wrote 16 bytes into one
// GLint and Temple Run 2 lost a saved register).
static void test_vertex_attrib_sizes(void)
{
    EGLSurface surf;
    EGLContext ctx = make_context(2, &surf);
    CHECK("GLES 2 context for vertex attribute queries", ctx != EGL_NO_CONTEXT);
    if (ctx == EGL_NO_CONTEXT)
        return;
    glVertexAttrib4f(3, 1, 2, 3, 4);
    GLfloat f[8];
    GLint iv[8];
    for (int i = 0; i < 8; i++) {
        f[i] = 99;
        iv[i] = 99;
    }
    glGetVertexAttribfv(3, GL_CURRENT_VERTEX_ATTRIB, f);
    glGetVertexAttribiv(3, GL_CURRENT_VERTEX_ATTRIB, iv);
    CHECK("GL_CURRENT_VERTEX_ATTRIB: four floats, nothing after",
          f[0] == 1 && f[1] == 2 && f[2] == 3 && f[3] == 4 && f[4] == 99 && f[7] == 99);
    CHECK("GL_CURRENT_VERTEX_ATTRIB: four ints, nothing after",
          iv[0] == 1 && iv[1] == 2 && iv[2] == 3 && iv[3] == 4 && iv[4] == 99 && iv[7] == 99);
    for (int i = 0; i < 8; i++)
        iv[i] = 99;
    glGetVertexAttribiv(3, GL_VERTEX_ATTRIB_ARRAY_SIZE, iv);
    CHECK("GL_VERTEX_ATTRIB_ARRAY_SIZE: one int, nothing after", iv[0] == 4 && iv[1] == 99 && iv[3] == 99);
    // one the helper answers (the guest keeps no state for it): its one
    // value, whatever the driver says, and nothing after
    glGetVertexAttribiv(3, 0x88FE, iv);                 // GL_VERTEX_ATTRIB_ARRAY_DIVISOR
    while (glGetError() != GL_NO_ERROR) { }
    CHECK("a name the helper answers: one int, nothing after", iv[1] == 99 && iv[2] == 99 && iv[3] == 99);
    eglMakeCurrent(s_dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    CHECK("its context destroyed", eglDestroyContext(s_dpy, ctx) && eglDestroySurface(s_dpy, surf));
}

static void on_sigill(int sig)
{
    (void)sig;
}

int main(int argc, char **argv)
{
    // PDK_HWGL_DEBUG starts libhwgl's crash reporter with the helper. It must
    // leave a handler the title (or libvfpvec) has set alone, and take only
    // signals nobody handles: here SIGILL is the test's, SIGBUS the default.
    setenv("PDK_HWGL_DEBUG", "1", 1);
    setenv("PDK_HWGL_CLIP_PLANES", "1", 1);
    signal(SIGILL, on_sigill);
    signal(SIGBUS, SIG_DFL);
    const int gles1 = !(argc > 1 && !strcmp(argv[1], "--no-gles1"));
    s_dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    EGLint major = 0, minor = 0;
    CHECK("eglInitialize through the helper", s_dpy != EGL_NO_DISPLAY && eglInitialize(s_dpy, &major, &minor));
    CHECK("EGL 1.4 or later", major > 1 || (major == 1 && minor >= 4));
    test_gles2();
    struct sigaction ill, bus;
    sigaction(SIGILL, NULL, &ill);
    sigaction(SIGBUS, NULL, &bus);
    CHECK("the crash reporter left the SIGILL handler that was there",
          !(ill.sa_flags & SA_SIGINFO) && ill.sa_handler == on_sigill);
    CHECK("and took SIGBUS, which had none", (bus.sa_flags & SA_SIGINFO) && bus.sa_sigaction != NULL);
    test_vertex_attrib_sizes();
    test_mapbuffer();
    test_handover();      // before test_threads: that one is for good
    test_threads();
    test_destroy_current();
    test_image();
    test_bind_tex();
    if (gles1) {
        test_gles1();
        test_gles1_rules();
    }
    else
        printf("SKIP GLES 1: --no-gles1\n");
    CHECK("eglTerminate", eglTerminate(s_dpy));
    printf("%s\n", s_fail ? "test_hwgl: FAILED" : "test_hwgl: all passed");
    return s_fail ? 1 : 0;
}
