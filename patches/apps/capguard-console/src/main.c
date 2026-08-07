#include <stdint.h>
#include <stdlib.h>
#include <sel4/sel4.h>
#include <sel4runtime.h>

/* capguard-console: the ONLY component with access to the physical
 * UART. It owns exactly two capabilities: an IPC endpoint, and a
 * Frame capability already mapped into its own vspace by root task
 * before spawn, giving it raw MMIO access to the PL011 UART used by
 * qemu-arm-virt.
 *
 * It does NOT use platsupport/stdio - those require a simple_t/vka
 * this isolated process does not have (and should not have). It
 * talks to the PL011 registers directly instead.
 *
 * IPC protocol v1 (console):
 * MR0 = request type: 1 = PUTCHAR, 2 = GETCHAR
 * MR1 = character to write (PUTCHAR only)
 * Reply MR0 = 0 for PUTCHAR (ack), or the received character for GETCHAR
 */

#define PL011_DR_OFFSET_WORDS  (0x00 / 4)
#define PL011_FR_OFFSET_WORDS  (0x18 / 4)
#define PL011_FR_RXFE          (1u << 4)  /* receive fifo empty */
#define PL011_FR_TXFF          (1u << 5)  /* transmit fifo full */

#define REQ_PUTCHAR 1
#define REQ_GETCHAR 2

static void uart_putchar(volatile uint32_t *uart, char c)
{
    while (uart[PL011_FR_OFFSET_WORDS] & PL011_FR_TXFF) {
        seL4_Yield();
    }
    uart[PL011_DR_OFFSET_WORDS] = (uint32_t) c;
}

static int uart_try_getchar(volatile uint32_t *uart)
{
    if (uart[PL011_FR_OFFSET_WORDS] & PL011_FR_RXFE) {
        return -1; /* nothing available yet */
    }
    return (int) (uart[PL011_DR_OFFSET_WORDS] & 0xff);
}

int main(int argc, char *argv[])
{
    if (argc < 3) {
        seL4_DebugPutString("capguard-console: ERROR - expected <ep_slot> <uart_vaddr_hex>\n");
        return -1;
    }

    seL4_CPtr endpoint = (seL4_CPtr) strtoul(argv[1], NULL, 10);
    volatile uint32_t *uart = (volatile uint32_t *) strtoul(argv[2], NULL, 16);

    seL4_DebugPutString("capguard-console: driving PL011 UART directly, ready\n");

    seL4_Word sender_badge;
    seL4_MessageInfo_t request_tag = seL4_Recv(endpoint, &sender_badge);

    while (1) {
        seL4_Word req_type = seL4_GetMR(0);

        if (req_type == REQ_PUTCHAR) {
            char c = (char) seL4_GetMR(1);
            uart_putchar(uart, c);
            seL4_SetMR(0, 0);
        } else if (req_type == REQ_GETCHAR) {
            int c;
            do {
                c = uart_try_getchar(uart);
                if (c < 0) {
                    seL4_Yield();
                }
            } while (c < 0);
            seL4_SetMR(0, (seL4_Word) c);
        } else {
            seL4_SetMR(0, (seL4_Word) -1);
        }

        seL4_MessageInfo_t reply_tag = seL4_MessageInfo_new(0, 0, 0, 1);
        request_tag = seL4_ReplyRecv(endpoint, reply_tag, &sender_badge);
    }

    return 0;
}
