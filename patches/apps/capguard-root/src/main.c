#include <stdio.h>
#include <stdlib.h>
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

/* capguard-root: PURE DISPATCHER. Bootstraps the allocator/vka/
 * vspace, creates every other component, grants each one the
 * minimal set of capabilities it needs, then gets out of the way.
 * It performs no application logic and, after this point, has no
 * ability to communicate with the user (no serial cap, no shell
 * loop) - all of that lives in isolated child processes. */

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

/* Physical base address of the PL011 UART on qemu-arm-virt. */
#define UART_PADDR 0x09000000UL

static void capguard_exit(int code)
{
    seL4_TCB_Suspend(seL4_CapInitThreadTCB);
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
        seL4_DebugPutString("root: FAILED to create allocman\n");
        while (1);
    }

    allocman_make_vka(&env->vka, allocman);

    error = sel4utils_bootstrap_vspace_with_bootinfo_leaky(
        &env->vspace, &vspace_data, simple_get_pd(&env->simple),
        &env->vka, info);
    if (error) {
        seL4_DebugPutString("root: FAILED to bootstrap vspace\n");
        while (1);
    }

    void *vaddr;
    virtual_reservation = vspace_reserve_range(&env->vspace,
                                                ALLOCATOR_VIRTUAL_POOL_SIZE,
                                                seL4_AllRights, 1, &vaddr);
    if (virtual_reservation.res == 0) {
        seL4_DebugPutString("root: FAILED to reserve virtual memory for allocator\n");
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

    init_env(&env, info);
    seL4_DebugPutString("root: allocator/vka/vspace ready\n");

    /* --- Spawn capguard-console: gets the UART frame + one endpoint --- */
    vka_object_t uart_frame;
    int error = vka_alloc_frame_at(&env.vka, seL4_PageBits, UART_PADDR, &uart_frame);
    if (error) {
        seL4_DebugPutString("root: FAILED to get UART frame cap\n");
        while (1);
    }

    sel4utils_process_t console_process;
    error = sel4utils_configure_process(&console_process, &env.vka,
                                         &env.vspace, "capguard-console");
    if (error) {
        seL4_DebugPutString("root: FAILED to configure capguard-console\n");
        while (1);
    }

    void *uart_vaddr = vspace_map_pages(&console_process.vspace, &uart_frame.cptr,
                                         NULL, seL4_AllRights, 1, seL4_PageBits, 0);
    if (uart_vaddr == NULL) {
        seL4_DebugPutString("root: FAILED to map UART frame into console vspace\n");
        while (1);
    }

    vka_object_t console_ep_object;
    error = vka_alloc_endpoint(&env.vka, &console_ep_object);
    if (error) {
        seL4_DebugPutString("root: FAILED to allocate console endpoint\n");
        while (1);
    }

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
    seL4_DebugPutString("root: capguard-console spawned\n");

    /* --- Spawn capguard-worker (echo utility): one endpoint --- */
    vka_object_t echo_ep_object;
    error = vka_alloc_endpoint(&env.vka, &echo_ep_object);
    if (error) {
        seL4_DebugPutString("root: FAILED to allocate echo endpoint\n");
        while (1);
    }

    sel4utils_process_t worker_process;
    error = sel4utils_configure_process(&worker_process, &env.vka,
                                         &env.vspace, "capguard-worker");
    if (error) {
        seL4_DebugPutString("root: FAILED to configure capguard-worker\n");
        while (1);
    }

    seL4_CPtr worker_child_ep_slot = sel4utils_copy_cap_to_process(
        &worker_process, &env.vka, echo_ep_object.cptr);

    char worker_ep_str[32];
    snprintf(worker_ep_str, sizeof(worker_ep_str), "%lu", (unsigned long) worker_child_ep_slot);
    char *worker_argv[] = { "capguard-worker", worker_ep_str };

    error = sel4utils_spawn_process_v(&worker_process, &env.vka, &env.vspace,
                                       2, worker_argv, 1);
    if (error) {
        seL4_DebugPutString("root: FAILED to spawn capguard-worker\n");
        while (1);
    }
    seL4_DebugPutString("root: capguard-worker spawned\n");

    /* --- Spawn capguard-shell: gets copies of BOTH the console
     * endpoint and the echo endpoint. This is the only component
     * with two capabilities besides root itself - it needs to talk
     * to both the user (via console) and utilities (via echo). It
     * has NO serial capability and NO allocator/vka/vspace of its
     * own; those stay exclusively with root and console. --- */
    sel4utils_process_t shell_process;
    error = sel4utils_configure_process(&shell_process, &env.vka,
                                         &env.vspace, "capguard-shell");
    if (error) {
        seL4_DebugPutString("root: FAILED to configure capguard-shell\n");
        while (1);
    }

    seL4_CPtr shell_console_ep_slot = sel4utils_copy_cap_to_process(
        &shell_process, &env.vka, console_ep_object.cptr);
    seL4_CPtr shell_echo_ep_slot = sel4utils_copy_cap_to_process(
        &shell_process, &env.vka, echo_ep_object.cptr);

    char shell_console_ep_str[32];
    char shell_echo_ep_str[32];
    snprintf(shell_console_ep_str, sizeof(shell_console_ep_str), "%lu",
             (unsigned long) shell_console_ep_slot);
    snprintf(shell_echo_ep_str, sizeof(shell_echo_ep_str), "%lu",
             (unsigned long) shell_echo_ep_slot);
    char *shell_argv[] = { "capguard-shell", shell_console_ep_str, shell_echo_ep_str };

    error = sel4utils_spawn_process_v(&shell_process, &env.vka, &env.vspace,
                                       3, shell_argv, 1);
    if (error) {
        seL4_DebugPutString("root: FAILED to spawn capguard-shell\n");
        while (1);
    }
    seL4_DebugPutString("root: capguard-shell spawned - root stepping aside now\n");

    /* Root's job is done. It holds the allocator/vka/master
     * capabilities but performs no further application-level work.
     * It never touches the console again from this point on.
     *
     * IMPORTANT: we suspend root's own TCB instead of looping on
     * seL4_Yield(). seL4_Yield() only cycles the ready queue WITHIN
     * root's own priority level - it does not block root, so if any
     * child process was configured with a LOWER priority than root
     * (a common default, since a parent cannot grant a priority
     * higher than its own), that child would starve forever: root
     * keeps re-entering the ready queue instead of ever truly
     * yielding the CPU to a lower-priority thread. Suspending root's
     * TCB removes it from scheduling entirely, which is the correct
     * way for a "pure dispatcher" to actually get out of the way. */
    seL4_TCB_Suspend(seL4_CapInitThreadTCB);

    return 0;
}
