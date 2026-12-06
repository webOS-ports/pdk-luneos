// A PDK plugin for tests/test_hybridd.py, on the real libpdl bridge
// (src/pdl_js.c). Registers:
//   echo  a b ...   -> "a|b|..."
//   boom            -> exception "boom"
//   slow  <ms>      -> sleeps, then "slept"
//   callme f a ...  -> PDL_CallJS(f, a ...), then "called"
//   argv            -> its own arguments after argv[0], "|"-joined
//   env   NAME      -> getenv(NAME) or "(unset)"
//   bytes           -> "\xff" and "\xc3\xa9", a quote, a backslash, a newline
//   badutf          -> UTF-8 that is not, each kind
//   quit            -> exits
// With FAKE_DELAY_MS set it waits that long before PDL_JSRegistrationComplete.
#define _GNU_SOURCE
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

typedef int PDL_bool;
typedef struct PDL_JSParameters PDL_JSParameters;
int PDL_RegisterJSHandler(const char *, PDL_bool (*)(PDL_JSParameters *));
int PDL_JSRegistrationComplete(void);
int PDL_GetNumJSParams(PDL_JSParameters *);
const char *PDL_GetJSParamString(PDL_JSParameters *, int);
int PDL_GetJSParamInt(PDL_JSParameters *, int);
int PDL_JSReply(PDL_JSParameters *, const char *);
int PDL_JSException(PDL_JSParameters *, const char *);
int PDL_CallJS(const char *, const char **, int);

static volatile int quit;
static int g_argc;
static char **g_argv;

int SDL_PushEvent(void *e) { if (*(unsigned char *)e == 12) quit = 1; return 0; }

static void msleep(int ms) { struct timespec t = { ms / 1000, (long)(ms % 1000) * 1000000L }; nanosleep(&t, NULL); }

static PDL_bool join(PDL_JSParameters *p)
{
    static char out[65536];
    size_t at = 0;
    out[0] = 0;
    for (int i = 0; i < PDL_GetNumJSParams(p); i++)
        at += (size_t)snprintf(out + at, sizeof(out) - at, "%s%s", i ? "|" : "", PDL_GetJSParamString(p, i));
    PDL_JSReply(p, out);
    return 1;
}
static PDL_bool boom(PDL_JSParameters *p) { PDL_JSException(p, "boom"); return 1; }
static PDL_bool slow(PDL_JSParameters *p) { msleep(PDL_GetJSParamInt(p, 0)); PDL_JSReply(p, "slept"); return 1; }
static PDL_bool callme(PDL_JSParameters *p)
{
    const char *a[16];
    int n = PDL_GetNumJSParams(p) - 1;
    for (int i = 0; i < n && i < 16; i++) a[i] = PDL_GetJSParamString(p, i + 1);
    PDL_CallJS(PDL_GetJSParamString(p, 0), a, n);
    PDL_JSReply(p, "called");
    return 1;
}
static PDL_bool args(PDL_JSParameters *p)
{
    static char out[4096];
    size_t at = 0;
    out[0] = 0;
    for (int i = 1; i < g_argc; i++)
        at += (size_t)snprintf(out + at, sizeof(out) - at, "%s%s", i > 1 ? "|" : "", g_argv[i]);
    PDL_JSReply(p, out);
    return 1;
}
static PDL_bool env(PDL_JSParameters *p)
{
    const char *v = getenv(PDL_GetJSParamString(p, 0));
    PDL_JSReply(p, v ? v : "(unset)");
    return 1;
}
static PDL_bool bytes(PDL_JSParameters *p) { PDL_JSReply(p, "\xff|\xc3\xa9|\"|\\|\n"); return 1; }
// a lone continuation byte, an overlong NUL, a surrogate, past U+10FFFF, an
// overlong three-byte form, a good euro sign, and a sequence cut short
static PDL_bool badutf(PDL_JSParameters *p)
{
    PDL_JSReply(p, "\x80|\xc0\x80|\xed\xa0\x80|\xf4\x90\x80\x80|\xe0\x80\x80|\xe2\x82\xac|\xe2\x82");
    return 1;
}
static PDL_bool die(PDL_JSParameters *p) { (void)p; _exit(0); }

int main(int argc, char **argv)
{
    g_argc = argc;
    g_argv = argv;
    PDL_RegisterJSHandler("echo", join);
    PDL_RegisterJSHandler("boom", boom);
    PDL_RegisterJSHandler("slow", slow);
    PDL_RegisterJSHandler("callme", callme);
    PDL_RegisterJSHandler("argv", args);
    PDL_RegisterJSHandler("env", env);
    PDL_RegisterJSHandler("bytes", bytes);
    PDL_RegisterJSHandler("badutf", badutf);
    PDL_RegisterJSHandler("quit", die);
    const char *d = getenv("FAKE_DELAY_MS");
    if (d) msleep(atoi(d));
    if (PDL_JSRegistrationComplete() != 0) return 3;
    while (!quit) msleep(20);
    return 0;
}
