#include <stdio.h>
#include <sel4runtime.h>
#include <sel4/sel4.h>

static void capguard_exit(int code)
{
    seL4_TCB_Suspend(seL4_CapInitThreadTCB);
}

int main(void)
{
    sel4runtime_set_exit(capguard_exit);

    printf("\n");
    printf("CapGuard root task started\n");
    printf("===========================\n");
    printf("Hello from CapGuard!\n");

    return 0;
}
