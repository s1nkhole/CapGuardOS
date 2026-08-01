#include <stdio.h>
#include <stdlib.h>
#include <sel4/sel4.h>
#include <sel4runtime.h>

/* This process receives exactly ONE capability from its parent (the
 * root task): an endpoint. The exact slot it landed in is passed as
 * argv[1], since sel4utils_copy_cap_to_process decides the slot
 * number dynamically. This process has NOTHING else - no memory
 * access outside its own address space, no other capabilities. */

int main(int argc, char *argv[])
{
    printf("capguard-worker: started, argc=%d\n", argc);
    for (int i = 0; i < argc; i++) {
        printf("capguard-worker: argv[%d] = %s\n", i, argv[i]);
    }

    if (argc < 2) {
        printf("capguard-worker: ERROR - no endpoint slot passed, exiting\n");
        return -1;
    }

    seL4_CPtr endpoint = (seL4_CPtr) strtoul(argv[1], NULL, 10);
    printf("capguard-worker: parsed endpoint slot = %lu\n", (unsigned long) endpoint);

    seL4_MessageInfo_t tag = seL4_MessageInfo_new(0, 0, 0, 1);
    seL4_SetMR(0, 42);

    printf("capguard-worker: about to send...\n");
    seL4_Send(endpoint, tag);
    printf("capguard-worker: send returned\n");

    while (1) {
        seL4_Yield();
    }

    return 0;
}
