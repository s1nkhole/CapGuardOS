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

#include <capguard_ipc.h>

/* capguard-root: PURE DISPATCHER + FAULT SUPERVISOR. Bootstraps the
 * allocator/vka/vspace, creates every other component through
 * spawn_component(), grants each one the minimal set of capabilities
 * it needs (with attenuated rights), then stays alive ONLY to watch
 * for crashes: it holds a badged fault endpoint for every child, so if
 * any isolated component hits an unhandled fault, root is notified by
 * the kernel itself and can report which component died and why -
 * without that crash bringing down the rest of the system. Root
 * performs no other application logic. */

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

/* Rights handed out to components.
 * seL4_CapRights_new(grant_reply, grant, read, write)
 *  - CLIENT: Write + GrantReply. Enough for seL4_Call, but the holder
 *    can not Recv on the endpoint (no impersonating the server).
 *  - SERVER: Read only. Enough for seL4_Recv / seL4_ReplyRecv. */
#define RIGHTS_CLIENT seL4_CapRights_new(1, 0, 0, 1)
#define RIGHTS_SERVER seL4_CapRights_new(0, 0, 1, 0)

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

static void root_die(const char *msg) __attribute__((noreturn));
static void root_die(const char *msg)
{
    seL4_DebugPutString((char *) msg);
    while (1);
}

static void root_fail(const char *what, const char *name) __attribute__((noreturn));
static void root_fail(const char *what, const char *name)
{
    seL4_DebugPutString("root: ");
    seL4_DebugPutString((char *) what);
    seL4_DebugPutString(" ");
    seL4_DebugPutString((char *) name);
    seL4_DebugPutString("\n");
    while (1);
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
        root_die("root: FAILED to create allocman\n");
    }

    allocman_make_vka(&env->vka, allocman);

    error = sel4utils_bootstrap_vspace_with_bootinfo_leaky(
        &env->vspace, &vspace_data, simple_get_pd(&env->simple),
        &env->vka, info);
    if (error) {
        root_die("root: FAILED to bootstrap vspace\n");
    }

    void *vaddr;
    virtual_reservation = vspace_reserve_range(&env->vspace,
                                                ALLOCATOR_VIRTUAL_POOL_SIZE,
                                                seL4_AllRights, 1, &vaddr);
    if (virtual_reservation.res == 0) {
        root_die("root: FAILED to reserve virtual memory for allocator\n");
    }

    bootstrap_configure_virtual_pool(allocman, vaddr,
                                      ALLOCATOR_VIRTUAL_POOL_SIZE,
                                      simple_get_pd(&env->simple));
}

static void alloc_endpoint(vka_object_t *ep, const char *what)
{
    if (vka_alloc_endpoint(&env.vka, ep)) {
        root_fail("FAILED to allocate endpoint for", what);
    }
}

/* Mints a restricted, badged copy of the supervisor fault endpoint in
 * root's own cspace. Children get Write + GrantReply only: enough for
 * the kernel to deliver their faults, not enough to Recv anyone's. */
static vka_object_t mint_fault_ep(vka_object_t *ep, seL4_Word badge)
{
    cspacepath_t path;
    if (vka_mint_object(&env.vka, ep, &path, RIGHTS_CLIENT, badge)) {
        root_die("root: FAILED to mint fault cap\n");
    }
    vka_object_t result = { .cptr = path.capPtr };
    return result;
}

/* One endpoint capability to hand to a component. Root mints a copy of
 * its master endpoint with exactly these rights and this badge, then
 * copies that attenuated capability into the child's cspace (a copy
 * can never have more rights than its source). */
typedef struct {
    vka_object_t    *ep;
    seL4_CapRights_t rights;
    seL4_Word        badge;
} cap_grant_t;

#define N_GRANTS(a) ((int) (sizeof(a) / sizeof((a)[0])))

#define MAX_COMPONENTS 8
#define MAX_SPAWN_ARGS 8

/* Kept for the lifetime of root (not on a function's stack) so that a
 * later restart-on-crash feature can still reach each process. */
static sel4utils_process_t processes[MAX_COMPONENTS];
static int n_processes;

/* Creates one isolated component. argv passed to the child is:
 *   name, <slot of grants[0]>, <slot of grants[1]>, ...,
 *   [hex vaddr of device_frame, if any] */
static void spawn_component(char *name, seL4_Word prio, vka_object_t fault_ep,
                            const cap_grant_t *grants, int n_grants,
                            vka_object_t *device_frame)
{
    if (n_processes >= MAX_COMPONENTS || n_grants + 2 > MAX_SPAWN_ARGS) {
        root_die("root: spawn_component: too many components or arguments\n");
    }
    sel4utils_process_t *process = &processes[n_processes++];

    sel4utils_process_config_t config =
        process_config_default_simple(&env.simple, name, prio);
    config = process_config_fault_endpoint(config, fault_ep);

    if (sel4utils_configure_process_custom(process, &env.vka, &env.vspace, config)) {
        root_fail("FAILED to configure", name);
    }

    char vaddr_str[32] = "";
    if (device_frame != NULL) {
        void *vaddr = vspace_map_pages(&process->vspace, &device_frame->cptr,
                                        NULL, seL4_AllRights, 1, seL4_PageBits, 0);
        if (vaddr == NULL) {
            root_fail("FAILED to map device frame into", name);
        }
        snprintf(vaddr_str, sizeof(vaddr_str), "%lx", (unsigned long) vaddr);
    }

    char arg_bufs[MAX_SPAWN_ARGS][32];
    char *argv[MAX_SPAWN_ARGS];
    int argc = 0;
    argv[argc++] = name;

    for (int i = 0; i < n_grants; i++) {
        cspacepath_t path;
        if (vka_mint_object(&env.vka, grants[i].ep, &path,
                             grants[i].rights, grants[i].badge)) {
            root_fail("FAILED to mint endpoint cap for", name);
        }
        seL4_CPtr slot = sel4utils_copy_cap_to_process(process, &env.vka, path.capPtr);
        if (slot == seL4_CapNull) {
            root_fail("FAILED to copy endpoint cap into", name);
        }
        snprintf(arg_bufs[argc], sizeof(arg_bufs[argc]), "%lu", (unsigned long) slot);
        argv[argc] = arg_bufs[argc];
        argc++;
    }

    if (device_frame != NULL) {
        argv[argc++] = vaddr_str;
    }

    if (sel4utils_spawn_process_v(process, &env.vka, &env.vspace, argc, argv, 1)) {
        root_fail("FAILED to spawn", name);
    }
}

int main(void)
{
    sel4runtime_set_exit(capguard_exit);

    seL4_BootInfo *info = sel4runtime_bootinfo();

    init_env(&env, info);
    seL4_DebugPutString("root: allocator/vka/vspace ready\n");

    /* --- Shared supervisor fault endpoint + one restricted, badged
     * capability per child. --- */
    vka_object_t fault_ep_object;
    if (vka_alloc_endpoint(&env.vka, &fault_ep_object)) {
        root_die("root: FAILED to allocate supervisor fault endpoint\n");
    }

    vka_object_t console_fault_ep = mint_fault_ep(&fault_ep_object, FAULT_BADGE_CONSOLE);
    vka_object_t worker_fault_ep  = mint_fault_ep(&fault_ep_object, FAULT_BADGE_WORKER);
    vka_object_t shell_fault_ep   = mint_fault_ep(&fault_ep_object, FAULT_BADGE_SHELL);
    vka_object_t storage_fault_ep = mint_fault_ep(&fault_ep_object, FAULT_BADGE_STORAGE);

    seL4_DebugPutString("root: supervisor fault endpoint ready, badged caps minted\n");

    /* --- Service endpoints (root holds the master capabilities) --- */
    vka_object_t console_ep, echo_ep, storage_ep;
    alloc_endpoint(&console_ep, "console");
    alloc_endpoint(&echo_ep, "worker");
    alloc_endpoint(&storage_ep, "storage");

    /* --- capguard-console: the ONLY component with the UART frame --- */
    vka_object_t uart_frame;
    if (vka_alloc_frame_at(&env.vka, seL4_PageBits, UART_PADDR, &uart_frame)) {
        root_die("root: FAILED to get UART frame cap\n");
    }
    const cap_grant_t console_grants[] = {
        { &console_ep, RIGHTS_SERVER, 0 },
    };
    spawn_component("capguard-console", seL4_MaxPrio, console_fault_ep,
                    console_grants, N_GRANTS(console_grants), &uart_frame);
    seL4_DebugPutString("root: capguard-console spawned\n");

    /* --- capguard-worker (echo utility) --- */
    const cap_grant_t worker_grants[] = {
        { &echo_ep, RIGHTS_SERVER, 0 },
    };
    spawn_component("capguard-worker", seL4_MaxPrio - 1, worker_fault_ep,
                    worker_grants, N_GRANTS(worker_grants), NULL);
    seL4_DebugPutString("root: capguard-worker spawned\n");

    /* --- capguard-storage (in-memory filesystem) --- */
    const cap_grant_t storage_grants[] = {
        { &storage_ep, RIGHTS_SERVER, 0 },
    };
    spawn_component("capguard-storage", seL4_MaxPrio - 1, storage_fault_ep,
                    storage_grants, N_GRANTS(storage_grants), NULL);
    seL4_DebugPutString("root: capguard-storage spawned\n");

    /* --- capguard-shell: client of console + worker + storage. The
     * order here is the argv order the shell expects. --- */
    const cap_grant_t shell_grants[] = {
        { &console_ep, RIGHTS_CLIENT, CAPGUARD_BADGE_SHELL },
        { &echo_ep,    RIGHTS_CLIENT, CAPGUARD_BADGE_SHELL },
        { &storage_ep, RIGHTS_CLIENT, CAPGUARD_BADGE_SHELL },
    };
    spawn_component("capguard-shell", seL4_MaxPrio - 1, shell_fault_ep,
                    shell_grants, N_GRANTS(shell_grants), NULL);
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

        /* Fault details live in the message registers (kernel fault ABI). */
        char detail[128];
        if (label == seL4_Fault_VMFault) {
            snprintf(detail, sizeof(detail),
                     "root: [FAULT SUPERVISOR]   ip=0x%lx addr=0x%lx\n",
                     (unsigned long) seL4_GetMR(0), (unsigned long) seL4_GetMR(1));
            seL4_DebugPutString(detail);
        } else if (label == seL4_Fault_CapFault) {
            snprintf(detail, sizeof(detail),
                     "root: [FAULT SUPERVISOR]   ip=0x%lx cptr=0x%lx recv_phase=%lu\n",
                     (unsigned long) seL4_GetMR(0), (unsigned long) seL4_GetMR(1),
                     (unsigned long) seL4_GetMR(2));
            seL4_DebugPutString(detail);
        }

        seL4_DebugPutString("root: [FAULT SUPERVISOR] rest of the system remains isolated and running.\n");
    }

    return 0;
}
