/* Host test of main/coreopt.c: descriptors (TO1, TO2, per-game lines, 16
 * values), the per-game text both ways, and coreopt_launch on a simulated
 * core (per-core choices from NVS, per-game ones from the ROM's file only).
 *   cc -std=c11 -Wall -Wextra -fsanitize=address,undefined -I tools/stubs -I main \
 *      tools/coreopt_test.c main/coreopt.c -o /tmp/coreopt_test && /tmp/coreopt_test */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "coreopt.h"
#include "esp_rom_crc.h"
#include "nvs.h"
#include "shell.h"

/* ---- stubs */
uint32_t esp_rom_crc32_le(uint32_t crc, const uint8_t *p, size_t n)
{
    crc = ~crc;
    while (n--) {
        crc ^= *p++;
        for (int k = 0; k < 8; k++) crc = crc & 1 ? (crc >> 1) ^ 0xEDB88320u : crc >> 1;
    }
    return ~crc;
}
static uint8_t s_nvs[64];
static size_t s_nvs_len;
esp_err_t nvs_open(const char *ns, nvs_open_mode_t m, nvs_handle_t *h) { (void)ns, (void)m, *h = 1; return ESP_OK; }
esp_err_t nvs_get_blob(nvs_handle_t h, const char *k, void *v, size_t *len)
{
    (void)h, (void)k;
    if (!s_nvs_len || *len < s_nvs_len) return ESP_FAIL;
    memcpy(v, s_nvs, s_nvs_len), *len = s_nvs_len;
    return ESP_OK;
}
esp_err_t nvs_set_blob(nvs_handle_t h, const char *k, const void *v, size_t len)
{
    (void)h, (void)k;
    memcpy(s_nvs, v, len), s_nvs_len = len;
    return ESP_OK;
}
esp_err_t nvs_commit(nvs_handle_t h) { (void)h; return ESP_OK; }
void nvs_close(nvs_handle_t h) { (void)h; }

static uint8_t s_reg[0x100]; /* 0xE00-0xEFF */
static int s_ver = 4;
int shell_version(void) { return s_ver; }
int shell_creg_r8(uint16_t a) { return (a >> 8) == 0x0E ? s_reg[a & 0xFF] : -1; }
bool shell_creg_w8(uint16_t a, uint8_t v)
{
    if ((a & 0xFF) < 0xC0) return true; /* read-only descriptor */
    s_reg[a & 0xFF] = v & 0x0F;
    return true;
}
bool shell_creg_read(uint16_t a, uint8_t *d, int n)
{
    for (int i = 0; i < n; i++) d[i] = s_reg[(a + i) & 0xFF];
    return true;
}
bool shell_creg_write(uint16_t a, const uint8_t *s, int n)
{
    for (int i = 0; i < n; i++) shell_creg_w8(a + i, s[i]);
    return true;
}
bool shell_creg_block_read(uint16_t a, uint8_t *d, int n) { return shell_creg_read(a, d, n); }

static void core_desc(const char *t) /* right-justified in 192 bytes, as tl_coreopt */
{
    memset(s_reg, 0, sizeof s_reg);
    size_t l = strlen(t);
    memcpy(s_reg + 192 - l, t, l);
}

/* ---- checks */
static int fails, checks;
static void expect(const char *name, long got, long want)
{
    checks++;
    printf("%-58s %s\n", name, got == want ? "ok" : "WRONG");
    if (got != want) printf("    got %ld, want %ld\n", got, want), fails++;
}
static void expect_s(const char *name, const char *got, const char *want)
{
    checks++;
    bool ok = !strcmp(got, want);
    printf("%-58s %s\n", name, ok ? "ok" : "WRONG");
    if (!ok) printf("    got \"%s\", want \"%s\"\n", got, want), fails++;
}

static const char *ATARI =
    "TO2\nLeft difficulty=B,A\nRight difficulty=B,A\nTV type=Color,B&W\nVertical pos=Auto,Std,-8,-4,+4,+8\n"
    "~Cart type=Auto,4K,2K,F8,F6,F4,FE,E0,3F,DPC,FA,CV,UA,E7,F0,32in1\n~Cart RAM=Auto,On,Off\n";

int main(void)
{
    coreopt_t o[COREOPT_MAX];
    uint8_t d[192];
    char text[512];
#define PARSE(t) (memset(d, 0, sizeof d), memcpy(d + 192 - strlen(t), t, strlen(t)), coreopt_parse(d, sizeof d, o, COREOPT_MAX, NULL))

    /* descriptors */
    expect("Atari TO2: 6 options", PARSE(ATARI), 6);
    expect("  Left difficulty: per core", o[0].game, 0);
    expect("  Cart type: per game", o[4].game, 1);
    expect("  Cart type: 16 values", o[4].nval, 16);
    expect_s("  Cart type: label without '~'", o[4].label, "Cart type");
    expect_s("  Cart type: last value", o[4].val[15], "32in1");
    expect("  Cart RAM: per game, 3 values", o[5].game * 10 + o[5].nval, 13);
    expect("TO1 still read", PARSE("TO1\nA=x,y\nB=p,q,r\n"), 2);
    expect("TO1: no per-game options", o[0].game | o[1].game, 0);
    expect("TO1: a '~' is part of the label (no per-game in v1)", PARSE("TO1\n~A=x,y\n"), 1);
    expect_s("  label", o[0].label, "~A");
    expect("TO1: 9 values is too many (stops there)", PARSE("TO1\nA=1,2,3,4,5,6,7,8,9\n"), 0);
    expect("TO2: 16 values", PARSE("TO2\nA=0,1,2,3,4,5,6,7,8,9,a,b,c,d,e,f\n"), 1);
    expect("TO2: 17 values is too many", PARSE("TO2\nA=0,1,2,3,4,5,6,7,8,9,a,b,c,d,e,f,g\n"), 0);
    expect("TO3: refused", PARSE("TO3\nA=x,y\n"), -1);
    expect("TO2: '~' alone is not a label", PARSE("TO2\n~=x,y\nB=p,q\n"), 0);

    /* per-game text */
    PARSE(ATARI);
    coreopt_game_apply(o, 6, "Cart type=F8\nCart RAM=On\n");
    expect("apply: Cart type F8", o[4].cur, 3);
    expect("apply: Cart RAM On", o[5].cur, 1);
    o[0].cur = 1;
    coreopt_game_apply(o, 6, "Left difficulty=A\nCart type=XX\n");
    expect("apply: per-core options left alone", o[0].cur, 1);
    expect("apply: unknown value -> Auto", o[4].cur, 0);
    expect("apply: missing line -> Auto", o[5].cur, 0);
    coreopt_game_apply(o, 6, "Cart type=E7\r\n");
    expect("apply: CRLF", o[4].cur, 13);
    coreopt_game_apply(o, 6, "Cart typ=E7\nCart type =F6\n");
    expect("apply: near-miss labels ignored", o[4].cur, 0);
    coreopt_game_apply(o, 6, NULL);
    expect("apply: no file -> Auto", o[4].cur, 0);
    o[4].cur = 15, o[5].cur = 2;
    int l = coreopt_game_text(o, 6, text, sizeof text);
    expect_s("text: the two overrides", text, "Cart type=32in1\nCart RAM=Off\n");
    expect("text: length", l, (long)strlen(text));
    o[4].cur = 0, o[5].cur = 0;
    expect("text: all Auto -> empty (the file goes)", coreopt_game_text(o, 6, text, sizeof text), 0);
    expect("game count", coreopt_game_count(o, 6), 2);

    /* launch on a simulated core */
    core_desc(ATARI);
    s_nvs_len = 0;
    expect("launch: nothing saved, no file", coreopt_launch(3, NULL), 1);
    expect("  all on 0", s_reg[0xC0] | s_reg[0xC4] | s_reg[0xC5], 0);
    expect("launch: the ROM's file", coreopt_launch(3, "Cart type=F6\nCart RAM=Off\n"), 1);
    expect("  Cart type register = F6", s_reg[0xC4], 4);
    expect("  Cart RAM register = Off", s_reg[0xC5], 2);
    /* the in-game menu: a per-core choice goes to NVS, a per-game one does not */
    expect("set Left difficulty A: saved (NVS)", coreopt_set(0, 1), COREOPT_SAVED);
    expect("set Cart type F8: for the caller's file", coreopt_set(4, 3), COREOPT_GAME);
    coreopt_game_text_now(text, sizeof text);
    expect_s("  the ROM's text now", text, "Cart type=F8\nCart RAM=Off\n");
    expect("  core id", coreopt_core(), 3);
    /* the next game: per-core choice kept, the other ROM has no file */
    memset(s_reg + 0xC0, 0, 16);
    expect("launch: another ROM, no file", coreopt_launch(3, NULL), 1);
    expect("  Left difficulty kept (NVS)", s_reg[0xC0], 1);
    expect("  Cart type Auto (not the last game's)", s_reg[0xC4], 0);
    expect("  Cart RAM Auto", s_reg[0xC5], 0);
    /* a TO1 core's NVS choices do not survive the change to TO2 (hash) */
    core_desc("TO1\nLeft difficulty=B,A\n");
    s_nvs_len = 0;
    coreopt_launch(3, NULL);
    coreopt_set(0, 1);
    core_desc(ATARI);
    expect("launch: descriptor changed", coreopt_launch(3, NULL), 1);
    expect("  old choices dropped", s_reg[0xC0], 0);
    /* the kept descriptor */
    expect("desc after a load", coreopt_desc() != NULL, 1);
    coreopt_forget();
    expect("desc after forget", coreopt_desc() == NULL, 1);

    printf("%d checks, %d wrong\n%s\n", checks, fails, fails ? "FAIL" : "PASS");
    return fails != 0;
}
