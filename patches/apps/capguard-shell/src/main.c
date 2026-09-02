#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sel4/sel4.h>
#include <sel4runtime.h>

#include <capguard_ipc.h>

/* capguard-shell: has NO capability to the serial device and NO
 * allocator/vka/vspace. It owns exactly two capabilities, both
 * granted by root at spawn time:
 *   - an endpoint to capguard-console (all keyboard/screen I/O)
 *   - an endpoint to capguard-worker (the echo utility)
 * This process only ever does application-level work: parsing
 * commands and deciding which utility to call via IPC. It cannot
 * touch hardware directly even if compromised. All wire-protocol
 * details are handled by the shared capguard_ipc.h library. */

static seL4_CPtr console_ep;
static seL4_CPtr echo_ep;

int main(int argc, char *argv[])
{
    if (argc < 3) {
        return -1;
    }

    console_ep = (seL4_CPtr) strtoul(argv[1], NULL, 10);
    echo_ep = (seL4_CPtr) strtoul(argv[2], NULL, 10);

    capguard_print(console_ep, "\nCapGuardOS shell - type 'help' for commands\n");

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
        capguard_printf(console_ep, "\r\x1b[K%s%s", PROMPT, line_buf);
        int move_left = line_len - cursor_pos;
        for (int i = 0; i < move_left; i++) {
            capguard_print(console_ep, "\x1b[D");
        }
    }

    capguard_print(console_ep, PROMPT);

    while (1) {
        int c = capguard_getchar(console_ep);

        if (c == 0x1b) {
            int c1 = capguard_getchar(console_ep);
            if (c1 != '[') {
                continue;
            }
            int c2 = capguard_getchar(console_ep);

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
                    capguard_print(console_ep, "\x1b[C");
                }
            } else if (c2 == 'D') {
                if (cursor_pos > 0) {
                    cursor_pos--;
                    capguard_print(console_ep, "\x1b[D");
                }
            }
            continue;
        }

        if (c == '\r' || c == '\n') {
            capguard_putchar(console_ep, '\n');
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
                capguard_print(console_ep, "Available commands:\n");
                capguard_print(console_ep, "  help          - show this message\n");
                capguard_print(console_ep, "  whoami        - show which process you are talking to\n");
                capguard_print(console_ep, "  echo <text>   - print back <text>\n");
            } else if (strcmp(line_buf, "whoami") == 0) {
                capguard_print(console_ep, "capguard-shell (isolated process, no serial capability, "
                                            "talks to console+echo via IPC only)\n");
            } else if (strncmp(line_buf, "echo ", 5) == 0) {
                const char *text = line_buf + 5;
                size_t text_len = strlen(text);
                char reply_buf[ECHO_MAX_LEN + 1];
                capguard_echo_call(echo_ep, text, text_len, reply_buf);
                capguard_printf(console_ep, "%s\n", reply_buf);
            } else if (strncmp(line_buf, "echo", 4) == 0 && line_buf[4] == '\0') {
                capguard_print(console_ep, "\n");
            } else {
                capguard_printf(console_ep, "Unknown command: %s (type 'help')\n", line_buf);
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
            capguard_print(console_ep, PROMPT);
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
