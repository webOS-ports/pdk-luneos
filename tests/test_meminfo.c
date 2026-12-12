// Host tests for src/meminfo.c: fopen("/proc/meminfo") as a 1 GB device's.
// The source is included so the real figures can come from a fixture file.

#include "../src/meminfo.c"

#include <limits.h>
#include <unistd.h>

static int fails;
#define CHECK(w, c) do { int ok_ = (c); printf("[ %s ] %s\n", ok_ ? " OK " : "FAIL", w); if (!ok_) fails++; } while (0)

// The Q25's, trimmed.
static const char q25[] =
    "MemTotal:       12054792 kB\n"
    "MemFree:         2951132 kB\n"
    "MemAvailable:    9495532 kB\n"
    "Buffers:          123456 kB\n"
    "Cached:          5000000 kB\n"
    "SwapTotal:       4194300 kB\n"
    "VmallocTotal:   262930368 kB\n"
    "HugePages_Total:       0\n"
    "Hugepagesize:       2048 kB\n";

static const char touchpad[] =
    "MemTotal:         901388 kB\n"
    "MemFree:          100000 kB\n";

static char fixture[64];

static void write_fixture(const char *text)
{
    FILE *f = next_fopen("fopen")(fixture, "w");
    if (!f || fputs(text, f) < 0 || fclose(f))
        abort();
}

static char got[16384];

// What fopen() of path gives, read through, in got.
static int read_through(FILE *(*open)(const char *, const char *), const char *path)
{
    FILE *f = open(path, "r");
    if (!f)
        return 0;
    size_t n = fread(got, 1, sizeof(got) - 1, f);
    got[n] = '\0';
    fclose(f);
    return 1;
}

static long long field(const char *key)
{
    char want[64];
    snprintf(want, sizeof(want), "\n%s:", key);
    char text[sizeof(got) + 1] = "\n";
    strcat(text, got);
    const char *p = strstr(text, want);
    return p ? strtoll(p + strlen(want), NULL, 10) : -1;
}

// What Marmalade's loader works out: kB to bytes in a signed 32-bit int.
static int fits_int_bytes(long long kb)
{
    return kb >= 0 && kb * 1024 <= INT_MAX;
}

int main(void)
{
    snprintf(fixture, sizeof(fixture), "meminfo-test-%d", (int)getpid());
    meminfo_source = fixture;
    unsetenv("PDK_REAL_MEMINFO");

    write_fixture(q25);
    CHECK("12 GB: read", read_through(fopen, "/proc/meminfo"));
    CHECK("12 GB: MemTotal is 1 GB", field("MemTotal") == 1048576);
    CHECK("12 GB: MemFree scaled", field("MemFree") == 2951132LL * 1048576 / 12054792);
    CHECK("12 GB: MemFree fits an int in bytes", fits_int_bytes(field("MemFree")));
    CHECK("12 GB: every figure fits", fits_int_bytes(field("MemAvailable")) &&
          fits_int_bytes(field("Cached")) && fits_int_bytes(field("SwapTotal")) &&
          fits_int_bytes(field("VmallocTotal")));
    CHECK("12 GB: free + buffers + cached within the total",
          field("MemFree") + field("Buffers") + field("Cached") <= field("MemTotal"));
    CHECK("12 GB: VmallocTotal capped", field("VmallocTotal") == 1048576);
    CHECK("12 GB: lines without kB kept", strstr(got, "HugePages_Total:       0\n") != NULL);
    CHECK("12 GB: page size scaled down, not dropped", field("Hugepagesize") >= 0);
    CHECK("12 GB: same lines in the same order",
          strstr(got, "MemTotal:") == got && strstr(got, "MemFree:") < strstr(got, "Cached:"));

    CHECK("fopen64 too", read_through(fopen64, "/proc/meminfo") && field("MemTotal") == 1048576);

    // The host's own MemTotal, read past the shim.
    long long host_total = -1;
    {
        FILE *f = next_fopen("fopen")("/proc/meminfo", "r");
        if (f) {
            size_t n = fread(got, 1, sizeof(got) - 1, f);
            got[n] = '\0';
            fclose(f);
            host_total = field("MemTotal");
        }
    }

    setenv("PDK_REAL_MEMINFO", "1", 1);
    CHECK("PDK_REAL_MEMINFO: the real file", read_through(fopen, "/proc/meminfo") &&
          field("MemTotal") == host_total && host_total > 0);
    unsetenv("PDK_REAL_MEMINFO");

    write_fixture(touchpad);
    CHECK("1 GB device: the real file", read_through(fopen, "/proc/meminfo") &&
          field("MemTotal") == host_total);

    CHECK("other files untouched", read_through(fopen, fixture) && !strcmp(got, touchpad));

    unlink(fixture);
    printf("%s\n", fails ? "FAILED" : "all passed");
    return fails ? 1 : 0;
}
