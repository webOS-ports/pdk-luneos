// Host tests for src/glsl_fixup.c: text after #endif and #else, which the Palm
// GPUs' compilers ignored and Mesa's glcpp refuses, taken out of a shader.
//
//   make test

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/glsl_fixup.h"

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; \
    printf("  CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

// The source fixed as want (NULL: left alone), its length kept.
static int fixes(const char *src, const char *want)
{
    char *got = glsl_fixup(src, strlen(src));
    int ok = want ? got && strlen(got) == strlen(src) && strcmp(got, want) == 0 : got == NULL;
    if (!ok)
        printf("    \"%s\" -> \"%s\", want \"%s\"\n", src, got ? got : "(left)", want ? want : "(left)");
    free(got);
    return ok;
}

// N.O.V.A. 2's texture shader, as far as its error
static void nova2(void)
{
    const char *src =
        "#ifndef TEXTURE_TYPE\n"
        "#    define TEXTURE_TYPE TEXTURE_2D\n"
        "#endif\n"
        "\n"
        "#if GL_ES && TEXTURE_TYPE == TEXTURE_3D && !defined(GL_OES_texture_3D)\n"
        "#   undef TEXTURE_TYPE\n"
        "#   define TEXTURE_TYPE TEXTURE_2D\n"
        "#endif]\n"
        "\n"
        "#if TEXTURE_TYPE == TEXTURE_3D\n";
    char *want = strdup(src);
    char *bracket = want ? strchr(want, ']') : NULL;
    CHECK(bracket != NULL);
    if (!bracket) {
        free(want);
        return;
    }
    *bracket = ' ';
    CHECK(fixes(src, want));
    free(want);
}

static void after_endif_and_else(void)
{
    CHECK(fixes("#else]\n", "#else \n"));
    CHECK(fixes("#endif X\n", "#endif  \n"));
    CHECK(fixes("#endif FOO_H BAR\n", "#endif" "          " "\n"));
    CHECK(fixes("  #  endif ]\nx", "  #  endif  \nx"));            // blanks around the #
    CHECK(fixes("\t#\tendif]\n", "\t#\tendif \n"));
    CHECK(fixes("#endif]", "#endif "));                             // the last line, no newline
    CHECK(fixes("#endif]\r\n", "#endif \r\n"));                     // CRLF
    CHECK(fixes("a\n#endif]\n#else;\n", "a\n#endif \n#else \n"));   // each line
}

static void comments_stay(void)
{
    CHECK(fixes("#endif ] // TEXTURE\n", "#endif   // TEXTURE\n"));
    CHECK(fixes("#endif ] /* TEXTURE\n */\n", "#endif   /* TEXTURE\n */\n"));
    CHECK(fixes("/*\n#endif ] */\n", "/*\n#endif   */\n"));         // in a comment, its end kept
}

static void left_alone(void)
{
    CHECK(fixes("", NULL));
    CHECK(fixes("#endif\n#else\n", NULL));
    CHECK(fixes("#endif   \t\n", NULL));
    CHECK(fixes("#endif // done\n", NULL));
    CHECK(fixes("#endif /* done */\n", NULL));
    CHECK(fixes("#endiffy]\n#elsewhere]\n", NULL));                 // other words
    CHECK(fixes("#elif X\n#ifdef X]\n#if X\n", NULL));              // other directives
    CHECK(fixes("x = 1; #endif]\n", NULL));                         // not a directive
    CHECK(fixes("#endif ] \\\nX\n", NULL));                         // continued: left to the compiler
    CHECK(fixes("#endif ] \\\r\nX\n", NULL));
    CHECK(glsl_fixup(NULL, 4) == NULL);
    CHECK(glsl_fixup("#endif]", (size_t)-1) == NULL);              // a length with no room for a NUL
}

// Only the len bytes given are read: a source that is not NUL-terminated.
static void only_len(void)
{
    char src[8];
    memcpy(src, "#endif]X", 8);
    char *got = glsl_fixup(src, 7);
    CHECK(got && memcmp(got, "#endif \0", 8) == 0);
    free(got);
    got = glsl_fixup(src, 6);
    CHECK(got == NULL);
    // a directive cut short at the end: nothing past it read (ASan, valgrind)
    static const char *const cut[] = { "#endi", "#els", "  #" };
    for (size_t i = 0; i < sizeof(cut) / sizeof(cut[0]); i++) {
        const size_t n = strlen(cut[i]);
        char *h = malloc(n);
        CHECK(h != NULL);
        if (!h)
            continue;
        memcpy(h, cut[i], n);
        CHECK(glsl_fixup(h, n) == NULL);
        free(h);
    }
}

static int run(const char *name, void (*fn)(void))
{
    failures = 0;
    fn();
    printf("%s %s\n", failures ? "FAIL" : "ok  ", name);
    return failures ? 1 : 0;
}

int main(void)
{
    int bad = 0;
    bad += run("N.O.V.A. 2's #endif] fixed", nova2);
    bad += run("text after #endif and #else taken out, lines and columns kept", after_endif_and_else);
    bad += run("a comment after them stays", comments_stay);
    bad += run("what needs nothing is left alone", left_alone);
    bad += run("only the length given is read", only_len);
    printf(bad ? "%d failed\n" : "all passed\n", bad);
    return bad ? 1 : 0;
}
