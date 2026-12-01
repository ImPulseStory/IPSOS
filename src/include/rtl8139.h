#ifndef IPSOS_RTL8139_H
#define IPSOS_RTL8139_H

#include <stdint.h>

int rtl8139_init(void);
int rtl8139_is_ready(void);
const uint8_t *rtl8139_mac(void);
int rtl8139_send(const void *frame, uint16_t length);
int rtl8139_receive(void *frame, uint16_t capacity);
int rtl8139_last_error(void);

typedef struct {
    uint32_t tx_packets;
    uint32_t tx_errors;
    uint32_t tx_timeouts;
    uint32_t rx_packets;
    uint32_t rx_errors;
    uint32_t rx_dropped;
} rtl8139_stats_t;

void rtl8139_get_stats(rtl8139_stats_t *out);

#endif
