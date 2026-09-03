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
#include <vka/object_capops.h>

#include <vspace/vspace.h>

#include <utils/util.h>

/* capguard-root: PURE DISPATCHER + FAULT SUPERVISOR. Bootstraps the
 * allocator/vka/vspace, creates every other component, grants each
 * one the minimal set of capabilities it needs, then stays alive
 * ONLY to watch for crashes: it holds a badged fault endpoint for
 * every child, so if any isolated component hits an unhandled fault,
 * root is notified by the kernel itself and can report which
 * component died and why - without that crash bringing down the rest
 * of the system. Root performs no other application logic and has no
 * serial capability. */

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

/* Badges identifying which component a fault came from. Badge 0 is
 * reserved by seL4 semantics (an unbadged cap sends badge 0), so we
 * start numbering from 1. */
#define FAULT_BADGE_CONSOLE 1
#define FAULT_BADGE_WORKER  2
#define FAULT_BADGE_SHELL   3
#define FAULT_BADGE_STORAGE 4

static char *fault_badge_name(seL4_Word badge)
{
    switch (badge) {
    case FAULT_BADGE_CONSOLE: return "capguard-console";
    case FAULT_BADGE_WORKER:  return "capguard-worker";
    case FAULT_BADGE_SHELL:   return "capguard-shell";
    case FAULT_BADGE_STORAGE: return "capguard-storage";
    default:                  return "UNKNOWN component";
    }
}

/* Prints a short, human-readable label for the fault type carried in
 * a fault seL4_MessageInfo_t label. These labels are defined by the
 * kernel's fault ABI (seL4_Fault_*). */
static char *fault_label_name(seL4_Word label)
{
    switch (label) {
    case seL4_Fault_VMFault:        return "VM fault (bad memory access)";
    case seL4_Fault_UnknownSyscall: return "unknown syscall";
    case seL4_Fault_UserException:  return "user exception (e.g. illegal instruction)";
    case seL4_Fault_CapFault:       return "capability fault (bad/missing capability)";
    default:                        return "unrecognised fault type";
    }
}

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

    /* --- Shared supervisor fault endpoint + one badged capability
     * per child (badges minted in root's own cspace). --- */
    vka_object_t fault_ep_object;
    int error = vka_alloc_endpoint(&env.vka, &fault_ep_object);
    if (error) {
        seL4_DebugPutString("root: FAILED to allocate supervisor fault endpoint\n");
        while (1);
    }

    cspacepath_t console_fault_path, worker_fault_path, shell_fault_path, storage_fault_path;
    error = vka_mint_object(&env.vka, &fault_ep_object, &console_fault_path,
                             seL4_AllRights, FAULT_BADGE_CONSOLE);
    ZF_LOGF_IF(error, "Failed to mint console fault cap");
    error = vka_mint_object(&env.vka, &fault_ep_object, &worker_fault_path,
                             seL4_AllRights, FAULT_BADGE_WORKER);
    ZF_LOGF_IF(error, "Failed to mint worker fault cap");
    error = vka_mint_object(&env.vka, &fault_ep_object, &shell_fault_path,
                             seL4_AllRights, FAULT_BADGE_SHELL);
    ZF_LOGF_IF(error, "Failed to mint shell fault cap");
    error = vka_mint_object(&env.vka, &fault_ep_object, &storage_fault_path,
                             seL4_AllRights, FAULT_BADGE_STORAGE);
    ZF_LOGF_IF(error, "Failed to mint storage fault cap");

    vka_object_t console_fault_ep = { .cptr = console_fault_path.capPtr };
    vka_object_t worker_fault_ep  = { .cptr = worker_fault_path.capPtr };
    vka_object_t shell_fault_ep   = { .cptr = shell_fault_path.capPtr };
    vka_object_t storage_fault_ep = { .cptr = storage_fault_path.capPtr };

    seL4_DebugPutString("root: supervisor fault endpoint ready, badged caps minted\n");

    /* --- Spawn capguard-console --- */
    vka_object_t uart_frame;
    error = vka_alloc_frame_at(&env.vka, seL4_PageBits, UART_PADDR, &uart_frame);
    if (error) {
        seL4_DebugPutString("root: FAILED to get UART frame cap\n");
        while (1);
    }

    sel4utils_process_config_t console_config = process_config_default_simple(
        &env.simple, "capguard-console", seL4_MaxPrio);
    console_config = process_config_fault_endpoint(console_config, console_fault_ep);

    sel4utils_process_t console_process;
    error = sel4utils_configure_process_custom(&console_process, &env.vka,
                                                &env.vspace, console_config);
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

    /* --- Spawn capguard-worker (echo utility) --- */
    vka_object_t echo_ep_object;
    error = vka_alloc_endpoint(&env.vka, &echo_ep_object);
    if (error) {
        seL4_DebugPutString("root: FAILED to allocate echo endpoint\n");
        while (1);
    }

    sel4utils_process_config_t worker_config = process_config_default_simple(
        &env.simple, "capguard-worker", seL4_MaxPrio - 1);
    worker_config = process_config_fault_endpoint(worker_config, worker_fault_ep);

    sel4utils_process_t worker_process;
    error = sel4utils_configure_process_custom(&worker_process, &env.vka,
                                                &env.vspace, worker_config);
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

    /* --- Spawn capguard-storage (in-memory filesystem) --- */
    vka_object_t storage_ep_object;
    error = vka_alloc_endpoint(&env.vka, &storage_ep_object);
    if (error) {
        seL4_DebugPutString("root: FAILED to allocate storage endpoint\n");
        while (1);
    }

    sel4utils_process_config_t storage_config = process_config_default_simple(
        &env.simple, "capguard-storage", seL4_MaxPrio - 1);
    storage_config = process_config_fault_endpoint(storage_config, storage_fault_ep);

    sel4utils_process_t storage_process;
    error = sel4utils_configure_process_custom(&storage_process, &env.vka,
                                                &env.vspace, storage_config);
    if (error) {
        seL4_DebugPutString("root: FAILED to configure capguard-storage\n");
        while (1);
    }

    seL4_CPtr storage_child_ep_slot = sel4utils_copy_cap_to_process(
        &storage_process, &env.vka, storage_ep_object.cptr);

    char storage_ep_str[32];
    snprintf(storage_ep_str, sizeof(storage_ep_str), "%lu", (unsigned long) storage_child_ep_slot);
    char *storage_argv[] = { "capguard-storage", storage_ep_str };

    error = sel4utils_spawn_process_v(&storage_process, &env.vka, &env.vspace,
                                       2, storage_argv, 1);
    if (error) {
        seL4_DebugPutString("root: FAILED to spawn capguard-storage\n");
        while (1);
    }
    seL4_DebugPutString("root: capguard-storage spawned\n");

    /* --- Spawn capguard-shell: endpoints to console + worker +
     * storage, fault handler set to the badged shell fault cap --- */
    sel4utils_process_config_t shell_config = process_config_default_simple(
        &env.simple, "capguard-shell", seL4_MaxPrio - 1);
    shell_config = process_config_fault_endpoint(shell_config, shell_fault_ep);

    sel4utils_process_t shell_process;
    error = sel4utils_configure_process_custom(&shell_process, &env.vka,
                                                &env.vspace, shell_config);
    if (error) {
        seL4_DebugPutString("root: FAILED to configure capguard-shell\n");
        while (1);
    }

    seL4_CPtr shell_console_ep_slot = sel4utils_copy_cap_to_process(
        &shell_process, &env.vka, console_ep_object.cptr);
    seL4_CPtr shell_echo_ep_slot = sel4utils_copy_cap_to_process(
        &shell_process, &env.vka, echo_ep_object.cptr);
    seL4_CPtr shell_storage_ep_slot = sel4utils_copy_cap_to_process(
        &shell_process, &env.vka, storage_ep_object.cptr);

    char shell_console_ep_str[32];
    char shell_echo_ep_str[32];
    char shell_storage_ep_str[32];
    snprintf(shell_console_ep_str, sizeof(shell_console_ep_str), "%lu",
             (unsigned long) shell_console_ep_slot);
    snprintf(shell_echo_ep_str, sizeof(shell_echo_ep_str), "%lu",
             (unsigned long) shell_echo_ep_slot);
    snprintf(shell_storage_ep_str, sizeof(shell_storage_ep_str), "%lu",
             (unsigned long) shell_storage_ep_slot);
    char *shell_argv[] = { "capguard-shell", shell_console_ep_str,
                            shell_echo_ep_str, shell_storage_ep_str };

    error = sel4utils_spawn_process_v(&shell_process, &env.vka, &env.vspace,
                                       4, shell_argv, 1);
    if (error) {
        seL4_DebugPutString("root: FAILED to spawn capguard-shell\n");
        while (1);
    }
    seL4_DebugPutString("root: capguard-shell spawned - entering fault supervisor loop\n");

    /* --- Fault supervisor loop. --- */
    while (1) {
        seL4_Word badge;
        seL4_MessageInfo_t fault_tag = seL4_Recv(fault_ep_object.cptr, &badge);
        seL4_Word label = seL4_MessageInfo_get_label(fault_tag);

        seL4_DebugPutString("root: [FAULT SUPERVISOR] component crashed: ");
        seL4_DebugPutString(fault_badge_name(badge));
        seL4_DebugPutString(" - ");
        seL4_DebugPutString(fault_label_name(label));
        seL4_DebugPutString("\n");
        seL4_DebugPutString("root: [FAULT SUPERVISOR] rest of the system remains isolated and running.\n");
    }

    return 0;
}
