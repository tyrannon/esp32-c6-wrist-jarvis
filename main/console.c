#include "console.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include <stdatomic.h>

#include "driver/usb_serial_jtag.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "hal/usb_serial_jtag_ll.h"

#define OUT_BUF_LEN 512 /* the AXP line is the longest (about 330) */
#define LOG_WAIT_MS 50
#define SAY_WAIT_MS 1000

/* 1 = a deck transfer holds unread bytes in the USB hardware (see console_rx_hold). 0 = the driver's interrupt and
 * its 1 KB ring as in 0.2.0, with the Mac pacing its lines. */
#define CONSOLE_RX_HOLD 1
#define RX_STASH_LEN 256
#define RX_LINE_LEN 400 /* 0.5.1: a GLANCE line is up to 360 bytes (was 256); a longer line is dropped whole */

static SemaphoreHandle_t s_mux;
static atomic_bool s_rx_held;
static atomic_bool s_rx_release;
static uint8_t s_stash[RX_STASH_LEN]; /* bytes taken from the hardware while handing RX back to the driver */
static size_t s_stash_len;
static size_t s_stash_at;
static char s_out[OUT_BUF_LEN];
static bool s_ready;
static atomic_bool s_line_seen;  /* a whole line came over the cable since boot */
static atomic_uint s_line_at_ms; /* when the newest one did */
static const usb_serial_jtag_driver_config_t s_driver_cfg = {.tx_buffer_size = 4096, .rx_buffer_size = 1024};

/* 0.4.0: while the Wi-Fi task answers a command that came over its session, ITS say() and ITS console_read_line go
 * to that session; every other task (and every log line) stays on the cable. */
static _Atomic(TaskHandle_t) s_net_task;
static console_net_send_t s_net_send;
static console_net_read_t s_net_read;
static char s_net_out[OUT_BUF_LEN]; /* that task only */

static bool on_net_task(void)
{
    TaskHandle_t net = atomic_load(&s_net_task);

    return net != NULL && net == xTaskGetCurrentTaskHandle();
}

void console_net_bind(console_net_send_t send, console_net_read_t read)
{
    s_net_send = send;
    s_net_read = read;
    atomic_store(&s_net_task, xTaskGetCurrentTaskHandle());
}

void console_net_unbind(void)
{
    atomic_store(&s_net_task, NULL);
}

/* Call with s_mux held. A LOG line is not queued when no host listens: on battery it must cost nothing.
 * 0.6.5: a say() line is an answer to a line that just came over this cable, so a host IS there: it is always
 * handed to the driver, whatever usb_serial_jtag_is_connected() says (12-05: from 16:15 to the 20:24 reboot the Mac
 * got not one byte from a plugged-in watch whose tasks were all alive; if that flag was stuck at "no host", this
 * check was what threw every answer away). */
static bool write_all(size_t len, uint32_t wait_ms, bool need_host)
{
    if (!s_ready || len == 0 || (need_host && !usb_serial_jtag_is_connected())) {
        return false;
    }
    return usb_serial_jtag_write_bytes(s_out, len, pdMS_TO_TICKS(wait_ms)) == (int)len;
}

/* Formats into s_out. A say() line gets its newline here; a log line brings its own (one is forced if it was cut). */
static size_t format_line(const char *fmt, va_list ap, bool add_newline)
{
    const size_t cap = sizeof(s_out) - 1; /* one byte kept for the newline */
    int n = vsnprintf(s_out, cap, fmt, ap);
    bool cut = n >= (int)cap;
    size_t len = n < 0 ? 0 : (cut ? cap - 1 : (size_t)n);

    if (add_newline || cut) {
        s_out[len++] = '\n';
    }
    return len;
}

static int log_vprintf(const char *fmt, va_list ap)
{
    xSemaphoreTake(s_mux, portMAX_DELAY);
    size_t len = format_line(fmt, ap, false);
    write_all(len, LOG_WAIT_MS, true);
    xSemaphoreGive(s_mux);
    return (int)len;
}

bool say(const char *fmt, ...)
{
    va_list ap;

    if (on_net_task()) { /* one record = one line, no newline */
        va_start(ap, fmt);
        int n = vsnprintf(s_net_out, sizeof(s_net_out), fmt, ap);
        va_end(ap);
        return n > 0 && n < (int)sizeof(s_net_out) && s_net_send(s_net_out, (size_t)n);
    }
    if (s_mux == NULL) {
        return false;
    }
    xSemaphoreTake(s_mux, portMAX_DELAY);
    va_start(ap, fmt);
    size_t len = format_line(fmt, ap, true);
    va_end(ap);
    bool ok = write_all(len, SAY_WAIT_MS, false);
    xSemaphoreGive(s_mux);
    return ok;
}

void console_init(void)
{
    usb_serial_jtag_driver_config_t cfg = s_driver_cfg;

    s_mux = xSemaphoreCreateMutex();
    s_ready = usb_serial_jtag_driver_install(&cfg) == ESP_OK;
    esp_log_set_vprintf(log_vprintf);
}

bool console_cable_line_ago(uint32_t *ago_ms)
{
    if (!atomic_load(&s_line_seen)) {
        return false;
    }
    *ago_ms = (uint32_t)(esp_timer_get_time() / 1000) - atomic_load(&s_line_at_ms);
    return true;
}

/* The reader's task only (nothing else reads; every writer is behind s_mux, taken here). Whatever state the driver's
 * rings and its interrupt were left in by an unplug or a bus reset, this starts them afresh. */
bool console_reinstall(void)
{
    usb_serial_jtag_driver_config_t cfg = s_driver_cfg;

    if (s_mux == NULL || atomic_load(&s_rx_held)) {
        return false;
    }
    /* 0.6.5 review (DeepSeek HIGH): the driver calls may log, and a log takes s_mux: never hold it across them.
     * With s_ready false every writer drops its line (write_all), so nothing touches the driver meanwhile. */
    xSemaphoreTake(s_mux, portMAX_DELAY);
    bool was_ready = s_ready;
    s_ready = false;
    s_stash_len = s_stash_at = 0;
    xSemaphoreGive(s_mux);
    if (was_ready) {
        usb_serial_jtag_driver_uninstall();
    }
    bool ok = usb_serial_jtag_driver_install(&cfg) == ESP_OK;
    xSemaphoreTake(s_mux, portMAX_DELAY);
    s_ready = ok;
    xSemaphoreGive(s_mux);
    return ok;
}

void console_rx_hold(bool hold)
{
#if CONSOLE_RX_HOLD
    if (!s_ready) {
        return;
    }
    if (!hold) {
        atomic_store(&s_rx_release, true); /* done in read_byte, at a moment when nothing older is waiting */
        return;
    }
    atomic_store(&s_rx_release, false);
    if (!atomic_load(&s_rx_held)) {
        /* The driver's interrupt drops bytes once its ring is full. With it masked a packet waits in the USB
         * hardware, the host is told "not yet", and read_byte takes bytes only as fast as the reader uses them. */
        usb_serial_jtag_ll_disable_intr_mask(USB_SERIAL_JTAG_INTR_SERIAL_OUT_RECV_PKT);
        atomic_store(&s_rx_held, true);
    }
#else
    (void)hold;
#endif
}

/* Hands RX back to the driver's interrupt. Called with the ring and the stash empty. A packet whose "received" flag
 * is cleared here would never be fetched, so the flag is cleared only after the hardware was read empty (into the
 * stash), and the check is repeated. */
static void rx_release(void)
{
    for (;;) {
        s_stash_len += (size_t)usb_serial_jtag_ll_read_rxfifo(&s_stash[s_stash_len],
                                                               (uint32_t)(sizeof(s_stash) - s_stash_len));
        if (s_stash_len == sizeof(s_stash)) {
            break; /* (never in practice) the flag stays set: the interrupt fetches what is left */
        }
        usb_serial_jtag_ll_clr_intsts_mask(USB_SERIAL_JTAG_INTR_SERIAL_OUT_RECV_PKT);
        if (!usb_serial_jtag_ll_rxfifo_data_available()) {
            break;
        }
    }
    atomic_store(&s_rx_held, false);
    atomic_store(&s_rx_release, false);
    usb_serial_jtag_ll_ena_intr_mask(USB_SERIAL_JTAG_INTR_SERIAL_OUT_RECV_PKT);
}

static bool stash_take(char *c)
{
    if (s_stash_at >= s_stash_len) {
        return false;
    }
    *c = (char)s_stash[s_stash_at++];
    if (s_stash_at == s_stash_len) {
        s_stash_at = s_stash_len = 0;
    }
    return true;
}

/* One byte, in the order it came: the stash (older than anything the interrupt brought after a release), then the
 * driver's ring, then (while held) the hardware itself. Waits up to wait_ms; returns 1 or 0. */
static int read_byte(char *c, uint32_t wait_ms)
{
    if (stash_take(c) || usb_serial_jtag_read_bytes(c, 1, 0) == 1) {
        return 1;
    }
    if (atomic_load(&s_rx_held)) {
        if (atomic_load(&s_rx_release)) {
            rx_release();
            return stash_take(c) ? 1 : 0;
        }
        if (usb_serial_jtag_ll_read_rxfifo((uint8_t *)c, 1) == 1) {
            return 1;
        }
        vTaskDelay(1); /* nothing yet: let the tasks below run */
        return 0;
    }
    return usb_serial_jtag_read_bytes(c, 1, pdMS_TO_TICKS(wait_ms) + 1) == 1 ? 1 : 0;
}

int console_read_line(char *buf, size_t cap, uint32_t timeout_ms)
{
    static char acc[RX_LINE_LEN];
    static size_t len;
    static bool overflow;
    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;

    if (on_net_task()) {
        return s_net_read(buf, cap, timeout_ms);
    }
    if (!s_ready) {
        vTaskDelay(pdMS_TO_TICKS(timeout_ms));
        return -1;
    }
    for (;;) {
        int64_t left_ms = (deadline - esp_timer_get_time()) / 1000;
        char c;
        if (left_ms <= 0) {
            return -1;
        }
        if (read_byte(&c, (uint32_t)(left_ms > 100 ? 100 : left_ms)) != 1) {
            continue;
        }
        if (c == '\n' || c == '\r') {
            bool drop = overflow || len == 0 || len >= cap;
            size_t n = len;
            len = 0;
            overflow = false;
            if (drop) {
                for (volatile char *w = acc; w < acc + n; w++) {
                    *w = 0; /* a dropped line leaves no copy either */
                }
                continue;
            }
            memcpy(buf, acc, n);
            buf[n] = '\0';
            for (volatile char *w = acc; w < acc + n; w++) {
                *w = 0; /* a WIFI line may carry a password or a key: no copy stays here */
            }
            atomic_store(&s_line_at_ms, (unsigned)(esp_timer_get_time() / 1000)); /* 0.6.5: the cable is alive */
            atomic_store(&s_line_seen, true);
            return (int)n;
        }
        if (len < sizeof(acc)) {
            acc[len++] = c;
        } else {
            overflow = true;
        }
    }
}
