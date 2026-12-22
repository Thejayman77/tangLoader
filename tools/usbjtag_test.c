/* The USB-JTAG transport (main/jtag_usb.c, behind the main/jtag.c dispatcher) against a
 * simulated USB host and BL616 (Codex review of v7): line ownership through
 * healthy release, failures with and without replies out of step, a lost
 * reply, a failing port-power call, and a new session.
 * cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined
 *    -I tools/stubs_usbjtag -I tools/stubs -I main tools/usbjtag_test.c -o /tmp/usbjtag_test */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../main/jtag_usb.c"
#include "../main/jtag.c"
const jtag_backend_t jtag_direct_backend = { .name = "direct" }; /* not used here */

/* ---- simulated BL616 (protocol subset) ---- */
static struct {
    bool attached, bad_signature;
    unsigned releases, batches;
    char log[256];                  /* ops of the batches it ran, e.g. "A R | L" */
    uint8_t reply[8][64];
    int reply_len[8], nreply;       /* replies not yet read by the host */
} dev;
static struct {
    int fail_out_submit, fail_in_submit, lose_in, power_err; /* one-shot faults */
    int err_next, err_long, flush_silent; /* next batch: error reply / error reply longer than possible; flush never completes */
    int allocs, frees;
    void *freed[64]; int nfreed;
    int power_off_calls, power_on_calls;
} sc;

static void dev_bus_reset(void)
{
    if (dev.attached) dev.releases++;
    dev.attached = false;
    dev.nreply = 0;
}

static void dev_run(const uint8_t *b, int n)
{
    int len = b[0] | b[1] << 8;
    assert(len == n - 2);
    const uint8_t *p = b + 2, *end = p + len;
    uint8_t *out = dev.reply[dev.nreply];
    int o = 1;
    out[0] = 0;
    dev.batches++;
    if (dev.log[0]) strcat(dev.log, " | ");
    while (p < end) {
        uint8_t op = *p++;
        switch (op) {
        case OP_NOP: break;
        case OP_ATTACH: dev.attached = true; strcat(dev.log, "A "); break;
        case OP_RELEASE: dev.attached = false; strcat(dev.log, "L "); break;
        case OP_RESET: strcat(dev.log, "R "); break;
        case OP_IR: p += 5; strcat(dev.log, "I "); break;
        case OP_DR32: p += 5; memset(out + o, 0, 4); out[o] = 0x1B; out[o + 1] = 0x08; o += 4; strcat(dev.log, "D "); break;
        case OP_IDLE: p += 2; break;
        case OP_PING:
            memcpy(out + o, dev.bad_signature ? "NOPE" : "TLB1", 4);
            memset(out + o + 4, 0, 4);
            o += 8;
            strcat(dev.log, "P ");
            break;
        case OP_INFO:
            memset(out + o, 0, 24);
            out[o] = 7;
            out[o + 16] = dev.attached;                 /* attached | releases << 8 */
            out[o + 17] = (uint8_t)dev.releases;
            o += 24;
            strcat(dev.log, "N ");
            break;
        default: assert(!"op not simulated");
        }
    }
    if (sc.err_next) { sc.err_next = 0; out[0] = 0x02; o = 1; }          /* well-formed device error */
    if (sc.err_long) { sc.err_long = 0; out[0] = 0x02; o = 40; }         /* error longer than the batch allows */
    dev.reply_len[dev.nreply++] = o;
}

/* ---- usb_host.h stand-ins ---- */
esp_err_t usb_host_transfer_alloc(size_t size, int n_iso, usb_transfer_t **t)
{
    (void)n_iso;
    *t = calloc(1, sizeof **t);
    (*t)->data_buffer = calloc(1, size);
    sc.allocs++;
    return ESP_OK;
}
esp_err_t usb_host_transfer_free(usb_transfer_t *t)
{
    sc.frees++;
    if (sc.nfreed < 64) sc.freed[sc.nfreed++] = t;
    free(t->data_buffer);
    free(t);
    return ESP_OK;
}
static bool was_freed(void *t)
{
    for (int i = 0; i < sc.nfreed; i++) if (sc.freed[i] == t) return true;
    return false;
}
esp_err_t usb_host_transfer_submit(usb_transfer_t *t)
{
    if (t->bEndpointAddress == 0x01) {
        if (sc.fail_out_submit) { sc.fail_out_submit = 0; return ESP_FAIL; }
        dev_run(t->data_buffer, t->num_bytes);
        t->actual_num_bytes = t->num_bytes;
    } else {
        if (sc.fail_in_submit) { sc.fail_in_submit = 0; return ESP_FAIL; }
        if (sc.lose_in) { sc.lose_in = 0; return ESP_OK; } /* never completes: the host times out */
        assert(dev.nreply > 0);
        memcpy(t->data_buffer, dev.reply[0], dev.reply_len[0]);
        t->actual_num_bytes = dev.reply_len[0];
        memmove(dev.reply, dev.reply + 1, sizeof dev.reply[0] * 7);
        memmove(dev.reply_len, dev.reply_len + 1, sizeof dev.reply_len[0] * 7);
        dev.nreply--;
    }
    t->status = USB_TRANSFER_STATUS_COMPLETED;
    t->callback(t);
    return ESP_OK;
}
static usb_transfer_t *pending_in;
esp_err_t usb_host_endpoint_halt(usb_device_handle_t d, uint8_t ep) { (void)d; (void)ep; return ESP_OK; }
esp_err_t usb_host_endpoint_flush(usb_device_handle_t d, uint8_t ep)
{
    (void)d; (void)ep;
    if (sc.flush_silent) { sc.flush_silent = 0; return ESP_OK; } /* the stack never hands it back */
    for (int i = 0; i < 2; i++) { /* the lost IN completes as cancelled */
        usb_transfer_t *t = s_slot[i].in;
        if (t && !*(int *)t->context) { t->status = USB_TRANSFER_STATUS_CANCELED; t->actual_num_bytes = 0; t->callback(t); break; }
    }
    return ESP_OK;
}
esp_err_t usb_host_endpoint_clear(usb_device_handle_t d, uint8_t ep) { (void)d; (void)ep; return ESP_OK; }
esp_err_t usb_host_lib_set_root_port_power(bool on)
{
    if (sc.power_err) { sc.power_err = 0; return ESP_FAIL; }
    if (on) sc.power_on_calls++;
    else { sc.power_off_calls++; dev_bus_reset(); }
    return ESP_OK;
}
void esp_restart(void) { assert(!"restart"); }

static void session(void)
{
    usbjtag_close();
    assert(usbjtag_open((usb_device_handle_t)1));
    dev.log[0] = 0;
}

int main(void)
{
    (void)pending_in;
    jtag_select(&jtag_usb_backend);
    dev.bad_signature = true;
    assert(!usbjtag_open((usb_device_handle_t)1));
    assert(usbjtag_wrong_signature());
    assert(!strcmp(dev.log, "P ") && !dev.attached && sc.allocs == sc.frees);
    dev.bad_signature = false;
    sc.fail_out_submit = 1;
    assert(!usbjtag_open((usb_device_handle_t)1) && !usbjtag_wrong_signature());
    /* new session: state comes from INFO */
    session();
    assert(usbjtag_lines_state() == LINES_RELEASED);

    /* 1. healthy: queued work runs before RELEASE, in one flush */
    jtag_attach(); jtag_reset(); jtag_release();
    assert(strstr(dev.log, "A R L") && !dev.attached && usbjtag_lines_state() == LINES_RELEASED && usbjtag_ok());

    /* 2. failure that never reached the device: standalone RELEASE acknowledged, failure stays sticky */
    session();
    jtag_attach(); assert(usbjtag_flush());
    sc.fail_out_submit = 1;
    jtag_reset(); assert(!usbjtag_flush()); assert(!usbjtag_desync());
    unsigned b = dev.batches;
    jtag_reset();                                      /* queued after the failure: must not be sent */
    jtag_release();
    assert(dev.batches == b + 1 && strstr(dev.log, "| L") && !strstr(dev.log, "R | L"));
    assert(!dev.attached && usbjtag_lines_state() == LINES_RELEASED && !usbjtag_ok());

    /* 3. reply out of step (OUT delivered, IN not submitted): no RELEASE trusted, port reset */
    session();
    jtag_attach(); assert(usbjtag_flush());
    sc.fail_in_submit = 1;
    jtag_reset(); assert(!usbjtag_flush()); assert(usbjtag_desync());
    b = dev.batches;
    unsigned rel = dev.releases;
    int offs = sc.power_off_calls;
    jtag_release();
    assert(dev.batches == b);                          /* no RELEASE sent into the ambiguity */
    assert(sc.power_off_calls == offs + 1 && dev.releases == rel + 1 && !dev.attached);
    assert(usbjtag_lines_state() == LINES_UNKNOWN && !usbjtag_ok());
    int ons = sc.power_on_calls;
    usbjtag_port_power_restore();                      /* client task, device closed */
    assert(sc.power_on_calls == ons + 1);
    session();                                         /* new session: INFO establishes released */
    assert(usbjtag_lines_state() == LINES_RELEASED && !usbjtag_desync());

    /* 4. lost reply (IN times out and is cancelled): same as 3 */
    jtag_attach(); assert(usbjtag_flush());
    sc.lose_in = 1;
    jtag_reset(); assert(!usbjtag_flush()); assert(usbjtag_desync());
    offs = sc.power_off_calls;
    jtag_release();
    assert(sc.power_off_calls == offs + 1 && usbjtag_lines_state() == LINES_UNKNOWN);
    usbjtag_port_power_restore();

    /* 5. port power call fails: ownership stays unknown, nothing pending */
    session();
    jtag_attach(); assert(usbjtag_flush());
    sc.fail_in_submit = 1;
    jtag_reset(); assert(!usbjtag_flush());
    sc.power_err = 1;
    ons = sc.power_on_calls;
    jtag_release();
    assert(usbjtag_lines_state() == LINES_UNKNOWN && dev.attached); /* the device was never reset */
    usbjtag_port_power_restore();
    assert(sc.power_on_calls == ons);                  /* no power-on for a power-off that failed */

    /* 6. a session that finds the lines driven reports ATTACHED */
    dev_bus_reset();
    session();
    jtag_attach(); assert(usbjtag_flush());
    usbjtag_close();
    assert(usbjtag_open((usb_device_handle_t)1));
    assert(usbjtag_lines_state() == LINES_ATTACHED);
    jtag_release();
    assert(!dev.attached && usbjtag_lines_state() == LINES_RELEASED);

    /* 7. clear_error cannot lift a desync; release then resets instead of trusting an ack */
    session();
    jtag_attach(); assert(usbjtag_flush());
    sc.fail_in_submit = 1;
    jtag_reset(); assert(!usbjtag_flush()); assert(usbjtag_desync());
    usbjtag_clear_error();
    assert(!usbjtag_ok());
    b = dev.batches; offs = sc.power_off_calls;
    jtag_release();
    assert(dev.batches == b && sc.power_off_calls == offs + 1 && usbjtag_lines_state() == LINES_UNKNOWN);
    usbjtag_port_power_restore();

    /* 8. an error reply longer than the batch could produce is out of step */
    session();
    jtag_attach(); assert(usbjtag_flush());
    sc.err_long = 1;
    jtag_reset(); assert(!usbjtag_flush()); assert(usbjtag_desync());
    dev.nreply = 0; /* the simulated device dropped its junk */

    /* 9. two batches in flight: A fails with a device error, B returns valid data -> B discarded */
    session();
    usbjtag_set_pipeline(true);
    jtag_attach(); assert(usbjtag_flush());
    sc.err_next = 1;
    jtag_reset(); usbjtag_send_async();                  /* A: write-only, stays in flight */
    uint32_t id = jtag_shift_dr(0xFFFFFFFF, 32);         /* B: a read; the device answers 0x081B */
    assert(id == 0 && !usbjtag_ok() && !usbjtag_desync()); /* error reply was in step */
    jtag_release();                                      /* standalone RELEASE is still trusted */
    assert(usbjtag_lines_state() == LINES_RELEASED && !dev.attached);

    /* 10. open fails, and cleans up, when the first INFO does not answer */
    usbjtag_close();
    int fr = sc.frees;
    sc.fail_in_submit = 1;
    assert(!usbjtag_open((usb_device_handle_t)1));
    assert(sc.frees == fr + 4);                          /* all four transfers released */
    dev.nreply = 0;

    /* 11. a transfer the stack never hands back is never freed or reused */
    session();
    jtag_attach(); assert(usbjtag_flush());
    sc.lose_in = 1; sc.flush_silent = 1;
    jtag_reset(); assert(!usbjtag_flush()); assert(usbjtag_desync());
    usb_transfer_t *stuck = NULL;
    for (int i = 0; i < s_nstuck; i++) stuck = s_stuck[i];
    assert(stuck);
    usbjtag_close();
    assert(!was_freed(stuck));
    int al = sc.allocs;
    dev_bus_reset();
    assert(usbjtag_open((usb_device_handle_t)1));
    assert(sc.allocs == al + 4);                         /* the stuck one replaced; nothing reused */
    for (int i = 0; i < 2; i++) assert(s_slot[i].in != stuck && s_slot[i].out != stuck);
    /* its late callback signals only its own semaphore, never the new slots' */
    stuck->status = USB_TRANSFER_STATUS_CANCELED;
    stuck->callback(stuck);
    for (int i = 0; i < 2; i++)
        assert(*(int *)s_slot[i].in->context == 0 && *(int *)s_slot[i].out->context == 0);
    jtag_attach(); assert(usbjtag_flush());        /* the new session works normally */

    /* 12. abandoned transfers up to the limit: never freed; open then refuses */
    int held = usbjtag_abandoned();
    for (int k = 0; k < 10; k++) {
        usbjtag_close();
        dev_bus_reset();
        if (!usbjtag_open((usb_device_handle_t)1)) break;
        jtag_attach(); assert(usbjtag_flush());
        sc.lose_in = 1; sc.flush_silent = 1;
        jtag_reset(); assert(!usbjtag_flush());
    }
    usbjtag_close();
    dev_bus_reset();
    assert(usbjtag_abandoned() > held && usbjtag_abandoned() <= STUCK_MAX);
    assert(!usbjtag_open((usb_device_handle_t)1));  /* refuses while it could not record more */
    for (int i = 0; i < usbjtag_abandoned(); i++) assert(!was_freed(s_stuck[i]));

    /* 13. reopening directly: the internal close abandons an in-flight transfer, then the limit applies */
    s_nstuck = 4;                                   /* at the boundary: one more must refuse */
    assert(usbjtag_open((usb_device_handle_t)1));
    usbjtag_set_pipeline(true);
    jtag_attach(); assert(usbjtag_flush());
    sc.lose_in = 1; sc.flush_silent = 1;
    jtag_reset(); usbjtag_send_async();             /* in flight; its reply never comes */
    dev_bus_reset();                                /* a reopen follows re-enumeration */
    assert(!usbjtag_open((usb_device_handle_t)1));  /* the close inside open records it, then refuses */
    assert(usbjtag_abandoned() == 5);
    for (int i = 0; i < usbjtag_abandoned(); i++) assert(!was_freed(s_stuck[i]));

    printf("PASS: direct reopen counts what its own close abandons before the limit check\n");
    printf("PASS: late callback of an abandoned transfer touches only its own semaphore;\n"
           "      abandoned transfers never freed, open refuses at the limit\n");
    printf("PASS: clear_error keeps a desync, long error reply = desync, failed batch voids a later\n"
           "      read in flight, open fails without INFO, stuck transfers never freed or reused\n");
    printf("PASS: healthy release order, sticky failure + acknowledged release, out-of-step reply -> reset,\n"
           "      lost reply -> reset, failed port power stays unknown, session state from INFO\n");
    return 0;
}
