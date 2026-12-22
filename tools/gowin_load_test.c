/* cc -std=c11 -I tools/stubs -I main tools/gowin_load_test.c -lz -o /tmp/gowin_load_test */
#include <assert.h>
#include <string.h>
#include <zlib.h>
#include "esp_heap_caps.h"

#include <stdbool.h>
static bool deny_ram;
static void *try_ram(size_t n, int caps) { return deny_ram ? NULL : heap_caps_malloc(n, caps); }
#define heap_caps_malloc try_ram
#include "../main/gowin.c"

static uint8_t source[131079];
static core_header_t header;
static unsigned opens, closes, erases, finals;
static size_t sent;
static int ir;
static bool edit, changed;

static uint32_t generation;
uint32_t storage_gen(void) { return generation; }
struct core_reader { size_t pos; };
uint32_t esp_rom_crc32_le(uint32_t crc, const uint8_t *p, size_t n) { return crc32(crc, p, n); }
bool storage_header(int id, core_header_t *h) { (void)id; *h = header; return true; }
core_reader_t *core_open(int id, core_header_t *h)
{
    storage_header(id, h);
    if (++opens == 2 && changed) h->data_crc32++;
    return calloc(1, sizeof(core_reader_t));
}
int core_next(core_reader_t *r, const uint8_t **data)
{
    size_t left = sizeof source - r->pos;
    size_t n = left < 5001 ? left : 5001;
    *data = source + r->pos;
    r->pos += n;
    return (int)n;
}
void core_close(core_reader_t *r) { closes++; free(r); }
void jtag_shift_ir(uint32_t op, int bits)
{
    assert(bits == 8);
    ir = op;
    if (op == CMD_CONFIG_ENABLE) edit = true;
    if (op == CMD_CONFIG_DISABLE) edit = false;
    if (op == CMD_ERASE_SRAM) erases++;
}
void jtag_idle_clocks(int n) { (void)n; }
uint32_t jtag_shift_dr(uint32_t out, int bits)
{
    (void)out;
    assert(bits == 32);
    if (ir == CMD_READ_IDCODE) return GW2AR18_IDCODE;
    if (ir == CMD_READ_USERCODE) return header.usercode;
    return GW_STATUS_DONE_FINAL | GW_STATUS_MEMORY_ERASE | (edit ? GW_STATUS_EDIT_MODE : 0);
}
int jtag_get_spi_khz(void) { return 0; }
int jtag_get_fast_delay(void) { return 0; }
void jtag_dr_stream_begin(void) { assert(erases == 1); }
void jtag_dr_stream(const uint8_t *data, size_t n, bool last)
{
    assert(n && n <= sizeof source - sent);
    assert(!memcmp(data, source + sent, n));
    sent += n;
    assert(last == (sent == sizeof source));
    finals += last;
}
static void check(bool usb, bool ok, unsigned expected_opens)
{
    opens = closes = erases = finals = sent = 0;
    assert(gw_load_core(1, usb) == ok);
    assert(opens == expected_opens && closes == opens);
    assert(erases == ok && finals == ok && sent == (ok ? sizeof source : 0));
}
int main(void)
{
    for (size_t i = 0; i < sizeof source; i++) source[i] = (i * 13) ^ (i >> 8);
    header.data_len = sizeof source;
    header.data_crc32 = crc32(0, source, sizeof source);
    header.usercode = 42;
    check(true, true, 1);
    check(false, true, 2);
    deny_ram = true;
    check(true, true, 2);
    changed = true;
    check(true, false, 2);
    deny_ram = changed = false;
    header.data_crc32++;
    check(true, false, 1);
    header.data_len--;
    check(true, false, 1);
    header.data_len++;
    header.data_crc32--;
    strcpy(header.name, "tangLoader menu");
    check(true, true, 1);
    assert(menu_cache.bytes);
    deny_ram = true;
    check(true, true, 1); /* warm, even without room for another image */
    check(false, true, 1); /* same verified bytes on direct JTAG */
    menu_cache.bytes[1] ^= 1;
    check(false, true, 2); /* cache CRC mismatch; checked file fallback */
    assert(!menu_cache.bytes);
    deny_ram = false;
    check(false, true, 1);
    assert(menu_cache.bytes);
    generation++;
    deny_ram = true;
    check(true, true, 2);
    assert(!menu_cache.bytes);
    changed = true;
    check(false, false, 2); /* file replaced between passes: no erase */
    changed = deny_ram = false;
    check(false, true, 1);
    header.usercode++;
    deny_ram = true;
    check(false, true, 2); /* header changed but generation did not */
    assert(!menu_cache.bytes);
    puts("gowin load tests passed");
}
