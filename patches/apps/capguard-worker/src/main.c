#include <stdlib.h>
#include <sel4/sel4.h>
#include <sel4runtime.h>

/* This process has ONLY one capability - an endpoint. It intentionally
 * avoids printf()/stdio entirely: printf would lazily try to set up
 * a serial device, which this process has no capability for, causing
 * a crash. seL4_DebugPutString is a raw debug syscall, independent
 * of the serial device setup, safe to use here for diagnostics only. */

int main(int argc, char *argv[])
{
    if (argc < 2) {
        seL4_DebugPutString("capguard-worker: ERROR - no endpoint slot passed\n");
        return -1;
    }

    seL4_CPtr endpoint = (seL4_CPtr) strtoul(argv[1], NULL, 10);

    seL4_MessageInfo_t tag = seL4_MessageInfo_new(0, 0, 0, 1);
    seL4_SetMR(0, 42);
    seL4_Send(endpoint, tag);

    while (1) {
        seL4_Yield();
    }

    return 0;
}
