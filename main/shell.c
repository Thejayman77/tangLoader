#include "shell.h"

#include <stdio.h>
#include <string.h>

#include "esp_timer.h"
#include "jtag.h"
#include "ops.h"

static int s_ir = -1;
static bool s_fault;

static uint32_t s_err_writes, s_err_fixed, s_force_ns;

void shell_force_tck_ns(uint32_t ns) { s_force_ns = ns; }

/* Unknown core clock: slow, safe TCK until CLKINFO says otherwise. */
void shell_reset_state(void)
{
    s_ir = -1;
    s_fault = false;
    jtag_set_user_ns(s_force_ns ? s_force_ns : 1000);
}

void shell_write_errors(uint32_t *bad, uint32_t *fixed)
{
    *bad = s_err_writes;
    *fixed = s_err_fixed;
}

static void select_ir(int ir)
{
    if (s_ir == ir) return;
    jtag_shift_ir((uint32_t)ir, 8);
    s_ir = ir;
}

unsigned usb53_scans;
uint32_t shell_scan(uint32_t word)
{
    usb53_scans++;
    uint8_t tx[4] = {word, word >> 8, word >> 16, word >> 24}, rx[4];
    select_ir(0x42);
    jtag_dr_scan_fast(tx, rx, 32);
    return rx[0] | rx[1] << 8 | rx[2] << 16 | (uint32_t)rx[3] << 24;
}

static void fault(void)
{
    s_fault = true;
    ops_session_fault();
}

bool shell_cmd(uint8_t op, uint32_t arg, uint32_t *resp)
{
    if (resp) *resp = 0;
    if (s_fault) return false; /* do not continue a broken transfer/session */
    uint32_t r;
    const jtag_accel_t *a = jtag_accel();
    if (a) { /* the transport runs the command and its busy polling */
        if (!a->shell_cmd((uint32_t)op << 24 | (arg & 0xFFFFFF), 2000, &r)) {
            printf("shell: op 0x%02X: transport failed\n", op);
            fault();
            return false;
        }
        s_ir = 0x42;
        if (r & SH_RESP_BUSY) {
            printf("shell: op 0x%02X still busy after 2 s (resp 0x%08lX)\n", op, (unsigned long)r);
            if (resp) *resp = r;
            fault();
            return false;
        }
        goto check;
    }
    shell_scan((uint32_t)op << 24 | (arg & 0xFFFFFF));
    int64_t t0 = esp_timer_get_time();
    for (;;) {
        r = shell_scan(0);
        if (!(r & SH_RESP_BUSY)) break;
        if (esp_timer_get_time() - t0 > 2000000) {
            printf("shell: op 0x%02X still busy after 2 s (resp 0x%08lX)\n", op, (unsigned long)r);
            if (resp) *resp = r;
            fault();
            return false;
        }
    }
check:
    if (resp) *resp = r;
    if (op != SH_NOP && ((r >> 4) & 0xF) != (op & 0xF)) {
        printf("shell: op 0x%02X answered for op nibble %lu (resp 0x%08lX)\n", op,
               (unsigned long)((r >> 4) & 0xF), (unsigned long)r);
        fault();
        return false;
    }
    return !(r & SH_RESP_ERR);
}

/* ---- accelerated SD paths (transport offers them; sd.c asks first) ---- */

bool shell_sd_accel(void) { return jtag_accel() != NULL; }

int shell_sd_cmd(uint8_t cmd, uint32_t arg, uint8_t crc)
{
    if (s_fault) return -1;
    int r1 = -1;
    bool f = false;
    if (!jtag_accel()->sd_cmd(cmd, arg, crc, &r1, &f)) f = true;
    s_ir = -1;
    if (f) {
        printf("shell: SD command %u: shell session failed\n", cmd);
        fault();
        return -1;
    }
    return r1;
}

bool shell_sd_read_block(uint32_t card_addr, uint8_t *buf, int *r1, uint32_t *rdblk_resp)
{
    if (s_fault) return false;
    bool f = false, ok = false;
    if (!jtag_accel()->sd_read(card_addr, buf, r1, rdblk_resp, &f, &ok)) f = true;
    s_ir = -1;
    if (f) {
        printf("shell: SD block read: shell session failed\n");
        fault();
        return false;
    }
    return ok;
}

int shell_cmd_repeat(uint8_t op, uint32_t arg, int count, uint32_t *resp)
{
    if (s_fault) return 0;
    int total = 0;
    while (total < count) {
        uint16_t chunk = count - total > 256 ? 256 : (uint16_t)(count - total), done = 0;
        uint32_t r = 0;
        bool f = false;
        if (!jtag_accel()->shell_repeat((uint32_t)op << 24 | (arg & 0xFFFFFF), chunk, 2000, &done, &r, &f)) f = true;
        s_ir = 0x42;
        total += done;
        if (resp) *resp = r;
        if (f) {
            printf("shell: op 0x%02X repeat: shell session failed after %d (resp 0x%08lX)\n", op, total,
                   (unsigned long)r);
            fault();
            return total;
        }
        if (done < chunk) return total; /* the op reported an error */
    }
    return total;
}

static int s_ver;

bool shell_present(uint32_t *id)
{
    uint32_t r = 0;
    bool ok = shell_cmd(SH_ID, 0, &r);
    if (id) *id = r >> 8;
    s_ver = ok && (r >> 16) == SH_ID_TL ? (int)((r >> 8) & 0xFF) : 0;
    if (s_ver > 0) {
        /* TCK phase >= 16 shell clocks (filter + synchroniser x2), at least 300 ns */
        uint32_t khz = shell_clk_khz(), ns = 16000000u / (khz ? khz : 1);
        jtag_set_user_ns(s_force_ns ? s_force_ns : ns < 300 ? 300 : ns);
    }
    return s_ver > 0;
}

int shell_version(void) { return s_ver; }

uint32_t shell_clk_khz(void)
{
    uint32_t r = 0;
    if (s_ver >= 2 && shell_cmd(SH_CLKINFO, 0, &r)) return r >> 8;
    return 108000;
}

/* Write n buffer bytes, read them back, retry up to 3 times on a mismatch. */
bool shell_buf_write(uint16_t ptr, const uint8_t *src, int n)
{
    static uint8_t chk[512];
    for (int attempt = 0; attempt < 3; attempt++) {
        if (!shell_cmd(SH_BUF_PTR, (ptr & 0x1FF) | 0x10000, NULL)) return false;
        select_ir(0x43);
        jtag_dr_scan_fast(src, NULL, n * 8);
        if (!shell_buf_read(ptr, chk, n)) return false; /* also leaves write mode */
        if (!memcmp(chk, src, n)) {
            if (attempt) s_err_fixed++;
            return true;
        }
        s_err_writes++;
        int i = 0;
        while (i < n && chk[i] == src[i]) i++;
        printf("shell: buffer write mismatch at byte %d of %d (wrote %02X, read %02X), attempt %d\n", i, n,
               src[i], chk[i], attempt + 1);
    }
    return false;
}

bool shell_stream_to_core(uint32_t addr, const uint8_t *src, int n)
{
    if (n < 1 || n > 512 || s_ver < 2) return false;
    return shell_buf_write(0, src, n) && shell_cmd(SH_ROM_ADDR, addr, NULL) &&
           shell_cmd(SH_BUF_STREAM, (uint32_t)n & 0x3FF, NULL);
}

bool shell_buf_read(uint16_t ptr, uint8_t *dst, int n)
{
    if (!shell_cmd(SH_BUF_PTR, ptr & 0x1FF, NULL)) return false;
    select_ir(0x43);
    jtag_dr_scan_fast(NULL, dst, n * 8);
    return true;
}

bool shell_creg_write(uint16_t addr, const uint8_t *src, int n)
{
    if (s_ver < 3 || !shell_cmd(SH_CREG_ADDR, addr, NULL)) return false;
    for (int i = 0; i < n; i++)
        if (!shell_cmd(SH_CREG_WR, src[i], NULL)) return false;
    return true;
}

bool shell_creg_read(uint16_t addr, uint8_t *dst, int n)
{
    if (s_ver < 3 || !shell_cmd(SH_CREG_ADDR, addr, NULL)) return false;
    for (int i = 0; i < n; i++) {
        uint32_t r;
        if (!shell_cmd(SH_CREG_RD, 0, &r)) return false;
        dst[i] = (uint8_t)(r >> 8);
    }
    return true;
}

bool shell_creg_w8(uint16_t addr, uint8_t v) { return shell_creg_write(addr, &v, 1); }

bool shell_creg_block_read(uint16_t addr, uint8_t *dst, int n)
{
    if (s_ver < 4) return shell_creg_read(addr, dst, n);
    for (int off = 0; off < n; off += 512) {
        int k = n - off < 512 ? n - off : 512;
        if (!shell_cmd(SH_CREG_ADDR, (uint16_t)(addr + off), NULL) ||
            !shell_cmd(SH_CREG_BLKRD, (uint32_t)k & 0x3FF, NULL) || !shell_buf_read(0, dst + off, k))
            return false;
    }
    return true;
}

int shell_creg_r8(uint16_t addr)
{
    uint8_t v;
    return shell_creg_read(addr, &v, 1) ? v : -1;
}

unsigned skips55;
bool shell_stream_usb55(uint32_t addr,const uint8_t *src,int n)
{
    if(n<1 || n>512 || addr<0x700000 || addr>0x700000+1048-n)return false;
    if(s_ver<4 || s_err_writes)return shell_stream_to_core(addr,src,n);
    if(!shell_cmd(SH_BUF_PTR,0x10000,NULL))return false;
    select_ir(0x43);
    jtag_dr_scan_fast(src,NULL,n*8);
    if(!shell_cmd(SH_BUF_PTR,0,NULL))return false;
    skips55++;
    return shell_cmd(SH_ROM_ADDR,addr,NULL) && shell_cmd(SH_BUF_STREAM,n,NULL);
}
