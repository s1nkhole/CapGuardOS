#include <stdio.h>
#include <assert.h>

#include <sel4runtime.h>
#include <sel4/sel4.h>

#include <allocman/bootstrap.h>
#include <allocman/vka.h>

#include <sel4platsupport/platsupport.h>
#include <sel4platsupport/io.h>

#include <sel4utils/vspace.h>
#include <sel4utils/thread.h>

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

/* The endpoint our restricted worker thread will use to talk to us.
 * This cptr is valid in the ROOT TASK's cspace. */
static seL4_CPtr root_endpoint;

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

/* This is the entry point for our restricted worker thread.
 * It has ONLY a capability to root_endpoint - nothing else.
 * All it can do is send a message on that one channel. */
static void worker_thread_entry(void)
{
    seL4_MessageInfo_t tag = seL4_MessageInfo_new(0, 0, 0, 1);
    seL4_SetMR(0, 42);
    seL4_Send(root_endpoint, tag);

    /* Worker has nothing else to do - suspend itself. */
    while (1) {
        seL4_Yield();
    }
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

    /* --- Step 1: create the IPC endpoint --- */
    vka_object_t ep_object;
    int error = vka_alloc_endpoint(&env.vka, &ep_object);
    ZF_LOGF_IF(error, "Failed to allocate endpoint");
    root_endpoint = ep_object.cptr;
    printf("Created IPC endpoint.\n");

    /* --- Step 2: create the restricted worker thread --- */
    sel4utils_thread_t worker;
    sel4utils_thread_config_t config = thread_config_default(
        &env.simple, simple_get_cnode(&env.simple),
        seL4_NilData, seL4_CapNull, seL4_MaxPrio - 1);

    error = sel4utils_configure_thread_config(&env.vka, &env.vspace,
                                               &env.vspace, config, &worker);
    ZF_LOGF_IF(error, "Failed to configure worker thread");

    /* NOTE: because we're using sel4utils_configure_thread_config with
     * the SAME cspace/cnode as root task here (seL4_CapNull for a
     * fresh cspace is a follow-up refinement), the isolation in THIS
     * version is about capability USE, not yet a fully separate CSpace.
     * We will tighten this to a dedicated, minimal CSpace in the next
     * iteration - flagged as a known simplification for now. */

    printf("Created worker thread (shares root task's cspace for now).\n");

    /* --- Step 3: start the worker thread --- */
    error = sel4utils_start_thread(&worker, (sel4utils_thread_entry_fn) worker_thread_entry,
                                    NULL, NULL, 1);
    ZF_LOGF_IF(error, "Failed to start worker thread");

    /* --- Step 4: receive the message from the worker --- */
    seL4_Word sender_badge;
    seL4_MessageInfo_t reply_tag = seL4_Recv(root_endpoint, &sender_badge);
    seL4_Word received_value = seL4_GetMR(0);

    printf("Root task received message from worker: %lu\n", (unsigned long) received_value);
    printf("CapGuardOS is alive.\n");

    return 0;
}
