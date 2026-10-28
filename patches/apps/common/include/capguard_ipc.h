#pragma once

#include <sel4/sel4.h>
#include <stdarg.h>
#include <stdio.h>
#include <stddef.h>
#include <string.h>

/* Shared IPC library for CapGuardOS components. Any isolated process
 * holding an endpoint capability to capguard-console, capguard-worker,
 * or capguard-storage can include this header to talk to them,
 * instead of reimplementing the wire protocol. Server-side
 * implementations also include this header so the protocol constants
 * live in exactly one place and can never silently drift between
 * client and server. */

/* --- Client badges ---
 * Root mints every client's endpoint capability with a badge, and each
 * server checks the badge of every request, so a server knows WHICH
 * component is calling and can refuse anyone else. */
#define CAPGUARD_BADGE_SHELL 1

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

/* --- Storage protocol (v1) ---
 * A simple in-memory filesystem service. All three request types
 * share MR0 as the request type discriminant.
 *
 * LS:    MR0 = STORAGE_REQ_LS. No further request payload.
 *        Reply: MR0 = length of listing text, MR1.. = characters
 *        (filenames separated by spaces).
 *
 * CAT:   MR0 = STORAGE_REQ_CAT, MR1 = filename length,
 *        MR2..MR(1+namelen) = filename characters.
 *        Reply: MR0 = content length, or (seL4_Word)-1 if the file
 *        does not exist. MR1.. = content characters (if found).
 *
 * WRITE: MR0 = STORAGE_REQ_WRITE, MR1 = filename length,
 *        MR2..MR(1+namelen) = filename characters,
 *        MR(2+namelen) = content length,
 *        MR(3+namelen).. = content characters.
 *        Reply: MR0 = 0 on success, (seL4_Word)-1 on failure (name
 *        too long, content too long, or no free file slots).
 */
#define STORAGE_REQ_LS    1
#define STORAGE_REQ_CAT   2
#define STORAGE_REQ_WRITE 3

#define STORAGE_MAX_NAME_LEN    32
#define STORAGE_MAX_CONTENT_LEN 80
#define STORAGE_MAX_LS_LEN      100

/* reply_buf must be at least STORAGE_MAX_LS_LEN + 1 bytes. */
static inline void capguard_storage_ls(seL4_CPtr storage_ep, char *reply_buf)
{
    seL4_SetMR(0, STORAGE_REQ_LS);
    seL4_MessageInfo_t tag = seL4_MessageInfo_new(0, 0, 0, 1);
    seL4_Call(storage_ep, tag);

    seL4_Word reply_len = seL4_GetMR(0);
    if (reply_len > STORAGE_MAX_LS_LEN) {
        reply_len = STORAGE_MAX_LS_LEN;
    }
    for (seL4_Word i = 0; i < reply_len; i++) {
        reply_buf[i] = (char) seL4_GetMR(1 + i);
    }
    reply_buf[reply_len] = '\0';
}

/* Returns 1 if the file was found (reply_buf filled, null-terminated,
 * at least STORAGE_MAX_CONTENT_LEN + 1 bytes required), 0 if not
 * found (reply_buf is set to an empty string). */
static inline int capguard_storage_cat(seL4_CPtr storage_ep, const char *name,
                                        char *reply_buf)
{
    size_t name_len = 0;
    while (name[name_len] && name_len < STORAGE_MAX_NAME_LEN) {
        name_len++;
    }

    seL4_SetMR(0, STORAGE_REQ_CAT);
    seL4_SetMR(1, (seL4_Word) name_len);
    for (size_t i = 0; i < name_len; i++) {
        seL4_SetMR(2 + i, (seL4_Word) name[i]);
    }
    seL4_MessageInfo_t tag = seL4_MessageInfo_new(0, 0, 0, 2 + name_len);
    seL4_Call(storage_ep, tag);

    seL4_Word reply_len = seL4_GetMR(0);
    if (reply_len == (seL4_Word) -1) {
        reply_buf[0] = '\0';
        return 0;
    }
    if (reply_len > STORAGE_MAX_CONTENT_LEN) {
        reply_len = STORAGE_MAX_CONTENT_LEN;
    }
    for (seL4_Word i = 0; i < reply_len; i++) {
        reply_buf[i] = (char) seL4_GetMR(1 + i);
    }
    reply_buf[reply_len] = '\0';
    return 1;
}

/* Returns 1 on success, 0 on failure (name/content too long, or
 * storage full). */
static inline int capguard_storage_write(seL4_CPtr storage_ep, const char *name,
                                          const char *content)
{
    size_t name_len = strlen(name);
    size_t content_len = strlen(content);
    if (name_len == 0 || name_len > STORAGE_MAX_NAME_LEN ||
        content_len > STORAGE_MAX_CONTENT_LEN) {
        return 0; /* fail loudly instead of silently truncating */
    }

    seL4_SetMR(0, STORAGE_REQ_WRITE);
    seL4_SetMR(1, (seL4_Word) name_len);
    for (size_t i = 0; i < name_len; i++) {
        seL4_SetMR(2 + i, (seL4_Word) name[i]);
    }
    seL4_SetMR(2 + name_len, (seL4_Word) content_len);
    for (size_t i = 0; i < content_len; i++) {
        seL4_SetMR(3 + name_len + i, (seL4_Word) content[i]);
    }
    seL4_MessageInfo_t tag = seL4_MessageInfo_new(0, 0, 0, 3 + name_len + content_len);
    seL4_Call(storage_ep, tag);

    return (seL4_GetMR(0) == 0) ? 1 : 0;
}

/* RM: MR0 = STORAGE_REQ_RM, MR1 = filename length,
 *     MR2..MR(1+namelen) = filename characters.
 *     Reply: MR0 = 0 on success, (seL4_Word)-1 if no such file. */
#define STORAGE_REQ_RM 4

/* Returns 1 if the file was removed, 0 otherwise. */
static inline int capguard_storage_rm(seL4_CPtr storage_ep, const char *name)
{
    size_t name_len = strlen(name);
    if (name_len == 0 || name_len > STORAGE_MAX_NAME_LEN) {
        return 0;
    }
    seL4_SetMR(0, STORAGE_REQ_RM);
    seL4_SetMR(1, (seL4_Word) name_len);
    for (size_t i = 0; i < name_len; i++) {
        seL4_SetMR(2 + i, (seL4_Word) name[i]);
    }
    seL4_MessageInfo_t tag = seL4_MessageInfo_new(0, 0, 0, 2 + name_len);
    seL4_Call(storage_ep, tag);
    return (seL4_GetMR(0) == 0) ? 1 : 0;
}
