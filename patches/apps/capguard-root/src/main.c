#include <stdio.h>
#include <stdlib.h>
#include <assert.h>

#include <sel4runtime.h>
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
        ZF_LOGF("Failed to create allocman");
    }

    allocman_make_vka(&env->vka, allocman);

    error = sel4utils_bootstrap_vspace_with_bootinfo_leaky(
        &env->vspace, &vspace_data, simple_get_pd(&env->simple),
        &env->vka, info);
    if (error) {
        ZF_LOGF("Failed to bootstrap vspace");
    }

    void *vaddr;
    virtual_reservation = vspace_reserve_range(&env->vspace,
                                                ALLOCATOR_VIRTUAL_POOL_SIZE,
                                                seL4_AllRights, 1, &vaddr);
    if (virtual_reservation.res == 0) {
        ZF_LOGF("Failed to reserve virtual memory for allocator");
    }

    bootstrap_configure_virtual_pool(allocman, vaddr,
                                      ALLOCATOR_VIRTUAL_POOL_SIZE,
                                      simple_get_pd(&env->simple));

    error = sel4platsupport_new_io_ops(&env->vspace, &env->vka,
                                        &env->simple, &env->ops);
    ZF_LOGF_IF(error, "Failed to initialise IO ops");
}

int main(void)
{
    sel4runtime_set_exit(capguard_exit);

    seL4_BootInfo *info = platsupport_get_bootinfo();

    printf("\n");
    printf("CapGuardOS root task started\n");
    printf("=============================\n");

    init_env(&env, info);
    printf("Allocator, VKA and VSpace initialised.\n");

    /* --- Step 1: create the IPC endpoint (lives in ROOT TASK's cspace) --- */
    vka_object_t ep_object;
    int error = vka_alloc_endpoint(&env.vka, &ep_object);
    ZF_LOGF_IF(error, "Failed to allocate endpoint");
    printf("Created IPC endpoint.\n");

    /* --- Step 2: configure a fully isolated child process ---
     * This creates a brand new, separate CSpace and VSpace for
     * "capguard-worker", loaded from the CPIO archive. The child
     * has NOTHING in its address space or capability space by
     * default - it is a blank slate. */
    sel4utils_process_t worker_process;
    error = sel4utils_configure_process(&worker_process, &env.vka,
                                         &env.vspace, "capguard-worker");
    ZF_LOGF_IF(error, "Failed to configure capguard-worker process");
    printf("Configured isolated worker process (own cspace + vspace).\n");

    /* --- Step 3: grant the child EXACTLY ONE capability - the
     * endpoint - and nothing else. The kernel decides which slot
     * it lands in; we pass that slot number to the child via argv,
     * since the child cannot otherwise know where to find it. */
    seL4_CPtr child_ep_slot = sel4utils_copy_cap_to_process(&worker_process,
                                                             &env.vka,
                                                             ep_object.cptr);
    printf("Granted worker exactly one capability (endpoint) at child slot %lu.\n",
           (unsigned long) child_ep_slot);

    char slot_str[32];
    snprintf(slot_str, sizeof(slot_str), "%lu", (unsigned long) child_ep_slot);
    char *worker_argv[] = { "capguard-worker", slot_str };

    /* --- Step 4: start the isolated worker process.
     * Using the "_v" variant because our worker is built with the
     * standard musllibc/sel4runtime startup (_start), which expects
     * a full System V ABI stack (argv/envp/auxv), not a bare
     * (argc, argv) call. */
    error = sel4utils_spawn_process_v(&worker_process, &env.vka, &env.vspace,
                                       2, worker_argv, 1);
    ZF_LOGF_IF(error, "Failed to spawn capguard-worker process");
    printf("Worker process started (isolated: own cspace, own vspace).\n");

    /* --- Step 5: receive the message from the isolated worker --- */
    seL4_Word sender_badge;
    seL4_Recv(ep_object.cptr, &sender_badge);
    seL4_Word received_value = seL4_GetMR(0);

    printf("Root task received message from ISOLATED worker: %lu\n",
           (unsigned long) received_value);
    printf("CapGuardOS is alive.\n");

    return 0;
}
