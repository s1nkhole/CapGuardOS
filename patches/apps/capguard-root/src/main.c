#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>

#include <sel4runtime.h>
#include <arch_stdio.h>
#include <sel4/sel4.h>

#include <allocman/bootstrap.h>
#include <allocman/vka.h>

#include <sel4platsupport/platsupport.h>
#include <sel4platsupport/io.h>

#include <sel4utils/vspace.h>
#include <sel4utils/process.h>

#include <simple/simple.h>
#include <simple-default/simple-default.h>

#include <vka/object.h>
#include <vka/capops.h>

#include <vspace/vspace.h>

#include <utils/util.h>

#define ALLOCATOR_STATIC_POOL_SIZE ((1 << seL4_PageBits) * 20)
static char allocator_mem_pool[ALLOCATOR_STATIC_POOL_SIZE];

#define ALLOCATOR_VIRTUAL_POOL_SIZE ((1 << seL4_PageBits) * 100)

static sel4utils_alloc_data_t vspace_data;

typedef struct capguard_env {
    simple_t simple;
    vka_t vka;
    vspace_t vspace;
    ps_io_ops_t ops;
} capguard_env_t;

static capguard_env_t env;

static void capguard_exit(int code)
{
    seL4_TCB_Suspend(seL4_CapInitThreadTCB);
}

/* IMPORTANT: no printf() calls anywhere in this function or before
 * platsupport_serial_setup_simple() is called in main(). An early
 * printf would lazily trigger __serial_setup() via a fallback path
 * using its own temporary vka/simple, which then conflicts with our
 * explicit, proper serial setup below (causing "Destination not
 * empty" cap errors). */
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

    error = sel4platsupport_new_io_ops(&env->vspace, &env->vka,
                                        &env->simple, &env->ops);
    if (error) {
        seL4_DebugPutString("Failed to initialise IO ops\n");
        while (1);
    }
}

int main(void)
{
    sel4runtime_set_exit(capguard_exit);

    seL4_BootInfo *info = platsupport_get_bootinfo();

    /* Step 1: bootstrap allocator/vka/vspace. No printf yet. */
    init_env(&env, info);

    /* Step 2: set up the REAL serial device, before any printf call
     * anywhere in this process triggers the lazy fallback path. */
    int serial_error = platsupport_serial_setup_simple(&env.vspace, &env.simple, &env.vka);
    if (serial_error) {
        seL4_DebugPutString("Failed to set up real serial driver\n");
        while (1);
    }

    /* From here on, printf/getchar use the REAL serial device.
     * Disable stdout buffering so each typed character is echoed
     * immediately, instead of waiting for a newline or full buffer. */
    setvbuf(stdout, NULL, _IONBF, 0);

    printf("\n");
    printf("CapGuardOS root task started (REAL serial output)\n");
    printf("====================================================\n");
    printf("Allocator, VKA and VSpace initialised.\n");

    vka_object_t ep_object;
    int error = vka_alloc_endpoint(&env.vka, &ep_object);
    ZF_LOGF_IF(error, "Failed to allocate endpoint");
    printf("Created IPC endpoint.\n");

    sel4utils_process_t worker_process;
    error = sel4utils_configure_process(&worker_process, &env.vka,
                                         &env.vspace, "capguard-worker");
    ZF_LOGF_IF(error, "Failed to configure capguard-worker process");
    printf("Configured isolated worker process (own cspace + vspace).\n");

    seL4_CPtr child_ep_slot = sel4utils_copy_cap_to_process(&worker_process,
                                                             &env.vka,
                                                             ep_object.cptr);
    printf("Granted worker exactly one capability (endpoint) at child slot %lu.\n",
           (unsigned long) child_ep_slot);

    char slot_str[32];
    snprintf(slot_str, sizeof(slot_str), "%lu", (unsigned long) child_ep_slot);
    char *worker_argv[] = { "capguard-worker", slot_str };

    error = sel4utils_spawn_process_v(&worker_process, &env.vka, &env.vspace,
                                       2, worker_argv, 1);
    ZF_LOGF_IF(error, "Failed to spawn capguard-worker process");
    printf("Worker process started (isolated: own cspace, own vspace).\n");

    seL4_Word sender_badge;
    seL4_Recv(ep_object.cptr, &sender_badge);
    seL4_Word received_value = seL4_GetMR(0);

    printf("Root task received message from ISOLATED worker: %lu\n",
           (unsigned long) received_value);
    printf("CapGuardOS is alive - now with real serial I/O.\n");

    printf("\nCapGuardOS shell - type 'help' for commands\n");
    printf("capguard> ");

    char line_buf[128];
    int line_len = 0;

    while (1) {
        int c = __arch_getchar();
        if (c == EOF) {
            continue;
        }

        if (c == '\r' || c == '\n') {
            putchar('\n');
            line_buf[line_len] = '\0';

            /* Trim trailing spaces so "whoami " matches "whoami". */
            while (line_len > 0 && line_buf[line_len - 1] == ' ') {
                line_len--;
                line_buf[line_len] = '\0';
            }

            /* Trim leading spaces so "   whoami" matches "whoami" too. */
            char *trimmed = line_buf;
            while (*trimmed == ' ') {
                trimmed++;
            }
            if (trimmed != line_buf) {
                memmove(line_buf, trimmed, strlen(trimmed) + 1);
                line_len = strlen(line_buf);
            }

            if (line_len == 0) {
                /* empty line, just reprint prompt */
            } else if (strcmp(line_buf, "help") == 0) {
                printf("Available commands:\n");
                printf("  help          - show this message\n");
                printf("  whoami        - show which process you are talking to\n");
                printf("  echo <text>   - print back <text>\n");
            } else if (strcmp(line_buf, "whoami") == 0) {
                printf("capguard-root (rootserver, full capability set)\n");
            } else if (strncmp(line_buf, "echo ", 5) == 0) {
                printf("%s\n", line_buf + 5);
            } else if (strncmp(line_buf, "echo", 4) == 0 && line_buf[4] == '\0') {
                printf("\n");
            } else {
                printf("Unknown command: %s (type 'help')\n", line_buf);
            }

            line_len = 0;
            printf("capguard> ");
        } else if (c == 127 || c == 8) {
            /* backspace/delete */
            if (line_len > 0) {
                line_len--;
                printf("\b \b");
            }
        } else if (line_len < (int)(sizeof(line_buf) - 1)) {
            line_buf[line_len++] = (char) c;
            putchar(c);
        }
    }

    return 0;
}
