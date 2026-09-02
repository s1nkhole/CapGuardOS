#pragma once

#include <sel4/sel4.h>
#include <stdarg.h>
#include <stdio.h>
#include <stddef.h>

/* Shared IPC library for CapGuardOS components. Any isolated process
 * holding an endpoint capability to capguard-console or
 * capguard-worker can include this header to talk to them, instead
 * of reimplementing the wire protocol. Server-side implementations
 * (capguard-console/src/main.c, capguard-worker/src/main.c) also
 * include this header so the protocol constants live in exactly one
 * place and can never silently drift between client and server. */

/* --- Console protocol (v1) ---
 * MR0 = request type (CONSOLE_REQ_PUTCHAR or CONSOLE_REQ_GETCHAR)
 * MR1 = character to write (PUTCHAR only)
 * Reply MR0 = 0 (ack) for PUTCHAR, or the received character for GETCHAR
 */
#define CONSOLE_REQ_PUTCHAR 1
#define CONSOLE_REQ_GETCHAR 2

static inline void capguard_putchar(seL4_CPtr console_ep, char c)
{
    seL4_SetMR(0, CONSOLE_REQ_PUTCHAR);
    seL4_SetMR(1, (seL4_Word) c);
    seL4_MessageInfo_t tag = seL4_MessageInfo_new(0, 0, 0, 2);
    seL4_Call(console_ep, tag);
}

static inline void capguard_print(seL4_CPtr console_ep, const char *s)
{
    while (*s) {
        capguard_putchar(console_ep, *s++);
    }
}

/* Pure string formatting (vsnprintf touches no device, only a local
 * buffer), then streamed out char-by-char via the console IPC. */
static inline void capguard_printf(seL4_CPtr console_ep, const char *fmt, ...)
{
    char buf[256];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    capguard_print(console_ep, buf);
}

static inline int capguard_getchar(seL4_CPtr console_ep)
{
    seL4_SetMR(0, CONSOLE_REQ_GETCHAR);
    seL4_MessageInfo_t tag = seL4_MessageInfo_new(0, 0, 0, 1);
    seL4_Call(console_ep, tag);
    return (int) seL4_GetMR(0);
}

/* --- Echo protocol (v1) ---
 * MR0 = length of text (0..ECHO_MAX_LEN)
 * MR1..MRN = one character per register (the text itself)
 * Reply uses the exact same layout - length + characters back
 */
#define ECHO_MAX_LEN 100

/* reply_buf must be at least ECHO_MAX_LEN + 1 bytes. Result is
 * null-terminated. text_len longer than ECHO_MAX_LEN is silently
 * truncated. */
static inline void capguard_echo_call(seL4_CPtr echo_ep, const char *text,
                                       size_t text_len, char *reply_buf)
{
    if (text_len > ECHO_MAX_LEN) {
        text_len = ECHO_MAX_LEN;
    }

    seL4_SetMR(0, (seL4_Word) text_len);
    for (size_t i = 0; i < text_len; i++) {
        seL4_SetMR(1 + i, (seL4_Word) text[i]);
    }
    seL4_MessageInfo_t call_tag = seL4_MessageInfo_new(0, 0, 0, text_len + 1);
    seL4_Call(echo_ep, call_tag);

    seL4_Word reply_len = seL4_GetMR(0);
    if (reply_len > ECHO_MAX_LEN) {
        reply_len = ECHO_MAX_LEN;
    }
    for (seL4_Word i = 0; i < reply_len; i++) {
        reply_buf[i] = (char) seL4_GetMR(1 + i);
    }
    reply_buf[reply_len] = '\0';
}
