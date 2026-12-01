#include "../include/rtl8139.h"
#include "../include/pci.h"
#include "../include/io.h"
#include <stdint.h>
#include <stddef.h>
#include <string.h>

#define RTL_VENDOR       0x10ECu
#define RTL_DEVICE       0x8139u
#define RTL_RX_RING      8192u
#define RTL_RX_EXTRA     2048u
#define RTL_RX_ALLOC     (RTL_RX_RING + 16u + RTL_RX_EXTRA)
#define RTL_TX_COUNT     4u
#define RTL_TX_MAX       1792u
#define RTL_FRAME_MAX    2048u

#define REG_IDR0         0x00u
#define REG_TSD0         0x10u
#define REG_TSAD0        0x20u
#define REG_RBSTART      0x30u
#define REG_CMD          0x37u
#define REG_CAPR         0x38u
#define REG_IMR          0x3Cu
#define REG_ISR          0x3Eu
#define REG_TCR          0x40u
#define REG_RCR          0x44u
#define REG_CONFIG1      0x52u

#define CMD_RESET        0x10u
#define CMD_RX_ENABLE    0x08u
#define CMD_TX_ENABLE    0x04u
#define CMD_RX_EMPTY     0x01u
#define TSD_TOK          0x00008000u
#define TSD_OWN          0x00002000u
#define TSD_TABT         0x40000000u
#define RCR_ACCEPT_ALL   0x0000008Fu

static uint16_t rtl_io;
static uint8_t rtl_mac[6];
static uint8_t rtl_ready;
static volatile uint8_t rtl_rx_buffer[RTL_RX_ALLOC] __attribute__((aligned(256)));
static uint8_t rtl_tx_buffer[RTL_TX_COUNT][RTL_TX_MAX] __attribute__((aligned(16)));
static uint32_t rtl_rx_offset;
static uint32_t rtl_tx_index;
static int rtl_init_error;
static volatile uint32_t rtl_tx_packets;
static volatile uint32_t rtl_tx_errors;
static volatile uint32_t rtl_tx_timeouts;
static volatile uint32_t rtl_rx_packets;
static volatile uint32_t rtl_rx_errors;
static volatile uint32_t rtl_rx_dropped;

static uint32_t rtl_inl(uint16_t port)
{
    uint32_t value;
    __asm__ volatile("inl %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static void rtl_outl(uint16_t port, uint32_t value)
{
    __asm__ volatile("outl %0, %1" : : "a"(value), "Nd"(port));
}

static void rtl_outw(uint16_t port, uint16_t value)
{
    __asm__ volatile("outw %0, %1" : : "a"(value), "Nd"(port));
}

static uint16_t rtl_inw(uint16_t port)
{
    uint16_t value;
    __asm__ volatile("inw %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}


static uint32_t rtl_irq_save(void)
{
    uint32_t flags;
    __asm__ volatile("pushfl; popl %0; cli" : "=r"(flags) : : "memory");
    return flags;
}

static void rtl_irq_restore(uint32_t flags)
{
    if (flags & 0x200u)
        __asm__ volatile("sti" : : : "memory");
}

static uint8_t rtl_ring_byte(uint32_t offset)
{
    /* RCR.WRAP is enabled: a frame crossing the 8 KiB boundary is written
       contiguously into the extra area after the ring, not at offset zero. */
    return rtl_rx_buffer[offset];
}

static uint16_t rtl_ring_u16(uint32_t offset)
{
    return (uint16_t)rtl_ring_byte(offset) |
           ((uint16_t)rtl_ring_byte(offset + 1u) << 8);
}

int rtl8139_init(void)
{
    PciDevice device;
    uint32_t bar0;
    uint16_t command;
    uint32_t timeout;

    rtl_ready = 0;
    rtl_io = 0;
    rtl_rx_offset = 0;
    rtl_tx_index = 0;
    rtl_init_error = 0;
    rtl_tx_packets = rtl_tx_errors = rtl_tx_timeouts = 0u;
    rtl_rx_packets = rtl_rx_errors = rtl_rx_dropped = 0u;

    if (pci_find_device(RTL_VENDOR, RTL_DEVICE, &device) != 0) {
        rtl_init_error = -1;
        return rtl_init_error;
    }

    bar0 = pci_read_config32(&device, 0x10u);
    if (!(bar0 & 1u)) {
        rtl_init_error = -2;
        return rtl_init_error; /* This driver expects an I/O BAR. */
    }
    rtl_io = (uint16_t)(bar0 & 0xFFFCu);
    if (!rtl_io) {
        rtl_init_error = -3;
        return rtl_init_error;
    }

    command = pci_read_config16(&device, 0x04u);
    command |= 0x0005u; /* I/O space + bus mastering (DMA). */
    pci_write_config16(&device, 0x04u, command);

    outb((uint16_t)(rtl_io + REG_CONFIG1), 0x00u); /* Power on. */
    outb((uint16_t)(rtl_io + REG_CMD), CMD_RESET);
    timeout = 1000000u;
    while ((inb((uint16_t)(rtl_io + REG_CMD)) & CMD_RESET) && timeout)
        --timeout;
    if (!timeout) {
        rtl_init_error = -4;
        return rtl_init_error;
    }

    for (uint32_t i = 0; i < 6u; ++i)
        rtl_mac[i] = inb((uint16_t)(rtl_io + REG_IDR0 + i));

    if (((uintptr_t)rtl_rx_buffer & 0xFFu) != 0u ||
        (uintptr_t)rtl_rx_buffer > 0xFFFFFFFFu ||
        (uintptr_t)&rtl_tx_buffer[0][0] > 0xFFFFFFFFu) {
        rtl_init_error = -5;
        return rtl_init_error;
    }

    memset((void *)rtl_rx_buffer, 0, sizeof(rtl_rx_buffer));
    memset(rtl_tx_buffer, 0, sizeof(rtl_tx_buffer));

    rtl_outl((uint16_t)(rtl_io + REG_RBSTART), (uint32_t)(uintptr_t)rtl_rx_buffer);
    rtl_outw((uint16_t)(rtl_io + REG_CAPR), 0xFFF0u);
    rtl_outw((uint16_t)(rtl_io + REG_IMR), 0x0000u); /* Polled mode: no NIC IRQ required. */
    rtl_outw((uint16_t)(rtl_io + REG_ISR), 0xFFFFu);
    rtl_outl((uint16_t)(rtl_io + REG_RCR), RCR_ACCEPT_ALL);
    rtl_outl((uint16_t)(rtl_io + REG_TCR), 0x03000700u);

    for (uint32_t i = 0; i < RTL_TX_COUNT; ++i)
        rtl_outl((uint16_t)(rtl_io + REG_TSAD0 + i * 4u),
                 (uint32_t)(uintptr_t)rtl_tx_buffer[i]);

    outb((uint16_t)(rtl_io + REG_CMD), CMD_RX_ENABLE | CMD_TX_ENABLE);
    rtl_ready = 1u;
    return 0;
}

int rtl8139_is_ready(void)
{
    return rtl_ready != 0;
}

int rtl8139_last_error(void)
{
    return rtl_init_error;
}

void rtl8139_get_stats(rtl8139_stats_t *out)
{
    uint32_t flags;
    if (!out) return;
    flags = rtl_irq_save();
    out->tx_packets = rtl_tx_packets;
    out->tx_errors = rtl_tx_errors;
    out->tx_timeouts = rtl_tx_timeouts;
    out->rx_packets = rtl_rx_packets;
    out->rx_errors = rtl_rx_errors;
    out->rx_dropped = rtl_rx_dropped;
    rtl_irq_restore(flags);
}

const uint8_t *rtl8139_mac(void)
{
    return rtl_ready ? rtl_mac : NULL;
}

int rtl8139_send(const void *frame, uint16_t length)
{
    uint32_t slot;
    uint32_t timeout;
    uint32_t flags;
    uint16_t send_length;
    const uint8_t *src = (const uint8_t *)frame;

    if (!rtl_ready || !frame || length < 14u || length > RTL_TX_MAX)
        return -1;

    /* TX descriptors/buffers are shared by foreground and network tasks.
       Keep this short critical section non-preemptible on our single CPU. */
    flags = rtl_irq_save();
    slot = rtl_tx_index;
    timeout = 1000000u;
    while (!(rtl_inl((uint16_t)(rtl_io + REG_TSD0 + slot * 4u)) & TSD_OWN) && timeout)
        --timeout;
    if (!timeout) {
        ++rtl_tx_timeouts;
        ++rtl_tx_errors;
        rtl_irq_restore(flags);
        return -2;
    }

    send_length = length < 60u ? 60u : length;
    for (uint32_t i = 0; i < length; ++i)
        rtl_tx_buffer[slot][i] = src[i];
    for (uint32_t i = length; i < send_length; ++i)
        rtl_tx_buffer[slot][i] = 0;

    __asm__ volatile("" : : : "memory");
    rtl_outl((uint16_t)(rtl_io + REG_TSD0 + slot * 4u), send_length);
    timeout = 1000000u;
    {
        uint32_t status;
        do {
            status = rtl_inl((uint16_t)(rtl_io + REG_TSD0 + slot * 4u));
            if (status & TSD_TABT) break;
            if ((status & TSD_OWN) && (status & TSD_TOK)) break;
        } while (--timeout);
        rtl_tx_index = (slot + 1u) & (RTL_TX_COUNT - 1u);
        if (!timeout) {
            ++rtl_tx_timeouts;
            ++rtl_tx_errors;
            rtl_irq_restore(flags);
            return -2;
        }
        if (!(status & TSD_TOK) || (status & TSD_TABT)) {
            ++rtl_tx_errors;
            rtl_irq_restore(flags);
            return -3;
        }
    }
    ++rtl_tx_packets;
    rtl_irq_restore(flags);
    return 0;
}

int rtl8139_receive(void *frame, uint16_t capacity)
{
    uint8_t *out = (uint8_t *)frame;
    uint32_t command;
    uint16_t status;
    uint16_t packet_length;
    uint32_t data_offset;
    uint32_t copied;
    uint32_t next_offset;

    if (!rtl_ready || !frame || capacity < 14u)
        return -1;

    command = inb((uint16_t)(rtl_io + REG_CMD));
    if (command & CMD_RX_EMPTY)
        return 0;

    status = rtl_ring_u16(rtl_rx_offset);
    packet_length = rtl_ring_u16(rtl_rx_offset + 2u);

    /* The length includes the four-byte Ethernet CRC, but not the four-byte
       RTL8139 packet header. A plausible bad frame can still be skipped safely. */
    if (packet_length >= 4u && packet_length <= RTL_FRAME_MAX) {
        next_offset = (rtl_rx_offset + (uint32_t)packet_length + 7u) & ~3u;
        next_offset %= RTL_RX_RING;
        if (!(status & 0x0001u) || packet_length < 18u) {
            rtl_rx_offset = next_offset;
            rtl_outw((uint16_t)(rtl_io + REG_CAPR), (uint16_t)(rtl_rx_offset - 16u));
            ++rtl_rx_errors;
            return -2;
        }

        packet_length = (uint16_t)(packet_length - 4u);
        if (packet_length > capacity) {
            rtl_rx_offset = next_offset;
            rtl_outw((uint16_t)(rtl_io + REG_CAPR), (uint16_t)(rtl_rx_offset - 16u));
            ++rtl_rx_dropped;
            return -3;
        }

        data_offset = rtl_rx_offset + 4u;
        copied = packet_length;
        for (uint32_t i = 0; i < copied; ++i)
            out[i] = rtl_ring_byte(data_offset + i);
        rtl_rx_offset = next_offset;
        rtl_outw((uint16_t)(rtl_io + REG_CAPR), (uint16_t)(rtl_rx_offset - 16u));
        ++rtl_rx_packets;
        return (int)copied;
    }

    /* An impossible length means the ring header itself is corrupt. Rewind
       the consumer pointer and let the next poll observe whether DMA recovers. */
    rtl_rx_offset = 0;
    rtl_outw((uint16_t)(rtl_io + REG_CAPR), 0xFFF0u);
    outb((uint16_t)(rtl_io + REG_CMD), CMD_RX_ENABLE | CMD_TX_ENABLE);
    ++rtl_rx_errors;
    return -2;
}
