#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The USB-Serial-JTAG console. Every byte the watch prints goes out under ONE mutex (say() and the ESP_LOG hook),
 * so a clip line is never interleaved with a log line. */
void console_init(void);

/* One whole line (the newline is added). false = not sent whole (no host, or the cable stalled). */
bool say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* Waits up to timeout_ms for a line from the Mac (without its CR/LF). Returns its length, or -1 on timeout.
 * Lines longer than cap - 1 are dropped whole. One reader task only. */
int console_read_line(char *buf, size_t cap, uint32_t timeout_ms);

/* true while the reader is slow (a deck image is being written to flash): unread bytes then wait in the USB hardware
 * and the Mac's write waits with them, instead of overflowing the driver's 1 KB ring. false = as before.
 * Call only from the task that reads lines. */
void console_rx_hold(bool hold);

/* 0.4.0: the Wi-Fi session as a second transport. After the Wi-Fi task calls console_net_bind, say() and
 * console_read_line CALLED ON THAT TASK use these two (one line = one encrypted record) instead of the cable, so the
 * one line handler answers on the transport the command came from. Every other task is unchanged. */
/* 0.6.5: when the last whole line came over the CABLE (never the Wi-Fi session). false = none since boot. */
bool console_cable_line_ago(uint32_t *ago_ms);
/* 0.6.5: sets the USB-Serial-JTAG driver up again (uninstall + install), for a cable that is plugged in and silent.
 * ONLY from the task that reads lines, and never during a deck transfer. true = the driver is installed again. */
bool console_reinstall(void);

typedef bool (*console_net_send_t)(const char *line, size_t len);
typedef int (*console_net_read_t)(char *buf, size_t cap, uint32_t timeout_ms);
void console_net_bind(console_net_send_t send, console_net_read_t read);
void console_net_unbind(void);
