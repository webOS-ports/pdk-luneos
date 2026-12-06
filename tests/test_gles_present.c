// Host tests for the present step of src/gles_oes_shim.c, on a real GLES 1.1:
// Mesa's llvmpipe, with an RGBA pbuffer standing in for the card so its alpha
// can be read back. A title's frame comes out on the card opaque whatever alpha
// the title left in it and whatever its current colour, and the title's texture
// environment is as it left it. Each case runs in a child of its own, as the shim keeps
// its frame in statics.
//
// Debian and Ubuntu build Mesa without GLES 1, so the Makefile runs this
// through the loader and libraries of the Yocto x86-64 build (YOCTO_X86).
//
//   make test YOCTO_X86=<tmp>/sysroots-components/corei7-64

#define GL_GLEXT_PROTOTYPES  // glBindFramebufferOES, which the shim defines
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES/gl.h>
#include <GLES/glext.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

// the shim's
int pdk_gl_begin(int w, int h);
void pdk_gl_present(void);

#define CARD_W 64
#define CARD_H 128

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
    const EGLint want[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES_BIT,
                            EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
                            EGL_NONE };
    EGLConfig c;
    EGLint n = 0;
    if (!eglChooseConfig(d, want, &c, 1, &n) || n < 1) return 0;
    const EGLint size[] = { EGL_WIDTH, CARD_W, EGL_HEIGHT, CARD_H, EGL_NONE };
    EGLSurface s = eglCreatePbufferSurface(d, c, size);
    eglBindAPI(EGL_OPENGL_ES_API);
    const EGLint es1[] = { EGL_CONTEXT_CLIENT_VERSION, 1, EGL_NONE };
    EGLContext x = eglCreateContext(d, c, EGL_NO_CONTEXT, es1);
    return s != EGL_NO_SURFACE && x != EGL_NO_CONTEXT && eglMakeCurrent(d, s, s, x);
}

// libEGL's own eglGetProcAddress, past the shim's
static void *egl_proc(const char *name)
{
    void *egl = dlopen("libEGL.so.1", RTLD_LAZY | RTLD_NOLOAD);
    void *(*get)(const char *) = NULL;
    void *p = egl ? dlsym(egl, "eglGetProcAddress") : NULL;
    memcpy(&get, &p, sizeof(get));
    void *r = get ? get(name) : NULL;
    if (egl) dlclose(egl);
    return r;
}

// the card's pixel, read past the shim, which gives the title its frame as fb 0
static void card_pixel(int x, int y, unsigned char px[4])
{
    PFNGLBINDFRAMEBUFFEROESPROC bind = NULL;
    void *p = egl_proc("glBindFramebufferOES");
    memcpy(&bind, &p, sizeof(bind));
    GLint was = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING_OES, &was);  // as the title sees it
    bind(GL_FRAMEBUFFER_OES, 0);
    glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    glBindFramebufferOES(GL_FRAMEBUFFER_OES, (GLuint)was);  // through the shim again
}

// A title draws its frame w x h in red with alpha 0, with its own texture
// environment and colour set, and the shim presents it.
static void frame_case(int w, int h)
{
    if (!egl_up()) { printf("  no GLES 1.1 context\n"); failures++; return; }
    CHECK(pdk_gl_begin(w, h) == 1);

    glClearColor(1.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB, GL_ADD);
    glTexEnvi(GL_TEXTURE_ENV, GL_SRC0_ALPHA, GL_CONSTANT);
    glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND0_RGB, GL_ONE_MINUS_SRC_COLOR);
    const float env_colour[4] = { 0.125f, 0.25f, 0.375f, 0.5f };
    glTexEnvfv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR, env_colour);
    glColor4f(0.25f, 0.5f, 0.75f, 0.5f);
    glColorMask(1, 1, 1, 0);

    pdk_gl_present();

    unsigned char px[4];
    card_pixel(CARD_W / 2, CARD_H / 2, px);
    CHECK(px[0] == 255 && px[1] == 0 && px[2] == 0);
    CHECK(px[3] == 255);  // opaque, although the frame's alpha is 0
    if (px[3] != 255 || px[0] != 255)
        printf("  centre of card %u,%u,%u,%u\n", px[0], px[1], px[2], px[3]);

    GLint v = 0;
    glGetTexEnviv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, &v);
    CHECK(v == GL_MODULATE);
    glGetTexEnviv(GL_TEXTURE_ENV, GL_COMBINE_RGB, &v);
    CHECK(v == GL_ADD);
    glGetTexEnviv(GL_TEXTURE_ENV, GL_SRC0_ALPHA, &v);
    CHECK(v == GL_CONSTANT);
    glGetTexEnviv(GL_TEXTURE_ENV, GL_OPERAND0_RGB, &v);
    CHECK(v == GL_ONE_MINUS_SRC_COLOR);
    glGetTexEnviv(GL_TEXTURE_ENV, GL_COMBINE_ALPHA, &v);
    CHECK(v == GL_MODULATE);  // GLES 1.1's initial value, untouched by the title
    float c[4] = { 0, 0, 0, 0 };
    glGetFloatv(GL_CURRENT_COLOR, c);
    CHECK(c[0] == 0.25f && c[1] == 0.5f && c[2] == 0.75f && c[3] == 0.5f);
    glGetTexEnvfv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR, c);
    CHECK(c[0] == 0.125f && c[1] == 0.25f && c[2] == 0.375f && c[3] == 0.5f);
    GLboolean m[4] = { 0, 0, 0, 1 };
    glGetBooleanv(GL_COLOR_WRITEMASK, m);
    CHECK(m[0] && m[1] && m[2] && !m[3]);
    GLint fb = -1;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING_OES, &fb);
    CHECK(fb == 0);  // the title still sees its own frame as fb 0
    CHECK(glGetError() == GL_NO_ERROR);
}

// A title that binds framebuffer 0 through eglGetProcAddress's
// glBindFramebufferOES (apkenv) draws into the frame too, not onto the card
// under it; the other names are libEGL's.
static void bind_from_proc(void)
{
    if (!egl_up()) { printf("  no GLES 1.1 context\n"); failures++; return; }
    CHECK(pdk_gl_begin(32, 48) == 1);
    glClearColor(0.0f, 0.0f, 1.0f, 1.0f);    // the frame blue
    glClear(GL_COLOR_BUFFER_BIT);

    PFNGLBINDFRAMEBUFFEROESPROC bind =
        (PFNGLBINDFRAMEBUFFEROESPROC)eglGetProcAddress("glBindFramebufferOES");
    CHECK(bind != NULL);
    if (!bind) return;
    bind(GL_FRAMEBUFFER_OES, 0);
    glClearColor(1.0f, 0.0f, 0.0f, 1.0f);    // framebuffer 0 red, as the title has it
    glClear(GL_COLOR_BUFFER_BIT);
    pdk_gl_present();

    unsigned char px[4];
    card_pixel(CARD_W / 2, CARD_H / 2, px);
    CHECK(px[0] == 255 && px[1] == 0 && px[2] == 0);
    if (px[0] != 255 || px[2] != 0)
        printf("  centre of card %u,%u,%u,%u\n", px[0], px[1], px[2], px[3]);
    CHECK(eglGetProcAddress("glOrthof") == egl_proc("glOrthof"));
    CHECK(eglGetProcAddress("glGenFramebuffersOES") == egl_proc("glGenFramebuffersOES"));
    CHECK(eglGetProcAddress(NULL) == NULL);
    CHECK(glGetError() == GL_NO_ERROR);
}

// A title that presents with a framebuffer of its own bound draws on into it.
static void own_fb_kept(void)
{
    if (!egl_up()) { printf("  no GLES 1.1 context\n"); failures++; return; }
    CHECK(pdk_gl_begin(32, 48) == 1);
    GLuint tex = 0, fb = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glGenFramebuffersOES(1, &fb);
    glBindFramebufferOES(GL_FRAMEBUFFER_OES, fb);
    glFramebufferTexture2DOES(GL_FRAMEBUFFER_OES, GL_COLOR_ATTACHMENT0_OES, GL_TEXTURE_2D, tex, 0);
    CHECK(glCheckFramebufferStatusOES(GL_FRAMEBUFFER_OES) == GL_FRAMEBUFFER_COMPLETE_OES);
    pdk_gl_present();
    GLint bound = -1;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING_OES, &bound);
    CHECK(bound == (GLint)fb);
    glBindFramebufferOES(GL_FRAMEBUFFER_OES, 0);    // and its framebuffer 0 is the frame again
    pdk_gl_present();
    glGetIntegerv(GL_FRAMEBUFFER_BINDING_OES, &bound);
    CHECK(bound == 0);
    CHECK(glGetError() == GL_NO_ERROR);
}

// A title that names its textures itself, as GLQuake does: it binds 1, 2, 3 ...
// without glGenTextures and fills each. None of them is the frame it draws into.
static void own_texture_names(void)
{
    if (!egl_up()) { printf("  no GLES 1.1 context\n"); failures++; return; }
    CHECK(pdk_gl_begin(32, 48) == 1);
    const unsigned char white[4 * 4 * 4] = { 0 };
    for (GLuint t = 1; t <= 8; t++) {
        glBindTexture(GL_TEXTURE_2D, t);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    }
    glBindTexture(GL_TEXTURE_2D, 0);
    CHECK(glCheckFramebufferStatusOES(GL_FRAMEBUFFER_OES) == GL_FRAMEBUFFER_COMPLETE_OES);
    glClearColor(1.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    CHECK(glGetError() == GL_NO_ERROR);

    pdk_gl_present();

    unsigned char px[4];
    card_pixel(CARD_W / 2, CARD_H / 2, px);
    CHECK(px[0] == 255 && px[1] == 0 && px[2] == 0);
    if (px[0] != 255 || px[1] != 0)
        printf("  centre of card %u,%u,%u,%u\n", px[0], px[1], px[2], px[3]);
    // and the names a title then asks for are its own too
    GLuint t = 0;
    glGenTextures(1, &t);
    CHECK(t == 9);  // the next after its own, as without the frame
    glBindTexture(GL_TEXTURE_2D, t);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glBindTexture(GL_TEXTURE_2D, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    pdk_gl_present();
    card_pixel(CARD_W / 2, CARD_H / 2, px);
    CHECK(px[0] == 255 && px[1] == 0 && px[2] == 0);
}

// A title that already has a texture of the frame's name keeps it, and the frame
// takes another.
static void frame_name_taken(void)
{
    if (!egl_up()) { printf("  no GLES 1.1 context\n"); failures++; return; }
    const unsigned char black[4 * 4 * 4] = { 0 };
    glBindTexture(GL_TEXTURE_2D, 0xFFFFFFFEu);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, black);
    glBindTexture(GL_TEXTURE_2D, 0);
    CHECK(pdk_gl_begin(32, 48) == 1);
    glBindTexture(GL_TEXTURE_2D, 0xFFFFFFFEu);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, black);
    glBindTexture(GL_TEXTURE_2D, 0);
    CHECK(glCheckFramebufferStatusOES(GL_FRAMEBUFFER_OES) == GL_FRAMEBUFFER_COMPLETE_OES);
    glClearColor(1.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    pdk_gl_present();
    unsigned char px[4];
    card_pixel(CARD_W / 2, CARD_H / 2, px);
    CHECK(px[0] == 255 && px[1] == 0 && px[2] == 0);
    CHECK(glGetError() == GL_NO_ERROR);
}

static void upright(void) { frame_case(32, 48); }    // drawn with glDrawTexiOES
static void turned(void)  { frame_case(48, 32); }    // landscape: drawn as a turned quad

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
    bad += run("frame with alpha 0 presented opaque, upright", upright);
    bad += run("frame with alpha 0 presented opaque, turned", turned);
    bad += run("framebuffer 0 bound through eglGetProcAddress is the frame", bind_from_proc);
    bad += run("a title's own framebuffer still bound after the present", own_fb_kept);
    bad += run("a title naming its own textures 1, 2, 3 ... leaves the frame alone", own_texture_names);
    bad += run("a title holding the frame's texture name keeps it", frame_name_taken);
    printf(bad ? "%d failed\n" : "all passed\n", bad);
    return bad ? 1 : 0;
}
