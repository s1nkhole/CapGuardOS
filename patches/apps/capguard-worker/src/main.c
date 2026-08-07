#include <stdlib.h>
#include <sel4/sel4.h>
#include <sel4runtime.h>

/* This process has ONLY one capability - an endpoint. It intentionally
 * avoids printf()/stdio entirely: printf would lazily try to set up
 * a serial device, which this process has no capability for, causing
 * a crash. seL4_DebugPutString is a raw debug syscall, independent
 * of the serial device setup, safe to use here for diagnostics only. */

/* IPC protocol v1 (echo request/reply):
 * MR0 = length of text (0..100)
 * MR1..MRN = one character per register (the text itself)
 * Reply uses the exact same layout - length + characters back. */

#define ECHO_MAX_LEN 100

int main(int argc, char *argv[])
{
    if (argc < 2) {
        seL4_DebugPutString("capguard-worker: ERROR - no endpoint slot passed\n");
        return -1;
    }

    seL4_CPtr endpoint = (seL4_CPtr) strtoul(argv[1], NULL, 10);

    seL4_DebugPutString("capguard-worker: echo service ready, waiting for requests\n");

    seL4_Word sender_badge;
    seL4_MessageInfo_t request_tag = seL4_Recv(endpoint, &sender_badge);

    while (1) {
        seL4_Word text_len = seL4_MessageInfo_get_length(request_tag);
        /* length is (payload words), the caller sends text_len+1
         * words total (MR0 is the count, not part of it) so the
         * actual character count is MR0 itself, not the tag length. */
        seL4_Word char_count = seL4_GetMR(0);
        if (char_count > ECHO_MAX_LEN) {
            char_count = ECHO_MAX_LEN;
        }

        /* Echo logic: currently a straight passthrough. Registers
         * MR1..MR(char_count) already hold the characters sent by
         * the caller, so we can just reuse them as-is for the
         * reply - MR0 (length) is also already correct. */

        seL4_MessageInfo_t reply_tag = seL4_MessageInfo_new(0, 0, 0, char_count + 1);

        /* seL4_ReplyRecv: reply to the current caller AND block
         * waiting for the next request, in one syscall - this is
         * what makes the service persistent instead of one-shot. */
        request_tag = seL4_ReplyRecv(endpoint, reply_tag, &sender_badge);
    }

    return 0;
}
