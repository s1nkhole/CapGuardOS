#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <sel4/sel4.h>
#include <sel4runtime.h>

/* capguard-shell: has NO capability to the serial device and NO
 * allocator/vka/vspace. It owns exactly two capabilities, both
 * granted by root at spawn time:
 *   - an endpoint to capguard-console (all keyboard/screen I/O)
 *   - an endpoint to capguard-worker (the echo utility)
 * This process only ever does application-level work: parsing
 * commands and deciding which utility to call via IPC. It cannot
 * touch hardware directly even if compromised. */

/* Console IPC protocol - must match capguard-console/src/main.c */
#define CONSOLE_REQ_PUTCHAR 1
#define CONSOLE_REQ_GETCHAR 2

static seL4_CPtr console_ep;
static seL4_CPtr echo_ep;

static void csl_putchar(char c)
{
    seL4_SetMR(0, CONSOLE_REQ_PUTCHAR);
    seL4_SetMR(1, (seL4_Word) c);
    seL4_MessageInfo_t tag = seL4_MessageInfo_new(0, 0, 0, 2);
    seL4_Call(console_ep, tag);
}

static void csl_print(const char *s)
{
    while (*s) {
        csl_putchar(*s++);
    }
}

/* Pure string formatting (vsnprintf touches no device, only a local
 * buffer), then streamed out char-by-char via the console IPC. */
static void csl_printf(const char *fmt, ...)
{
    char buf[256];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    csl_print(buf);
}

static int csl_getchar(void)
{
    seL4_SetMR(0, CONSOLE_REQ_GETCHAR);
    seL4_MessageInfo_t tag = seL4_MessageInfo_new(0, 0, 0, 1);
    seL4_Call(console_ep, tag);
    return (int) seL4_GetMR(0);
}

/* Calls the isolated echo utility over IPC. text_len is capped to
 * 100 by the caller before this is invoked. Result is written into
 * reply_buf (must be at least 101 bytes), null-terminated. */
static void echo_call(const char *text, size_t text_len, char *reply_buf)
{
    seL4_SetMR(0, (seL4_Word) text_len);
    for (size_t i = 0; i < text_len; i++) {
        seL4_SetMR(1 + i, (seL4_Word) text[i]);
    }
    seL4_MessageInfo_t call_tag = seL4_MessageInfo_new(0, 0, 0, text_len + 1);
    seL4_Call(echo_ep, call_tag);

    seL4_Word reply_len = seL4_GetMR(0);
    if (reply_len > 100) {
        reply_len = 100;
    }
    for (seL4_Word i = 0; i < reply_len; i++) {
        reply_buf[i] = (char) seL4_GetMR(1 + i);
    }
    reply_buf[reply_len] = '\0';
}

int main(int argc, char *argv[])
{
    if (argc < 3) {
        return -1;
    }

    console_ep = (seL4_CPtr) strtoul(argv[1], NULL, 10);
    echo_ep = (seL4_CPtr) strtoul(argv[2], NULL, 10);

    csl_print("\nCapGuardOS shell - type 'help' for commands\n");

    #define SHELL_LINE_MAX 128
    #define HISTORY_MAX 16

    char line_buf[SHELL_LINE_MAX];
    int line_len = 0;
    int cursor_pos = 0;

    char history[HISTORY_MAX][SHELL_LINE_MAX];
    int history_count = 0;
    int history_pos = 0;

    const char *PROMPT = "capguard> ";

    void redraw_line(void) {
        csl_printf("\r\x1b[K%s%s", PROMPT, line_buf);
        int move_left = line_len - cursor_pos;
        for (int i = 0; i < move_left; i++) {
            csl_print("\x1b[D");
        }
    }

    csl_print(PROMPT);

    while (1) {
        int c = csl_getchar();

        if (c == 0x1b) {
            int c1 = csl_getchar();
            if (c1 != '[') {
                continue;
            }
            int c2 = csl_getchar();

            if (c2 == 'A') {
                if (history_count > 0 && history_pos > 0) {
                    history_pos--;
                    strcpy(line_buf, history[history_pos]);
                    line_len = strlen(line_buf);
                    cursor_pos = line_len;
                    redraw_line();
                }
            } else if (c2 == 'B') {
                if (history_pos < history_count - 1) {
                    history_pos++;
                    strcpy(line_buf, history[history_pos]);
                    line_len = strlen(line_buf);
                    cursor_pos = line_len;
                    redraw_line();
                } else if (history_pos == history_count - 1) {
                    history_pos++;
                    line_buf[0] = '\0';
                    line_len = 0;
                    cursor_pos = 0;
                    redraw_line();
                }
            } else if (c2 == 'C') {
                if (cursor_pos < line_len) {
                    cursor_pos++;
                    csl_print("\x1b[C");
                }
            } else if (c2 == 'D') {
                if (cursor_pos > 0) {
                    cursor_pos--;
                    csl_print("\x1b[D");
                }
            }
            continue;
        }

        if (c == '\r' || c == '\n') {
            csl_putchar('\n');
            line_buf[line_len] = '\0';

            while (line_len > 0 && line_buf[line_len - 1] == ' ') {
                line_len--;
                line_buf[line_len] = '\0';
            }
            char *trimmed = line_buf;
            while (*trimmed == ' ') {
                trimmed++;
            }
            if (trimmed != line_buf) {
                memmove(line_buf, trimmed, strlen(trimmed) + 1);
                line_len = strlen(line_buf);
            }

            if (line_len == 0) {
                /* empty line */
            } else if (strcmp(line_buf, "help") == 0) {
                csl_print("Available commands:\n");
                csl_print("  help          - show this message\n");
                csl_print("  whoami        - show which process you are talking to\n");
                csl_print("  echo <text>   - print back <text>\n");
            } else if (strcmp(line_buf, "whoami") == 0) {
                csl_print("capguard-shell (isolated process, no serial capability, "
                          "talks to console+echo via IPC only)\n");

            } else if (strncmp(line_buf, "echo ", 5) == 0) {
                const char *text = line_buf + 5;
                size_t text_len = strlen(text);
                if (text_len > 100) {
                    text_len = 100;
                }
                char reply_buf[128];
                echo_call(text, text_len, reply_buf);
                csl_printf("%s\n", reply_buf);
            } else if (strncmp(line_buf, "echo", 4) == 0 && line_buf[4] == '\0') {
                csl_print("\n");
            } else {
                csl_printf("Unknown command: %s (type 'help')\n", line_buf);
            }

            if (line_len > 0) {
                if (history_count < HISTORY_MAX) {
                    strcpy(history[history_count], line_buf);
                    history_count++;
                } else {
                    for (int i = 1; i < HISTORY_MAX; i++) {
                        strcpy(history[i - 1], history[i]);
                    }
                    strcpy(history[HISTORY_MAX - 1], line_buf);
                }
                history_pos = history_count;
            }

            line_len = 0;
            cursor_pos = 0;
            csl_print(PROMPT);
        } else if (c == 127 || c == 8) {
            if (cursor_pos > 0) {
                memmove(&line_buf[cursor_pos - 1], &line_buf[cursor_pos], line_len - cursor_pos);
                line_len--;
                cursor_pos--;
                line_buf[line_len] = '\0';
                redraw_line();
            }
        } else if (line_len < SHELL_LINE_MAX - 1) {
            memmove(&line_buf[cursor_pos + 1], &line_buf[cursor_pos], line_len - cursor_pos);
            line_buf[cursor_pos] = (char) c;
            line_len++;
            cursor_pos++;
            line_buf[line_len] = '\0';
            redraw_line();
        }
    }

    return 0;
}
