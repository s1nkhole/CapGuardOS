#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <assert.h>

#include <sel4runtime.h>
#include <sel4/sel4.h>

#include <allocman/bootstrap.h>
#include <allocman/vka.h>

#include <sel4utils/vspace.h>
#include <sel4utils/process.h>

#include <simple/simple.h>
#include <simple-default/simple-default.h>

#include <vka/object.h>
#include <vka/capops.h>

#include <vspace/vspace.h>

#include <utils/util.h>

/* --- Static allocator bootstrap memory (unchanged from before) --- */
#define ALLOCATOR_STATIC_POOL_SIZE ((1 << seL4_PageBits) * 20)
static char allocator_mem_pool[ALLOCATOR_STATIC_POOL_SIZE];

#define ALLOCATOR_VIRTUAL_POOL_SIZE ((1 << seL4_PageBits) * 100)

static sel4utils_alloc_data_t vspace_data;

typedef struct capguard_env {
    simple_t simple;
    vka_t vka;
    vspace_t vspace;
} capguard_env_t;

static capguard_env_t env;

/* Physical base address of the PL011 UART on the qemu-arm-virt
 * platform. This is a fixed, known-good address for this specific
 * QEMU machine model (not auto-detected - if this build targets a
 * different platform later, this must change). */
#define UART_PADDR 0x09000000UL

/* Console IPC protocol - must match capguard-console/src/main.c */
#define REQ_PUTCHAR 1
#define REQ_GETCHAR 2

static seL4_CPtr console_ep;

static void capguard_exit(int code)
{
    seL4_TCB_Suspend(seL4_CapInitThreadTCB);
}

/* --- Console helpers: root has NO direct serial access anymore.
 * Every character in or out goes through IPC to capguard-console. --- */

static void csl_putchar(char c)
{
    seL4_SetMR(0, REQ_PUTCHAR);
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

/* printf-style helper: formats into a local buffer with vsnprintf
 * (pure string formatting, no device I/O, safe to use freely), then
 * streams the result out char-by-char via csl_putchar. */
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
    seL4_SetMR(0, REQ_GETCHAR);
    seL4_MessageInfo_t tag = seL4_MessageInfo_new(0, 0, 0, 1);
    seL4_Call(console_ep, tag);
    return (int) seL4_GetMR(0);
}

static void init_env(capguard_env_t *env, seL4_BootInfo *info)
{
    allocman_t *allocman;
    reservation_t virtual_reservation;
    int error;

    simple_default_init_bootinfo(&env->simple, info);

    allocman = bootstrap_use_current_simple(&env->simple,
                                             ALLOCATOR_STATIC_POOL_SIZE,
                                             allocator_mem_pool);
    if (allocman == NULL) {
        seL4_DebugPutString("Failed to create allocman\n");
        while (1);
    }

    allocman_make_vka(&env->vka, allocman);

    error = sel4utils_bootstrap_vspace_with_bootinfo_leaky(
        &env->vspace, &vspace_data, simple_get_pd(&env->simple),
        &env->vka, info);
    if (error) {
        seL4_DebugPutString("Failed to bootstrap vspace\n");
        while (1);
    }

    void *vaddr;
    virtual_reservation = vspace_reserve_range(&env->vspace,
                                                ALLOCATOR_VIRTUAL_POOL_SIZE,
                                                seL4_AllRights, 1, &vaddr);
    if (virtual_reservation.res == 0) {
        seL4_DebugPutString("Failed to reserve virtual memory for allocator\n");
        while (1);
    }

    bootstrap_configure_virtual_pool(allocman, vaddr,
                                      ALLOCATOR_VIRTUAL_POOL_SIZE,
                                      simple_get_pd(&env->simple));
}

int main(void)
{
    sel4runtime_set_exit(capguard_exit);

    seL4_BootInfo *info = sel4runtime_bootinfo();

    /* Step 1: bootstrap allocator/vka/vspace. Only DebugPutString
     * is available for diagnostics until capguard-console exists. */
    init_env(&env, info);
    seL4_DebugPutString("root: allocator/vka/vspace ready\n");

    /* --- Step 2: get a Frame capability over the UART's physical
     * page, and map it into capguard-console's (not root's!)
     * vspace. Root only ever touches this frame to hand it off. --- */
    vka_object_t uart_frame;
    int error = vka_alloc_frame_at(&env.vka, seL4_PageBits, UART_PADDR, &uart_frame);
    if (error) {
        seL4_DebugPutString("root: FAILED to get UART frame cap (vka_alloc_frame_at)\n");
        while (1);
    }
    seL4_DebugPutString("root: got UART frame capability\n");

    /* Step 3: configure the isolated console process (own cspace + vspace). */
    sel4utils_process_t console_process;
    error = sel4utils_configure_process(&console_process, &env.vka,
                                         &env.vspace, "capguard-console");
    if (error) {
        seL4_DebugPutString("root: FAILED to configure capguard-console process\n");
        while (1);
    }

    /* Map the UART frame into the CONSOLE's vspace, device memory
     * (cacheable = 0), returning the vaddr it landed at there. */
    void *uart_vaddr = vspace_map_pages(&console_process.vspace, &uart_frame.cptr,
                                         NULL, seL4_AllRights, 1, seL4_PageBits, 0);
    if (uart_vaddr == NULL) {
        seL4_DebugPutString("root: FAILED to map UART frame into console vspace\n");
        while (1);
    }
    seL4_DebugPutString("root: UART frame mapped into console's address space\n");

    /* Step 4: give the console process exactly one more capability -
     * an IPC endpoint - and nothing else besides the UART frame. */
    vka_object_t console_ep_object;
    error = vka_alloc_endpoint(&env.vka, &console_ep_object);
    if (error) {
        seL4_DebugPutString("root: FAILED to allocate console endpoint\n");
        while (1);
    }
    console_ep = console_ep_object.cptr;

    seL4_CPtr console_child_ep_slot = sel4utils_copy_cap_to_process(
        &console_process, &env.vka, console_ep_object.cptr);

    char console_ep_str[32];
    char console_vaddr_str[32];
    snprintf(console_ep_str, sizeof(console_ep_str), "%lu", (unsigned long) console_child_ep_slot);
    snprintf(console_vaddr_str, sizeof(console_vaddr_str), "%lx", (unsigned long) uart_vaddr);
    char *console_argv[] = { "capguard-console", console_ep_str, console_vaddr_str };

    error = sel4utils_spawn_process_v(&console_process, &env.vka, &env.vspace,
                                       3, console_argv, 1);
    if (error) {
        seL4_DebugPutString("root: FAILED to spawn capguard-console\n");
        while (1);
    }
    seL4_DebugPutString("root: capguard-console spawned - switching to IPC console from here\n");

    /* From this point on, root NEVER touches the UART directly.
     * All output/input goes through csl_print/csl_printf/csl_getchar. */

    csl_print("\n");
    csl_print("CapGuardOS root task started\n");
    csl_print("=============================\n");
    csl_print("Console I/O now provided by isolated capguard-console (Step A complete).\n");

    /* --- Step 5: set up the echo worker exactly as in Step C --- */
    vka_object_t ep_object;
    error = vka_alloc_endpoint(&env.vka, &ep_object);
    ZF_LOGF_IF(error, "Failed to allocate echo endpoint");
    csl_print("Created echo IPC endpoint.\n");

    sel4utils_process_t worker_process;
    error = sel4utils_configure_process(&worker_process, &env.vka,
                                         &env.vspace, "capguard-worker");
    ZF_LOGF_IF(error, "Failed to configure capguard-worker process");

    seL4_CPtr child_ep_slot = sel4utils_copy_cap_to_process(&worker_process,
                                                             &env.vka,
                                                             ep_object.cptr);
    char slot_str[32];
    snprintf(slot_str, sizeof(slot_str), "%lu", (unsigned long) child_ep_slot);
    char *worker_argv[] = { "capguard-worker", slot_str };

    error = sel4utils_spawn_process_v(&worker_process, &env.vka, &env.vspace,
                                       2, worker_argv, 1);
    ZF_LOGF_IF(error, "Failed to spawn capguard-worker process");
    csl_print("Echo worker process started (isolated).\n");

    csl_print("CapGuardOS is alive.\n");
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
                csl_print("capguard-root (rootserver, full capability set)\n");
            } else if (strncmp(line_buf, "echo ", 5) == 0) {
                const char *text = line_buf + 5;
                size_t text_len = strlen(text);
                if (text_len > 100) {
                    text_len = 100;
                }

                seL4_SetMR(0, (seL4_Word) text_len);
                for (size_t i = 0; i < text_len; i++) {
                    seL4_SetMR(1 + i, (seL4_Word) text[i]);
                }
                seL4_MessageInfo_t call_tag = seL4_MessageInfo_new(0, 0, 0, text_len + 1);
                seL4_Call(ep_object.cptr, call_tag);

                seL4_Word reply_len = seL4_GetMR(0);
                if (reply_len > 100) {
                    reply_len = 100;
                }
                char reply_buf[128];
                for (seL4_Word i = 0; i < reply_len; i++) {
                    reply_buf[i] = (char) seL4_GetMR(1 + i);
                }
                reply_buf[reply_len] = '\0';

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
