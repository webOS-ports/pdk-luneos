// Host tests for src/gles2_frame.c on a real GLES 2: Mesa's llvmpipe, with an
// RGBA pbuffer standing in for the card. A title's framebuffer 0 is the frame;
// presenting draws the frame onto the card opaque, upright or turned, and puts
// back every piece of state it touched. Before pdk_gl2_begin the library
// leaves everything alone. Each case runs in a child of its own, as the
// library keeps its frame in statics.
//
// The test links libgles2frame before libGLESv2, as pdk-run's preload puts it.
//
//   make test

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

// the library's
int pdk_gl2_begin(int w, int h);
void pdk_gl2_present(void);
int pdk_gl2_map_point(int wx, int wy, int *fx, int *fy);
int pdk_gl2_upload(const void *rgba, int w, int h);

// the card: upright unless a case makes it otherwise before egl_up()
static int card_w = 64, card_h = 128;
#define CARD_W card_w
#define CARD_H card_h

// What the SDL shim would say of how the title is held (PDL_SetOrientation):
// the shim asks for it by name, which the test program gives (-rdynamic).
static int title_held = 0;
int pdk_sdl_orientation(void);
int pdk_sdl_orientation(void) { return title_held; }
int pdk_gl2_frame_turn(void);

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; \
    printf("  CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static int egl_up(void)
{
    PFNEGLGETPLATFORMDISPLAYEXTPROC get_display =
        (PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");
    if (!get_display) return 0;
    EGLDisplay d = get_display(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
    if (d == EGL_NO_DISPLAY || !eglInitialize(d, NULL, NULL)) return 0;
    const EGLint want[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
                            EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
                            EGL_NONE };
    EGLConfig c;
    EGLint n = 0;
    if (!eglChooseConfig(d, want, &c, 1, &n) || n < 1) return 0;
    const EGLint size[] = { EGL_WIDTH, CARD_W, EGL_HEIGHT, CARD_H, EGL_NONE };
    EGLSurface s = eglCreatePbufferSurface(d, c, size);
    eglBindAPI(EGL_OPENGL_ES_API);
    const EGLint es2[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    EGLContext x = eglCreateContext(d, c, EGL_NO_CONTEXT, es2);
    return s != EGL_NO_SURFACE && x != EGL_NO_CONTEXT && eglMakeCurrent(d, s, s, x);
}

// libGLESv2's own glBindFramebuffer, past the library's
static void real_bind(GLuint fb)
{
    void (*bind)(GLenum, GLuint) = (void (*)(GLenum, GLuint))eglGetProcAddress("glBindFramebuffer");
    bind(GL_FRAMEBUFFER, fb);
}

// the card's pixel, read past the library; the title's binding is put back
static void card_pixel(int x, int y, unsigned char px[4])
{
    GLint was = 0;
    void (*getiv)(GLenum, GLint *) = (void (*)(GLenum, GLint *))eglGetProcAddress("glGetIntegerv");
    getiv(GL_FRAMEBUFFER_BINDING, &was);
    real_bind(0);
    glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    real_bind((GLuint)was);
}

static GLuint program(void)
{
    static const char *vs = "attribute vec4 p; void main() { gl_Position = p; }";
    static const char *fs = "precision mediump float; void main() { gl_FragColor = vec4(1.0); }";
    GLuint v = glCreateShader(GL_VERTEX_SHADER), f = glCreateShader(GL_FRAGMENT_SHADER);
    glShaderSource(v, 1, &vs, NULL);
    glShaderSource(f, 1, &fs, NULL);
    glCompileShader(v);
    glCompileShader(f);
    GLuint p = glCreateProgram();
    glAttachShader(p, v);
    glAttachShader(p, f);
    glLinkProgram(p);
    return p;
}

// fill a rectangle of the frame with a colour, alpha 0
static void fill(int x, int y, int w, int h, float r, float g, float b)
{
    glEnable(GL_SCISSOR_TEST);
    glScissor(x, y, w, h);
    glClearColor(r, g, b, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
}

static int is(const unsigned char px[4], int r, int g, int b)
{
    return px[0] == r && px[1] == g && px[2] == b && px[3] == 255;
}

// A title draws a red frame with alpha 0 and leaves its own state set; the
// frame comes out on the card opaque, and its state is as it left it.
static void upright(void)
{
    if (!egl_up()) { printf("  no GLES 2 context\n"); failures++; return; }
    CHECK(pdk_gl2_begin(32, 48) == 1);
    GLint fb = -1;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &fb);
    CHECK(fb == 0);                                 // the frame is the title's fb 0
    fill(0, 0, 32, 48, 1.0f, 0.0f, 0.0f);

    const GLuint prog = program();
    GLuint tex[2], buf;
    glGenTextures(2, tex);
    glBindTexture(GL_TEXTURE_2D, tex[0]);           // unit 0's
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, tex[1]);
    glGenBuffers(1, &buf);
    glBindBuffer(GL_ARRAY_BUFFER, buf);
    glBufferData(GL_ARRAY_BUFFER, 64, NULL, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 3, GL_UNSIGNED_BYTE, GL_TRUE, 12, (const void *)8);
    glEnableVertexAttribArray(0);
    static const float elsewhere[2] = { 0.0f, 0.0f };
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 0, elsewhere);
    glUseProgram(prog);
    glEnable(GL_BLEND);
    glEnable(GL_SCISSOR_TEST);
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_CULL_FACE);
    glScissor(1, 2, 3, 4);
    glViewport(5, 6, 7, 8);
    glColorMask(1, 1, 1, 0);
    glClearColor(0.25f, 0.5f, 0.75f, 0.5f);

    pdk_gl2_present();

    unsigned char px[4];
    card_pixel(CARD_W / 2, CARD_H / 2, px);
    CHECK(is(px, 255, 0, 0));                       // red, opaque
    if (!is(px, 255, 0, 0)) printf("  centre of card %u,%u,%u,%u\n", px[0], px[1], px[2], px[3]);
    card_pixel(CARD_W / 2, 2, px);                  // the bar below the frame
    CHECK(is(px, 0, 0, 0));

    GLint v = -1, vp[4];
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &v);
    CHECK(v == 0);
    glGetIntegerv(GL_CURRENT_PROGRAM, &v);
    CHECK(v == (GLint)prog);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &v);
    CHECK(v == GL_TEXTURE1);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &v);
    CHECK(v == (GLint)tex[1]);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &v);
    CHECK(v == (GLint)tex[0]);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &v);
    CHECK(v == 0);
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &v);
    CHECK(v == 1);
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_SIZE, &v);
    CHECK(v == 3);
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_TYPE, &v);
    CHECK(v == GL_UNSIGNED_BYTE);
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_NORMALIZED, &v);
    CHECK(v == GL_TRUE);
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_STRIDE, &v);
    CHECK(v == 12);
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &v);
    CHECK(v == (GLint)buf);
    void *ptr = NULL;
    glGetVertexAttribPointerv(0, GL_VERTEX_ATTRIB_ARRAY_POINTER, &ptr);
    CHECK(ptr == (void *)8);
    CHECK(glIsEnabled(GL_BLEND) && glIsEnabled(GL_SCISSOR_TEST) && glIsEnabled(GL_DEPTH_TEST) &&
          glIsEnabled(GL_CULL_FACE) && !glIsEnabled(GL_STENCIL_TEST));
    glGetIntegerv(GL_VIEWPORT, vp);
    CHECK(vp[0] == 5 && vp[1] == 6 && vp[2] == 7 && vp[3] == 8);
    glGetIntegerv(GL_SCISSOR_BOX, vp);
    CHECK(vp[0] == 1 && vp[1] == 2 && vp[2] == 3 && vp[3] == 4);
    GLboolean m[4] = { 0, 0, 0, 1 };
    glGetBooleanv(GL_COLOR_WRITEMASK, m);
    CHECK(m[0] && m[1] && m[2] && !m[3]);
    float c[4] = { 0, 0, 0, 0 };
    glGetFloatv(GL_COLOR_CLEAR_VALUE, c);
    CHECK(c[0] == 0.25f && c[1] == 0.5f && c[2] == 0.75f && c[3] == 0.5f);
    CHECK(glGetError() == GL_NO_ERROR);

    // a touch at the card's centre is at the frame's
    int fx = -1, fy = -1;
    CHECK(pdk_gl2_map_point(CARD_W / 2, CARD_H / 2, &fx, &fy) == 1);
    CHECK(fx == 16 && fy == 24);

    // the next frame is drawn into the frame again, not onto the card
    glDisable(GL_SCISSOR_TEST);
    glColorMask(1, 1, 1, 1);
    glClearColor(0.0f, 1.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    card_pixel(CARD_W / 2, CARD_H / 2, px);
    CHECK(is(px, 255, 0, 0));
    pdk_gl2_present();
    card_pixel(CARD_W / 2, CARD_H / 2, px);
    CHECK(is(px, 0, 255, 0));
}

// A landscape frame on the upright card is turned a quarter, its top to the
// card's right, so its left edge is along the card's top. Each quarter of the
// frame its own colour, so a mirrored picture fails too. In GL's coordinates
// on both, y up.
static void turned(void)
{
    if (!egl_up()) { printf("  no GLES 2 context\n"); failures++; return; }
    CHECK(pdk_gl2_begin(48, 32) == 1);
    fill(0, 0, 24, 16, 1.0f, 0.0f, 0.0f);       // left bottom: red
    fill(0, 16, 24, 16, 0.0f, 1.0f, 0.0f);      // left top: green
    fill(24, 0, 24, 16, 0.0f, 0.0f, 1.0f);      // right bottom: blue
    fill(24, 16, 24, 16, 1.0f, 1.0f, 1.0f);     // right top: white
    pdk_gl2_present();
    // the frame is 64 wide on the card and 96 high, from y 16 to 112
    unsigned char px[4];
    card_pixel(16, 100, px);                    // card's top left
    CHECK(is(px, 255, 0, 0));
    card_pixel(48, 100, px);                    // top right
    CHECK(is(px, 0, 255, 0));
    card_pixel(16, 28, px);                     // bottom left
    CHECK(is(px, 0, 0, 255));
    card_pixel(48, 28, px);                     // bottom right
    CHECK(is(px, 255, 255, 255));
    CHECK(glGetError() == GL_NO_ERROR);
}

// A portrait frame (32x48) in four colours, drawn on a card of w x h with
// the title held as `held` says; each corner of the turned or upright picture
// then checked where it must be. Colours by the frame's quarters, in GL's
// coordinates: left bottom red, left top green, right bottom blue, right top
// white. Corners on the card: top left, top right, bottom left, bottom right.
struct quad { int x, y; unsigned char r, g, b; };
static void portrait_case(int w, int h, int held, int want_turn, const struct quad want[4])
{
    card_w = w;
    card_h = h;
    title_held = held;
    if (!egl_up()) { printf("  no GLES 2 context\n"); failures++; return; }
    CHECK(pdk_gl2_begin(32, 48) == 1);
    fill(0, 0, 16, 24, 1.0f, 0.0f, 0.0f);
    fill(0, 24, 16, 24, 0.0f, 1.0f, 0.0f);
    fill(16, 0, 16, 24, 0.0f, 0.0f, 1.0f);
    fill(16, 24, 16, 24, 1.0f, 1.0f, 1.0f);
    pdk_gl2_present();
    CHECK(pdk_gl2_frame_turn() == want_turn);
    for (int i = 0; i < 4; i++) {
        unsigned char px[4];
        card_pixel(want[i].x, want[i].y, px);
        if (!is(px, want[i].r, want[i].g, want[i].b)) {
            printf("  at %d,%d: %u,%u,%u want %u,%u,%u\n", want[i].x, want[i].y, px[0], px[1], px[2],
                   want[i].r, want[i].g, want[i].b);
            failures++;
        }
    }
    CHECK(glGetError() == GL_NO_ERROR);
}

// A portrait frame on a square card, held with the button to the left (90),
// turned top to the right: 96x64 on the card, y 16 to 80. Its left edge along
// the card's top, its bottom along the card's left.
static void square_top_right(void)
{
    static const struct quad q[4] = { { 24, 68, 255, 0, 0 }, { 72, 68, 0, 255, 0 },
                                      { 24, 28, 0, 0, 255 }, { 72, 28, 255, 255, 255 } };
    portrait_case(96, 96, 1, 1, q);
}

// Brothers In Arms on the Q25's square card, held with the button to the
// right (270): top to the left, its left edge along the card's bottom, its
// bottom along the card's right
static void square_top_left(void)
{
    static const struct quad q[4] = { { 24, 68, 255, 255, 255 }, { 72, 68, 0, 0, 255 },
                                      { 24, 28, 0, 255, 0 }, { 72, 28, 255, 0, 0 } };
    portrait_case(96, 96, 3, 3, q);
}

// a Pre title on the TouchPad's landscape screen, held upright: turned top to
// the right whatever it says: 96 wide and 64 high on the card, x 16 to 112
static void landscape_card(void)
{
    static const struct quad q[4] = { { 40, 48, 255, 0, 0 }, { 88, 48, 0, 255, 0 },
                                      { 40, 16, 0, 0, 255 }, { 88, 16, 255, 255, 255 } };
    portrait_case(128, 64, 0, 1, q);
}

// held upright on a square card: not turned, 64x96 at x 16
static void square_upright(void)
{
    static const struct quad q[4] = { { 32, 72, 0, 255, 0 }, { 64, 72, 255, 255, 255 },
                                      { 32, 24, 255, 0, 0 }, { 64, 24, 0, 0, 255 } };
    portrait_case(96, 96, 0, 0, q);
}

// A software title's frame comes as pixels, bottom row first, and is turned
// as a drawn one is; the title's texture binding and unpack alignment stay.
// Nothing is taken before begin, nor a frame of another size.
static void uploaded(void)
{
    if (!egl_up()) { printf("  no GLES 2 context\n"); failures++; return; }
    static unsigned char rgba[32][48][4];
    CHECK(pdk_gl2_upload(rgba, 48, 32) == 0);           // no frame yet
    CHECK(pdk_gl2_begin(48, 32) == 1);
    // as turned() draws it: left bottom red, left top green, right bottom
    // blue, right top white; alpha 0
    static const unsigned char quarter[2][2][4] = { { { 255, 0, 0, 0 }, { 0, 0, 255, 0 } },
                                                    { { 0, 255, 0, 0 }, { 255, 255, 255, 0 } } };
    for (int y = 0; y < 32; y++)
        for (int x = 0; x < 48; x++)
            memcpy(rgba[y][x], quarter[y >= 16][x >= 24], 4);
    GLuint mine = 0;
    glGenTextures(1, &mine);
    glBindTexture(GL_TEXTURE_2D, mine);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    CHECK(pdk_gl2_upload(rgba, 48, 31) == 0);           // another size
    CHECK(pdk_gl2_upload(NULL, 48, 32) == 0);
    CHECK(pdk_gl2_upload(rgba, 48, 32) == 1);
    GLint tex = 0, align = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &tex);
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &align);
    CHECK((GLuint)tex == mine);
    CHECK(align == 1);
    pdk_gl2_present();
    unsigned char px[4];
    card_pixel(16, 100, px);                    // card's top left: the frame's bottom left
    CHECK(is(px, 255, 0, 0));
    card_pixel(48, 100, px);
    CHECK(is(px, 0, 255, 0));
    card_pixel(16, 28, px);
    CHECK(is(px, 0, 0, 255));
    card_pixel(48, 28, px);
    CHECK(is(px, 255, 255, 255));
    CHECK(glGetError() == GL_NO_ERROR);
}

// The title's unpack alignment does not reach the frame's rows: at 8, a frame
// 3 pixels wide (12-byte rows) would be read 16 bytes a row.
static void uploaded_whatever_the_alignment(void)
{
    if (!egl_up()) { printf("  no GLES 2 context\n"); failures++; return; }
    CHECK(pdk_gl2_begin(3, 2) == 1);
    const unsigned char rgba[2][3][4] = { { { 1, 0, 0, 0 }, { 2, 0, 0, 0 }, { 3, 0, 0, 0 } },
                                          { { 4, 0, 0, 0 }, { 5, 0, 0, 0 }, { 6, 0, 0, 0 } } };
    glPixelStorei(GL_UNPACK_ALIGNMENT, 8);
    CHECK(pdk_gl2_upload(rgba, 3, 2) == 1);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);       // the title's 0: the frame
    unsigned char px[4] = { 0 };
    glReadPixels(0, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    CHECK(px[0] == 4);
    glReadPixels(2, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    CHECK(px[0] == 6);
    glReadPixels(2, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    CHECK(px[0] == 3);
    CHECK(glGetError() == GL_NO_ERROR);
}

// Pixels from a thread with another context are not the frame's: refused.
static void upload_from_another_context(void)
{
    if (!egl_up()) { printf("  no GLES 2 context\n"); failures++; return; }
    CHECK(pdk_gl2_begin(4, 4) == 1);
    EGLDisplay d = eglGetCurrentDisplay();
    EGLSurface s = eglGetCurrentSurface(EGL_DRAW);
    EGLConfig c;
    EGLint id = 0, n = 0;
    eglQueryContext(d, eglGetCurrentContext(), EGL_CONFIG_ID, &id);
    const EGLint want[] = { EGL_CONFIG_ID, id, EGL_NONE };
    CHECK(eglChooseConfig(d, want, &c, 1, &n) && n == 1);
    const EGLint es2[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    EGLContext other = eglCreateContext(d, c, EGL_NO_CONTEXT, es2);
    CHECK(other != EGL_NO_CONTEXT && eglMakeCurrent(d, s, s, other));
    static const unsigned char rgba[4][4][4];
    CHECK(pdk_gl2_upload(rgba, 4, 4) == 0);
}

// A title's vertex array object is put aside while the frame is drawn, and
// left as it was. Mesa gives a GLES 3 context for a GLES 2 request.
static void vertex_array_kept(void)
{
    if (!egl_up()) { printf("  no GLES 2 context\n"); failures++; return; }
    void (*gen_vao)(GLsizei, GLuint *) = (void (*)(GLsizei, GLuint *))eglGetProcAddress("glGenVertexArrays");
    void (*bind_vao)(GLuint) = (void (*)(GLuint))eglGetProcAddress("glBindVertexArray");
    const char *version = (const char *)glGetString(GL_VERSION);
    if (!gen_vao || !bind_vao || !version || strncmp(version, "OpenGL ES 3", 11) != 0) {
        printf("  no GLES 3 context here (%s): nothing to check\n", version ? version : "-");
        return;
    }
    CHECK(pdk_gl2_begin(32, 48) == 1);
    fill(0, 0, 32, 48, 1.0f, 0.0f, 0.0f);
    GLuint vao, buf;
    gen_vao(1, &vao);
    bind_vao(vao);
    glGenBuffers(1, &buf);
    glBindBuffer(GL_ARRAY_BUFFER, buf);
    glVertexAttribPointer(0, 2, GL_SHORT, GL_FALSE, 4, (const void *)16);
    glEnableVertexAttribArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);

    pdk_gl2_present();

    unsigned char px[4];
    card_pixel(CARD_W / 2, CARD_H / 2, px);
    CHECK(is(px, 255, 0, 0));
    GLint v = -1;
    glGetIntegerv(0x85B5 /* VERTEX_ARRAY_BINDING */, &v);
    CHECK(v == (GLint)vao);
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &v);
    CHECK(v == (GLint)buf);
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_TYPE, &v);
    CHECK(v == GL_SHORT);
    void *ptr = NULL;
    glGetVertexAttribPointerv(0, GL_VERTEX_ATTRIB_ARRAY_POINTER, &ptr);
    CHECK(ptr == (void *)16);
    bind_vao(0);                                    // the default one: untouched too
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &v);
    CHECK(v == 0);
    CHECK(glGetError() == GL_NO_ERROR);
}

// Before pdk_gl2_begin a title's framebuffer 0 is the card, and presenting
// draws nothing.
static void inert(void)
{
    if (!egl_up()) { printf("  no GLES 2 context\n"); failures++; return; }
    GLuint fb;
    glGenFramebuffers(1, &fb);
    glBindFramebuffer(GL_FRAMEBUFFER, fb);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    GLint v = -1;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &v);
    CHECK(v == 0);
    glClearColor(0.0f, 0.0f, 1.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    pdk_gl2_present();
    unsigned char px[4];
    glReadPixels(CARD_W / 2, CARD_H / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    CHECK(is(px, 0, 0, 255));
    int fx, fy;
    CHECK(pdk_gl2_map_point(1, 1, &fx, &fy) == 0);
}

// A mode the frame cannot be: none, and the card is left the title's.
static void bad_sizes_refused(void)
{
    if (!egl_up()) { printf("  no GLES 2 context\n"); failures++; return; }
    CHECK(pdk_gl2_begin(0, 48) == 0);
    CHECK(pdk_gl2_begin(32, -1) == 0);
    CHECK(pdk_gl2_begin(4097, 48) == 0);
    CHECK(glGetError() == GL_NO_ERROR);         // nothing asked of GL
    setenv("PDK_GL_NO_OFFSCREEN", "1", 1);
    CHECK(pdk_gl2_begin(32, 48) == 0);
    unsetenv("PDK_GL_NO_OFFSCREEN");
    GLint v = -1;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &v);
    CHECK(v == 0);
}

// An ATC texture, which Mesa refuses, is decoded and uploaded as RGBA: one
// 4x4 block, alpha 0xff, colour 0 red (RGB555), every index 0.
static void atc_texture_decoded(void)
{
    if (!egl_up()) { printf("  no GLES 2 context\n"); failures++; return; }
    static const unsigned char blk[16] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
                                           0x00, 0x7c, 0x1f, 0x00, 0, 0, 0, 0 };
    GLuint tex, fb;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glCompressedTexImage2D(GL_TEXTURE_2D, 0, 0x8C93 /* ATC_RGBA_EXPLICIT_ALPHA_AMD */,
                           4, 4, 0, sizeof(blk), blk);
    CHECK(glGetError() == GL_NO_ERROR);
    glGenFramebuffers(1, &fb);
    glBindFramebuffer(GL_FRAMEBUFFER, fb);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    unsigned char px[4] = { 0, 0, 0, 0 };
    glReadPixels(2, 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    CHECK(is(px, 255, 0, 0));
    // a format Mesa has goes to Mesa as it is: ETC1 is taken, and one of the
    // wrong size gets Mesa's own answer
    static const unsigned char etc1[8] = { 0 };
    glCompressedTexImage2D(GL_TEXTURE_2D, 0, 0x8D64 /* ETC1_RGB8_OES */, 4, 4, 0, sizeof(etc1), etc1);
    CHECK(glGetError() == GL_NO_ERROR);
    glCompressedTexImage2D(GL_TEXTURE_2D, 0, 0x8D64, 4, 4, 0, sizeof(etc1) - 1, etc1);
    CHECK(glGetError() == GL_INVALID_VALUE);
}

// GL_EXTENSIONS names the formats decoded, as the Palm GPUs did, once each.
static void extensions_named(void)
{
    if (!egl_up()) { printf("  no GLES 2 context\n"); failures++; return; }
    const char *e = (const char *)glGetString(GL_EXTENSIONS);
    CHECK(e && strstr(e, "GL_IMG_texture_compression_pvrtc"));
    CHECK(e && strstr(e, "GL_AMD_compressed_ATC_texture"));
    CHECK(e && glGetString(GL_EXTENSIONS) == (const GLubyte *)e);   // the same copy
    const char *v = (const char *)glGetString(GL_VERSION);
    CHECK(v && strncmp(v, "OpenGL ES", 9) == 0 && !strstr(v, "_texture"));  // others untouched
}

// A shader with text after #endif, as N.O.V.A. 2's, compiles, given in
// pieces with and without lengths; one Mesa refuses for its own reasons is
// still refused, and a shader with nothing to change goes as it was given.
static GLint compiles(GLsizei count, const char *const *src, const GLint *len)
{
    GLuint sh = glCreateShader(GL_FRAGMENT_SHADER);
    glShaderSource(sh, count, src, len);
    glCompileShader(sh);
    GLint ok = 0;
    glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    glDeleteShader(sh);
    return ok;
}

static void shader_text_after_endif(void)
{
    if (!egl_up()) { printf("  no GLES 2 context\n"); failures++; return; }
    const char *nova2[] = {
        "#if GL_ES && !defined(GL_OES_texture_3D)\n#define T 0\n#endif]\n",
        "precision mediump float;\nvoid main() { gl_FragColor = vec4(1.0); }\n" };
    CHECK(compiles(2, nova2, NULL));
    // the ']' inside the length given, and a piece whose length ends before
    // a line Mesa would refuse
    const char piece[] = "#ifdef GL_ES\n#else X\n#endif]\n}}}}";
    const char *cut[] = { piece, nova2[1] };
    const GLint len[] = { (GLint)sizeof(piece) - 1 - 4, -1 };
    CHECK(compiles(2, cut, len));
    const char *broken[] = { "#endif]\nvoid main() { gl_FragColor = vec4(1.0) }\n" };
    CHECK(!compiles(1, broken, NULL));                               // its own error stays
    const char *fine[] = { "precision mediump float;\n", "void main() { gl_FragColor = vec4(0.5); }\n" };
    CHECK(compiles(2, fine, NULL));
    GLuint sh = glCreateShader(GL_FRAGMENT_SHADER);
    glShaderSource(sh, 2, fine, NULL);
    GLint n = 0;
    glGetShaderiv(sh, GL_SHADER_SOURCE_LENGTH, &n);
    CHECK(n == (GLint)(strlen(fine[0]) + strlen(fine[1]) + 1));
    glShaderSource(sh, 0, fine, NULL);                                // Mesa's answers to these
    glShaderSource(sh, 1, NULL, NULL);
    glDeleteShader(sh);
    while (glGetError() != GL_NO_ERROR) {}
}

// The frame takes none of the names a title is given or chooses for itself:
// the title's glGen* start at 1, as with no frame, and a title that binds
// texture names it never generated (Unity 4's GLES 2 player does) and makes
// small images of them leaves the frame whole.
static void titles_own_names(void)
{
    if (!egl_up()) { printf("  no GLES 2 context\n"); failures++; return; }
    CHECK(pdk_gl2_begin(48, 32) == 1);
    GLuint tex = 0, fb = 0, rb = 0;
    glGenTextures(1, &tex);
    glGenFramebuffers(1, &fb);
    glGenRenderbuffers(1, &rb);
    CHECK(tex == 1 && fb == 1 && rb == 1);
    glDeleteTextures(1, &tex);
    glDeleteFramebuffers(1, &fb);
    glDeleteRenderbuffers(1, &rb);
    static const unsigned char tiny[4 * 4 * 4];
    for (GLuint name = 1; name <= 3; name++) {
        glBindTexture(GL_TEXTURE_2D, name);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, tiny);
    }
    glBindTexture(GL_TEXTURE_2D, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);       // the frame, all of it
    fill(0, 0, 24, 16, 1.0f, 0.0f, 0.0f);       // as in turned()
    fill(0, 16, 24, 16, 0.0f, 1.0f, 0.0f);
    fill(24, 0, 24, 16, 0.0f, 0.0f, 1.0f);
    fill(24, 16, 24, 16, 1.0f, 1.0f, 1.0f);
    pdk_gl2_present();
    unsigned char px[4];
    card_pixel(16, 100, px);
    CHECK(is(px, 255, 0, 0));
    card_pixel(48, 100, px);
    CHECK(is(px, 0, 255, 0));
    card_pixel(16, 28, px);
    CHECK(is(px, 0, 0, 255));
    card_pixel(48, 28, px);
    CHECK(is(px, 255, 255, 255));
    CHECK(glGetError() == GL_NO_ERROR);
}

static int run(const char *name, void (*fn)(void))
{
    fflush(stdout);
    pid_t p = fork();
    if (p == 0) { fn(); fflush(stdout); _exit(failures ? 1 : 0); }
    int st = 0;
    waitpid(p, &st, 0);
    const int ok = WIFEXITED(st) && WEXITSTATUS(st) == 0;
    printf("%s %s\n", ok ? "ok  " : "FAIL", name);
    return ok ? 0 : 1;
}

int main(void)
{
    setenv("LIBGL_ALWAYS_SOFTWARE", "1", 1);
    int bad = 0;
    bad += run("frame presented opaque, state kept, touch mapped", upright);
    bad += run("landscape frame turned on the upright card", turned);
    bad += run("a software frame uploaded and turned", uploaded);
    bad += run("portrait frame held button-left, square card: top to the right", square_top_right);
    bad += run("portrait frame held button-right, square card: top to the left", square_top_left);
    bad += run("portrait frame on a landscape card: turned", landscape_card);
    bad += run("portrait frame held upright, square card: upright", square_upright);
    bad += run("a frame's rows whatever the title's alignment", uploaded_whatever_the_alignment);
    bad += run("no upload from another context", upload_from_another_context);
    bad += run("a title's vertex array object kept", vertex_array_kept);
    bad += run("nothing changes before begin", inert);
    bad += run("bad sizes refused", bad_sizes_refused);
    bad += run("an ATC texture decoded", atc_texture_decoded);
    bad += run("decoded formats named in GL_EXTENSIONS", extensions_named);
    bad += run("a title's own texture names leave the frame whole", titles_own_names);
    bad += run("a shader with text after #endif compiles", shader_text_after_endif);
    printf(bad ? "%d failed\n" : "all passed\n", bad);
    return bad ? 1 : 0;
}
