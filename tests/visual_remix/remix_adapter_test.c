/*
 * The Visual Remix adapter (runner/cyc/cyc_remix.c) against a real
 * recomp-remix-api implementation:
 *   RRMX_TEST_CORE=0  the public stub (what a default opted-in build links)
 *   RRMX_TEST_CORE=1  the public sample core
 *   RRMX_TEST_CORE=2  a core supplied through RECOMP_REMIX_CORE_DIR
 */
#include "cyc_remix.h"

#include "recomp_remix_api.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_failures;
#define CHECK(cond) do { if (!(cond)) { ++g_failures; printf("FAIL %d: %s\n", __LINE__, #cond); } } while (0)

static const char *kStderrFile = "visual_remix_adapter_stderr_" RRMX_TEST_CORE_NAME ".txt";
static char g_log[16384];
static const char *stderr_text(void)
{
    fflush(stderr);
    FILE *f = fopen(kStderrFile, "rb");
    size_t n = f ? fread(g_log, 1, sizeof g_log - 1, f) : 0;
    if (f) fclose(f);
    g_log[n] = 0;
    return g_log;
}
static int count_of(const char *text, const char *what)
{
    int n = 0;
    for (const char *at = strstr(text, what); at; at = strstr(at + 1, what)) ++n;
    return n;
}

#define EXAMPLES RRMX_TEST_EXAMPLES_DIR
#define SAMPLE_PACK EXAMPLES "/sample-remix-pack"
#define GAME_ID "example-game-us"

enum { W = 256, H = 240 };
static uint32_t g_picture[W * H], g_original[W * H], g_first[4 * W * 4 * H], g_wide[512 * H];

int main(void)
{
    if (!freopen(kStderrFile, "w", stderr)) return 2;
    for (size_t i = 0; i < W * H; ++i) g_picture[i] = 0xFF000000u | (uint32_t)((i * 7u + (i >> 5)) & 0xFFFFFFu);
    memcpy(g_original, g_picture, sizeof g_original);
    int w = 9, h = 9;

    /* Nothing enabled: one null check, no output, no log line, no core call. */
    CHECK(!cyc_remix_active());
    CHECK(cyc_remix_process(g_picture, W, H, false, &w, &h) == NULL);
    CHECK(w == 9 && h == 9);
    cyc_remix_shutdown();                     /* harmless when idle */
    CHECK(stderr_text()[0] == 0);

    char version[64] = "untouched";
    char error[256] = "";

#if RRMX_TEST_CORE == 0
    /* No core: the caller's version string comes back as the same pointer. */
    const char *base = "1.2.3";
    CHECK(cyc_remix_format_build_version(base, version, sizeof version) == base);
    CHECK(cyc_remix_format_build_version(NULL, version, sizeof version) == NULL);
    CHECK(!strcmp(version, "untouched"));

    /* A player enabled a remix package on a build without a core: one plain
     * notice, then the game runs normally. */
    CHECK(cyc_remix_activate_package(GAME_ID, "Example Game", SAMPLE_PACK, error, sizeof error) ==
          RRMX_STATUS_CORE_ABSENT);
    CHECK(error[0] != 0);
    CHECK(!cyc_remix_active());
    CHECK(cyc_remix_process(g_picture, W, H, false, &w, &h) == NULL);
    const char *log = stderr_text();
    CHECK(count_of(log, "[nes_remix] ") == 1 && count_of(log, "\n") == 1);
    CHECK(count_of(log, "Running normally.") == 1);
#else
    RrmxBuildInfo info;
    memset(&info, 0, sizeof info);
    rrmx_api_get_build_info(&info);
    CHECK(info.core_present && info.version_tag && info.version_tag[0]);
    char expected[128];
    snprintf(expected, sizeof expected, "1.2.3+%s", info.version_tag ? info.version_tag : "");
    CHECK(!strcmp(cyc_remix_format_build_version("1.2.3", version, sizeof version), expected));
    snprintf(expected, sizeof expected, "dev+%s", info.version_tag ? info.version_tag : "");
    CHECK(!strcmp(cyc_remix_format_build_version(NULL, version, sizeof version), expected));
    CHECK(cyc_remix_format_build_version("1.2.3", NULL, 0) != NULL);

    /* Packages that must fail closed, each with exactly one log line. */
    static const struct { const char *game, *root; } bad[] = {
        {GAME_ID, EXAMPLES "/malformed-remix-pack/bad_json"},
        {GAME_ID, EXAMPLES "/malformed-remix-pack/bad_path"},
        {GAME_ID, EXAMPLES "/malformed-remix-pack/bad_version"},
        {GAME_ID, EXAMPLES "/no-such-pack"},
        {"another-game", SAMPLE_PACK},
    };
    int expected_lines = 0;
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; ++i) {
        error[0] = 0;
        CHECK(cyc_remix_activate_package(bad[i].game, "Example Game", bad[i].root, error, sizeof error) !=
              RRMX_STATUS_OK);
        CHECK(error[0] != 0);
        CHECK(!cyc_remix_active());
        CHECK(cyc_remix_process(g_picture, W, H, false, &w, &h) == NULL);
        ++expected_lines;
        CHECK(count_of(stderr_text(), "\n") == expected_lines);
    }
    CHECK(cyc_remix_activate_package(GAME_ID, "Example Game", NULL, error, sizeof error) ==
          RRMX_STATUS_INVALID_ARGUMENT);
    CHECK(count_of(stderr_text(), "[nes_remix] ") == expected_lines);

    const int status = cyc_remix_activate_package(GAME_ID, "Example Game", SAMPLE_PACK, error, sizeof error);
#if RRMX_TEST_CORE == 2
    /* A GPU core may find no usable device on a headless machine. That is a
     * plain notice, never a failure to run. */
    if (status == RRMX_STATUS_PLATFORM_UNSUPPORTED) {
        CHECK(!cyc_remix_active());
        CHECK(count_of(stderr_text(), "Running normally.") == 1);
        printf("visual_remix_core: platform unsupported here, notice path checked\n");
        fflush(stderr);
        return g_failures ? 1 : 0;
    }
#endif
    CHECK(status == RRMX_STATUS_OK);
    CHECK(cyc_remix_active());
    if (cyc_remix_active()) {
        const uint32_t *out = cyc_remix_process(g_picture, W, H, false, &w, &h);
        CHECK(out != NULL && out != g_picture);
        CHECK(w >= W && h >= H && w % W == 0 && h % H == 0 && w / W == h / H);
        CHECK(!memcmp(g_picture, g_original, sizeof g_picture));   /* the input picture is read-only */
        /* Same input, same output: presentation is repeatable. */
        const size_t bytes = (size_t)w * (size_t)h * sizeof(uint32_t);
        int w2 = 0, h2 = 0;
        if (out && bytes <= sizeof g_first) {
            memcpy(g_first, out, bytes);
            const uint32_t *again = cyc_remix_process(g_picture, W, H, false, &w2, &h2);
            CHECK(again && w2 == w && h2 == h && !memcmp(again, g_first, bytes));
        }
        /* Other picture sizes (widescreen, HD) pass through too. */
        for (size_t i = 0; i < sizeof g_wide / sizeof g_wide[0]; ++i) g_wide[i] = 0xFF000000u | (uint32_t)(i * 3u);
        CHECK(cyc_remix_process(g_wide, 512, H, false, &w2, &h2) != NULL);
        CHECK(w2 >= 512 && h2 >= H);
        /* Refused input never reaches the core. */
        CHECK(cyc_remix_process(NULL, W, H, false, &w2, &h2) == NULL);
        CHECK(cyc_remix_process(g_picture, 0, H, false, &w2, &h2) == NULL);
        CHECK(cyc_remix_process(g_picture, W, H, false, NULL, &h2) == NULL);
    }
    /* Activating again replaces the previous context; shutdown is repeatable. */
    CHECK(cyc_remix_activate_package(GAME_ID, "Example Game", SAMPLE_PACK, NULL, 0) == RRMX_STATUS_OK);
    cyc_remix_shutdown();
    cyc_remix_shutdown();
    CHECK(!cyc_remix_active());
    CHECK(cyc_remix_process(g_picture, W, H, false, &w, &h) == NULL);
    CHECK(count_of(stderr_text(), "\n") == expected_lines);
#endif

    fflush(stderr);
    if (g_failures) {
        printf("%d check(s) failed\n", g_failures);
        return 1;
    }
    printf("visual_remix_adapter (" RRMX_TEST_CORE_NAME "): OK\n");
    return 0;
}
