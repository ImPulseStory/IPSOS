#include "../include/net.h"
#include "../include/rtl8139.h"
#include "../include/task.h"
#include "../include/io.h"
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>

#define NET_FRAME_MAX       2048u
#define NET_IP_MAX          1500u
#define NET_ARP_ENTRIES     8u
#define NET_TCP_DATA_MAX    24576u
#define NET_DHCP_XID        0x4950534Fu
#define NET_DHCP_CLIENT     68u
#define NET_DHCP_SERVER     67u
#define NET_DNS_PORT        53u
#define NET_DNS_LOCAL_PORT  53000u
#define NET_TCP_LOCAL_BASE  49152u
#define NET_TICK_MS         10u

#define ETH_TYPE_IPV4       0x0800u
#define ETH_TYPE_ARP        0x0806u
#define IP_PROTO_ICMP       1u
#define IP_PROTO_TCP        6u
#define IP_PROTO_UDP        17u

static uint8_t net_mac[6];
static uint32_t net_ip;
static uint32_t net_mask;
static uint32_t net_gateway;
static uint32_t net_dns;
static volatile uint32_t net_ticks;
static volatile uint8_t net_started;
static volatile uint8_t net_configured;
static volatile uint8_t net_service_running;
static uint16_t net_ip_id = 1u;
static uint16_t net_ephemeral = NET_TCP_LOCAL_BASE;

static uint8_t net_frame[NET_FRAME_MAX];

struct arp_entry {
    uint32_t ip;
    uint8_t mac[6];
    uint32_t updated;
    uint8_t valid;
};
static struct arp_entry arp_cache[NET_ARP_ENTRIES];

static struct {
    uint8_t state; /* 0 idle, 1 discover sent, 2 request sent, 3 bound */
    uint8_t retries;
    uint32_t xid;
    uint32_t deadline;
    uint32_t offered_ip;
    uint32_t server_ip;
    uint32_t offered_mask;
    uint32_t offered_gateway;
    uint32_t offered_dns;
} dhcp;

static struct {
    volatile uint8_t waiting;
    volatile uint8_t done;
    uint16_t id;
    uint32_t result_ip;
    uint32_t server_ip;
} dns_query;

static struct {
    volatile uint8_t waiting;
    volatile uint8_t done;
    uint16_t identifier;
    uint16_t sequence;
    uint32_t destination;
    uint32_t sent_tick;
    uint32_t rtt;
} ping_state;

enum tcp_state {
    TCP_CLOSED = 0,
    TCP_SYN_SENT,
    TCP_ESTABLISHED,
    TCP_CLOSING,
    TCP_FAILED
};

static struct {
    volatile uint8_t state;
    volatile uint8_t peer_closed;
    volatile uint8_t local_closed;
    volatile uint8_t error;
    uint32_t remote_ip;
    uint16_t remote_port;
    uint16_t local_port;
    uint16_t remote_mss;
    uint32_t iss;
    volatile uint32_t snd_nxt;
    volatile uint32_t snd_una;
    volatile uint32_t rcv_nxt;
    volatile uint32_t last_activity;
    uint8_t data[NET_TCP_DATA_MAX];
    volatile uint32_t data_head;
    volatile uint32_t data_length;
} tcp_client;

static uint16_t read_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static uint32_t read_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void write_be16(uint8_t *p, uint16_t value)
{
    p[0] = (uint8_t)(value >> 8);
    p[1] = (uint8_t)value;
}

static void write_be32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)(value >> 24);
    p[1] = (uint8_t)(value >> 16);
    p[2] = (uint8_t)(value >> 8);
    p[3] = (uint8_t)value;
}

static uint32_t checksum_add(uint32_t sum, const uint8_t *data, uint32_t length)
{
    while (length >= 2u) {
        sum += ((uint32_t)data[0] << 8) | data[1];
        data += 2;
        length -= 2u;
    }
    if (length)
        sum += (uint32_t)data[0] << 8;
    return sum;
}

static uint16_t checksum_finish(uint32_t sum)
{
    while (sum >> 16)
        sum = (sum & 0xFFFFu) + (sum >> 16);
    return (uint16_t)~sum;
}

static uint16_t internet_checksum(const uint8_t *data, uint32_t length)
{
    return checksum_finish(checksum_add(0u, data, length));
}

static uint16_t transport_checksum(uint32_t source, uint32_t destination,
                                   uint8_t protocol, const uint8_t *segment,
                                   uint16_t length)
{
    uint8_t pseudo[12];
    uint32_t sum;
    write_be32(pseudo, source);
    write_be32(pseudo + 4, destination);
    pseudo[8] = 0;
    pseudo[9] = protocol;
    write_be16(pseudo + 10, length);
    sum = checksum_add(0u, pseudo, sizeof(pseudo));
    sum = checksum_add(sum, segment, length);
    return checksum_finish(sum);
}

static int ipv4_parse(const char *text, uint32_t *result)
{
    uint32_t parts[4] = {0, 0, 0, 0};
    uint32_t part = 0, count = 0;
    const char *p = text;
    if (!text || !result) return -1;
    while (*p) {
        if (*p >= '0' && *p <= '9') {
            if (part > 25u || (part == 25u && (uint32_t)(*p - '0') > 5u)) return -1;
            part = part * 10u + (uint32_t)(*p - '0');
        } else if (*p == '.') {
            if (count >= 3u) return -1;
            parts[count++] = part;
            part = 0;
        } else return -1;
        ++p;
    }
    if (count != 3u || part > 255u) return -1;
    parts[3] = part;
    if (parts[0] > 255u || parts[1] > 255u || parts[2] > 255u) return -1;
    *result = (parts[0] << 24) | (parts[1] << 16) | (parts[2] << 8) | parts[3];
    return 0;
}

static void arp_cache_store(uint32_t ip, const uint8_t mac[6])
{
    uint32_t index = 0;
    uint32_t oldest = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < NET_ARP_ENTRIES; ++i) {
        if (arp_cache[i].valid && arp_cache[i].ip == ip) {
            index = i;
            oldest = 0;
            break;
        }
        if (!arp_cache[i].valid) {
            index = i;
            oldest = 0;
            break;
        }
        if (arp_cache[i].updated < oldest) {
            oldest = arp_cache[i].updated;
            index = i;
        }
    }
    arp_cache[index].ip = ip;
    memcpy(arp_cache[index].mac, mac, 6u);
    arp_cache[index].updated = net_ticks;
    arp_cache[index].valid = 1u;
}

static int arp_cache_find(uint32_t ip, uint8_t mac[6])
{
    for (uint32_t i = 0; i < NET_ARP_ENTRIES; ++i) {
        if (arp_cache[i].valid && arp_cache[i].ip == ip &&
            (uint32_t)(net_ticks - arp_cache[i].updated) < 6000u) {
            memcpy(mac, arp_cache[i].mac, 6u);
            return 0;
        }
    }
    return -1;
}

static int net_send_ethernet(const uint8_t destination[6], uint16_t type,
                             const void *payload, uint16_t payload_length)
{
    uint8_t frame[NET_FRAME_MAX];
    if (!destination || !payload || payload_length > NET_FRAME_MAX - 14u)
        return -1;
    memcpy(frame, destination, 6u);
    memcpy(frame + 6u, net_mac, 6u);
    write_be16(frame + 12u, type);
    memcpy(frame + 14u, payload, payload_length);
    return rtl8139_send(frame, (uint16_t)(14u + payload_length));
}

static void net_send_arp_request(uint32_t target_ip)
{
    uint8_t arp[28];
    static const uint8_t broadcast[6] = {255,255,255,255,255,255};
    memset(arp, 0, sizeof(arp));
    write_be16(arp, 1u);
    write_be16(arp + 2u, ETH_TYPE_IPV4);
    arp[4] = 6u;
    arp[5] = 4u;
    write_be16(arp + 6u, 1u);
    memcpy(arp + 8u, net_mac, 6u);
    write_be32(arp + 14u, net_ip);
    write_be32(arp + 24u, target_ip);
    (void)net_send_ethernet(broadcast, ETH_TYPE_ARP, arp, sizeof(arp));
}

static int net_resolve_mac(uint32_t ip, uint8_t mac[6])
{
    uint32_t start;
    if (ip == 0xFFFFFFFFu || ip == 0u) {
        memset(mac, 0xFF, 6u);
        return 0;
    }
    if (arp_cache_find(ip, mac) == 0)
        return 0;
    start = net_ticks;
    for (uint32_t attempt = 0; attempt < 3u; ++attempt) {
        net_send_arp_request(ip);
        for (uint32_t wait = 0; wait < 100u; ++wait) {
            if (arp_cache_find(ip, mac) == 0)
                return 0;
            if ((uint32_t)(net_ticks - start) >= 300u)
                return -1;
            task_sleep(1u);
        }
    }
    return arp_cache_find(ip, mac);
}

static int net_send_ipv4(uint32_t destination, uint8_t protocol,
                         const void *payload, uint16_t payload_length,
                         uint32_t source_override)
{
    uint8_t ip[NET_IP_MAX];
    uint8_t destination_mac[6];
    uint32_t next_hop;
    uint16_t total = (uint16_t)(20u + payload_length);
    if (!payload || total > sizeof(ip)) return -1;

    memset(ip, 0, 20u);
    ip[0] = 0x45u;
    write_be16(ip + 2u, total);
    write_be16(ip + 4u, net_ip_id++);
    write_be16(ip + 6u, 0x4000u);
    ip[8] = 64u;
    ip[9] = protocol;
    write_be32(ip + 12u, source_override ? source_override : net_ip);
    write_be32(ip + 16u, destination);
    write_be16(ip + 10u, internet_checksum(ip, 20u));
    memcpy(ip + 20u, payload, payload_length);

    if (destination == 0xFFFFFFFFu || destination == 0u) {
        memset(destination_mac, 0xFF, 6u);
    } else if (!net_configured || !net_mask || ((destination & net_mask) == (net_ip & net_mask))) {
        next_hop = destination;
        if (net_resolve_mac(next_hop, destination_mac) != 0)
            return -2;
    } else {
        next_hop = net_gateway ? net_gateway : 0x0A000202u;
        if (net_resolve_mac(next_hop, destination_mac) != 0)
            return -2;
    }
    if (net_send_ethernet(destination_mac, ETH_TYPE_IPV4, ip, total) != 0)
        return -3;
    return 0;
}

static int net_send_udp(uint32_t destination, uint16_t source_port,
                        uint16_t destination_port, const void *data,
                        uint16_t length, uint32_t source_override)
{
    uint8_t udp[NET_IP_MAX - 20u];
    uint16_t udp_length = (uint16_t)(8u + length);
    if (!data || udp_length > sizeof(udp)) return -1;
    write_be16(udp, source_port);
    write_be16(udp + 2u, destination_port);
    write_be16(udp + 4u, udp_length);
    write_be16(udp + 6u, 0u); /* IPv4 permits an omitted UDP checksum. */
    memcpy(udp + 8u, data, length);
    return net_send_ipv4(destination, IP_PROTO_UDP, udp, udp_length, source_override);
}

static void net_send_arp_reply(const uint8_t target_mac[6], uint32_t target_ip)
{
    uint8_t arp[28];
    memset(arp, 0, sizeof(arp));
    write_be16(arp, 1u);
    write_be16(arp + 2u, ETH_TYPE_IPV4);
    arp[4] = 6u;
    arp[5] = 4u;
    write_be16(arp + 6u, 2u);
    memcpy(arp + 8u, net_mac, 6u);
    write_be32(arp + 14u, net_ip);
    memcpy(arp + 18u, target_mac, 6u);
    write_be32(arp + 24u, target_ip);
    (void)net_send_ethernet(target_mac, ETH_TYPE_ARP, arp, sizeof(arp));
}

static void net_process_arp(const uint8_t *frame, uint16_t length)
{
    const uint8_t *arp = frame + 14u;
    uint16_t operation;
    uint32_t sender_ip, target_ip;
    if (length < 42u || read_be16(arp) != 1u ||
        read_be16(arp + 2u) != ETH_TYPE_IPV4 || arp[4] != 6u || arp[5] != 4u)
        return;
    operation = read_be16(arp + 6u);
    sender_ip = read_be32(arp + 14u);
    target_ip = read_be32(arp + 24u);
    if (sender_ip)
        arp_cache_store(sender_ip, arp + 8u);
    if (operation == 1u && net_configured && target_ip == net_ip)
        net_send_arp_reply(arp + 8u, sender_ip);
}

static void dhcp_send_message(uint8_t message_type, int include_requested)
{
    uint8_t packet[320];
    uint32_t p = 240u;
    memset(packet, 0, sizeof(packet));
    packet[0] = 1u;
    packet[1] = 1u;
    packet[2] = 6u;
    write_be32(packet + 4u, dhcp.xid);
    packet[10] = 0x80u; /* Broadcast response; client has no configured IP yet. */
    memcpy(packet + 28u, net_mac, 6u);
    packet[236] = 99u; packet[237] = 130u; packet[238] = 83u; packet[239] = 99u;
    packet[p++] = 53u; packet[p++] = 1u; packet[p++] = message_type;
    if (include_requested) {
        packet[p++] = 50u; packet[p++] = 4u;
        write_be32(packet + p, dhcp.offered_ip); p += 4u;
        packet[p++] = 54u; packet[p++] = 4u;
        write_be32(packet + p, dhcp.server_ip); p += 4u;
    }
    packet[p++] = 55u; packet[p++] = 5u;
    packet[p++] = 1u; packet[p++] = 3u; packet[p++] = 6u;
    packet[p++] = 15u; packet[p++] = 51u;
    packet[p++] = 255u;
    (void)net_send_udp(0xFFFFFFFFu, NET_DHCP_CLIENT, NET_DHCP_SERVER,
                       packet, (uint16_t)p, 0u);
}

static void dhcp_start(void)
{
    dhcp.state = 1u;
    dhcp.retries = 1u;
    dhcp.xid = NET_DHCP_XID ^ (net_ticks * 0x10201u);
    dhcp.deadline = net_ticks + 300u;
    dhcp_send_message(1u, 0);
}

static void dhcp_parse_options(const uint8_t *packet, uint16_t length,
                               uint8_t *message_type, uint32_t *mask,
                               uint32_t *router, uint32_t *dns_ip,
                               uint32_t *server)
{
    uint32_t p = 240u;
    *message_type = 0;
    *mask = 0;
    *router = 0;
    *dns_ip = 0;
    *server = 0;
    while (p < length) {
        uint8_t code = packet[p++];
        uint8_t size;
        if (code == 0u) continue;
        if (code == 255u || p >= length) break;
        size = packet[p++];
        if (p + size > length) break;
        if (code == 53u && size == 1u) *message_type = packet[p];
        else if (code == 1u && size == 4u) *mask = read_be32(packet + p);
        else if (code == 3u && size >= 4u) *router = read_be32(packet + p);
        else if (code == 6u && size >= 4u) *dns_ip = read_be32(packet + p);
        else if (code == 54u && size == 4u) *server = read_be32(packet + p);
        p += size;
    }
}

static void dhcp_receive(const uint8_t *payload, uint16_t length)
{
    uint8_t type;
    uint32_t mask, router, dns_ip, server;
    uint32_t offered;
    if (length < 240u || payload[0] != 2u || read_be32(payload + 4u) != dhcp.xid)
        return;
    offered = read_be32(payload + 16u);
    dhcp_parse_options(payload, length, &type, &mask, &router, &dns_ip, &server);
    if (type == 2u && dhcp.state == 1u && offered) {
        dhcp.offered_ip = offered;
        dhcp.server_ip = server ? server : read_be32(payload + 20u);
        dhcp.offered_mask = mask ? mask : 0xFFFFFF00u;
        dhcp.offered_gateway = router;
        dhcp.offered_dns = dns_ip;
        dhcp.state = 2u;
        dhcp.retries = 1u;
        dhcp.deadline = net_ticks + 300u;
        dhcp_send_message(3u, 1);
    } else if (type == 5u && dhcp.state == 2u && offered == dhcp.offered_ip) {
        net_ip = offered;
        net_mask = mask ? mask : dhcp.offered_mask;
        net_gateway = router ? router : dhcp.offered_gateway;
        net_dns = dns_ip ? dns_ip : dhcp.offered_dns;
        if (!net_dns) net_dns = 0x0A000203u;
        net_configured = 1u;
        dhcp.state = 3u;
        dhcp.deadline = net_ticks;
    } else if (type == 6u) {
        dhcp.state = 0u;
        dhcp.deadline = net_ticks + 100u;
    }
}

static int dns_skip_name(const uint8_t *packet, uint32_t length, uint32_t *position)
{
    uint32_t p = *position;
    uint32_t steps = 0;
    while (p < length && steps++ < 128u) {
        uint8_t n = packet[p];
        if ((n & 0xC0u) == 0xC0u) {
            if (p + 1u >= length) return -1;
            p += 2u;
            *position = p;
            return 0;
        }
        ++p;
        if (!n) {
            *position = p;
            return 0;
        }
        if (p + n > length) return -1;
        p += n;
    }
    return -1;
}

static void dns_receive(const uint8_t *packet, uint16_t length)
{
    uint32_t p = 12u;
    uint16_t questions, answers;
    if (!dns_query.waiting || length < 12u || read_be16(packet) != dns_query.id)
        return;
    if (!(read_be16(packet + 2u) & 0x8000u) || (read_be16(packet + 2u) & 0x000Fu))
        return;
    questions = read_be16(packet + 4u);
    answers = read_be16(packet + 6u);
    for (uint32_t i = 0; i < questions; ++i) {
        if (dns_skip_name(packet, length, &p) != 0 || p + 4u > length) return;
        p += 4u;
    }
    for (uint32_t i = 0; i < answers; ++i) {
        uint16_t type, klass, rdlength;
        if (dns_skip_name(packet, length, &p) != 0 || p + 10u > length) return;
        type = read_be16(packet + p);
        klass = read_be16(packet + p + 2u);
        rdlength = read_be16(packet + p + 8u);
        p += 10u;
        if (p + rdlength > length) return;
        if (type == 1u && klass == 1u && rdlength == 4u) {
            dns_query.result_ip = read_be32(packet + p);
            dns_query.done = 1u;
            dns_query.waiting = 0u;
            return;
        }
        p += rdlength;
    }
}

static void net_handle_udp(uint32_t source_ip, const uint8_t *udp, uint16_t length)
{
    uint16_t source_port, destination_port, udp_length;
    if (length < 8u) return;
    source_port = read_be16(udp);
    destination_port = read_be16(udp + 2u);
    udp_length = read_be16(udp + 4u);
    if (udp_length < 8u || udp_length > length) return;
    if (source_port == NET_DHCP_SERVER && destination_port == NET_DHCP_CLIENT) {
        dhcp_receive(udp + 8u, (uint16_t)(udp_length - 8u));
    } else if (source_port == NET_DNS_PORT && destination_port == NET_DNS_LOCAL_PORT &&
               source_ip == dns_query.server_ip) {
        dns_receive(udp + 8u, (uint16_t)(udp_length - 8u));
    }
}

static int net_send_icmp(uint32_t destination, uint8_t type, uint8_t code,
                         uint16_t identifier, uint16_t sequence)
{
    uint8_t packet[8];
    memset(packet, 0, sizeof(packet));
    packet[0] = type;
    packet[1] = code;
    write_be16(packet + 4u, identifier);
    write_be16(packet + 6u, sequence);
    write_be16(packet + 2u, internet_checksum(packet, sizeof(packet)));
    return net_send_ipv4(destination, IP_PROTO_ICMP, packet, sizeof(packet), 0u);
}

static void net_handle_icmp(uint32_t source_ip, uint32_t destination_ip,
                            const uint8_t *packet, uint16_t length)
{
    if (length < 8u) return;
    if (packet[0] == 8u && net_configured && destination_ip == net_ip) {
        uint8_t reply[64];
        if (length > sizeof(reply)) return;
        memcpy(reply, packet, length);
        reply[0] = 0u;
        write_be16(reply + 2u, 0u);
        write_be16(reply + 2u, internet_checksum(reply, length));
        (void)net_send_ipv4(source_ip, IP_PROTO_ICMP, reply, length, 0u);
    } else if (packet[0] == 0u && ping_state.waiting &&
               source_ip == ping_state.destination &&
               read_be16(packet + 4u) == ping_state.identifier &&
               read_be16(packet + 6u) == ping_state.sequence) {
        ping_state.rtt = (net_ticks - ping_state.sent_tick) * NET_TICK_MS;
        ping_state.done = 1u;
        ping_state.waiting = 0u;
    }
}

static int tcp_send_segment(uint8_t flags, const void *data, uint16_t length,
                            uint32_t sequence, uint32_t acknowledgement)
{
    uint8_t segment[20u + 1460u];
    uint16_t total = (uint16_t)(20u + length);
    if (length > 1460u) return -1;
    memset(segment, 0, 20u);
    write_be16(segment, tcp_client.local_port);
    write_be16(segment + 2u, tcp_client.remote_port);
    write_be32(segment + 4u, sequence);
    write_be32(segment + 8u, acknowledgement);
    segment[12] = 0x50u;
    segment[13] = flags;
    {
        uint32_t receive_window = NET_TCP_DATA_MAX - tcp_client.data_length;
        if (receive_window > 65535u) receive_window = 65535u;
        write_be16(segment + 14u, (uint16_t)receive_window);
    }
    if (length && data) memcpy(segment + 20u, data, length);
    write_be16(segment + 16u,
               transport_checksum(net_ip, tcp_client.remote_ip, IP_PROTO_TCP, segment, total));
    return net_send_ipv4(tcp_client.remote_ip, IP_PROTO_TCP, segment, total, 0u);
}

static void tcp_send_ack(void)
{
    (void)tcp_send_segment(0x10u, NULL, 0u, tcp_client.snd_nxt, tcp_client.rcv_nxt);
}

static void tcp_ring_write(const uint8_t *source, uint32_t length)
{
    uint32_t tail = (tcp_client.data_head + tcp_client.data_length) % NET_TCP_DATA_MAX;
    uint32_t first = NET_TCP_DATA_MAX - tail;
    if (first > length) first = length;
    memcpy(tcp_client.data + tail, source, first);
    if (length > first)
        memcpy(tcp_client.data, source + first, length - first);
    tcp_client.data_length += length;
}

static void net_handle_tcp(uint32_t source_ip, const uint8_t *segment, uint16_t length)
{
    uint16_t source_port, destination_port;
    uint32_t sequence, acknowledgement;
    uint8_t header_length, flags;
    uint16_t data_length;
    const uint8_t *data;

    if (length < 20u || tcp_client.state == TCP_CLOSED || source_ip != tcp_client.remote_ip)
        return;
    if (transport_checksum(source_ip, net_ip, IP_PROTO_TCP, segment, length) != 0u)
        return;
    source_port = read_be16(segment);
    destination_port = read_be16(segment + 2u);
    if (source_port != tcp_client.remote_port || destination_port != tcp_client.local_port)
        return;
    sequence = read_be32(segment + 4u);
    acknowledgement = read_be32(segment + 8u);
    header_length = (uint8_t)((segment[12] >> 4) * 4u);
    flags = segment[13];
    if (header_length < 20u || header_length > length) return;
    data = segment + header_length;
    data_length = (uint16_t)(length - header_length);

    if (flags & 0x04u) {
        tcp_client.error = 1u;
        tcp_client.state = TCP_FAILED;
        return;
    }
    if (tcp_client.state == TCP_SYN_SENT) {
        if ((flags & 0x12u) == 0x12u && acknowledgement == tcp_client.snd_nxt) {
            tcp_client.rcv_nxt = sequence + 1u;
            tcp_client.snd_una = acknowledgement;
            tcp_client.remote_mss = 536u;
            for (uint32_t option = 20u; option < header_length;) {
                uint8_t kind = segment[option];
                uint8_t option_length;
                if (kind == 0u) break;
                if (kind == 1u) { ++option; continue; }
                if (option + 1u >= header_length) break;
                option_length = segment[option + 1u];
                if (option_length < 2u || option + option_length > header_length) break;
                if (kind == 2u && option_length == 4u) {
                    uint16_t mss = read_be16(segment + option + 2u);
                    if (mss >= 536u && mss < 1461u)
                        tcp_client.remote_mss = mss;
                }
                option += option_length;
            }
            tcp_client.state = TCP_ESTABLISHED;
            tcp_client.last_activity = net_ticks;
            tcp_send_ack();
        }
        return;
    }
    if (tcp_client.state != TCP_ESTABLISHED && tcp_client.state != TCP_CLOSING)
        return;

    if ((flags & 0x10u) &&
        (int32_t)(acknowledgement - tcp_client.snd_una) > 0 &&
        (int32_t)(tcp_client.snd_nxt - acknowledgement) >= 0)
        tcp_client.snd_una = acknowledgement;

    if (data_length) {
        if (sequence == tcp_client.rcv_nxt) {
            uint32_t available = NET_TCP_DATA_MAX - tcp_client.data_length;
            uint32_t copy = data_length < available ? data_length : available;
            if (copy) {
                tcp_ring_write(data, copy);
                tcp_client.rcv_nxt += copy;
                tcp_client.last_activity = net_ticks;
            }
        }
        /* ACK only contiguous bytes actually accepted into the stream buffer.
           A full buffer or out-of-order segment is naturally retransmitted. */
        tcp_send_ack();
    }

    if (flags & 0x01u) {
        if (sequence + data_length == tcp_client.rcv_nxt) {
            ++tcp_client.rcv_nxt;
            tcp_client.peer_closed = 1u;
            tcp_client.state = TCP_CLOSING;
        }
        tcp_send_ack();
        tcp_client.last_activity = net_ticks;
    }
}

static void net_process_ipv4(const uint8_t *frame, uint16_t frame_length)
{
    const uint8_t *ip = frame + 14u;
    uint8_t header_length;
    uint16_t total_length;
    uint32_t source_ip, destination_ip;
    if (frame_length < 34u || (ip[0] >> 4) != 4u) return;
    header_length = (uint8_t)((ip[0] & 0x0Fu) * 4u);
    total_length = read_be16(ip + 2u);
    if (header_length < 20u || total_length < header_length ||
        total_length > frame_length - 14u)
        return;
    if (internet_checksum(ip, header_length) != 0u) return;
    source_ip = read_be32(ip + 12u);
    destination_ip = read_be32(ip + 16u);
    if (source_ip)
        arp_cache_store(source_ip, frame + 6u);
    switch (ip[9]) {
        case IP_PROTO_UDP:
            net_handle_udp(source_ip, ip + header_length,
                           (uint16_t)(total_length - header_length));
            break;
        case IP_PROTO_TCP:
            net_handle_tcp(source_ip, ip + header_length,
                           (uint16_t)(total_length - header_length));
            break;
        case IP_PROTO_ICMP:
            net_handle_icmp(source_ip, destination_ip, ip + header_length,
                            (uint16_t)(total_length - header_length));
            break;
        default:
            break;
    }
}

static void net_process_frame(const uint8_t *frame, uint16_t length)
{
    uint16_t type;
    if (length < 14u) return;
    type = read_be16(frame + 12u);
    if (type == ETH_TYPE_ARP)
        net_process_arp(frame, length);
    else if (type == ETH_TYPE_IPV4)
        net_process_ipv4(frame, length);
}

static void dhcp_tick(void)
{
    if (dhcp.state == 0u) {
        if (net_ticks >= dhcp.deadline)
            dhcp_start();
        return;
    }
    if (dhcp.state == 3u || (int32_t)(net_ticks - dhcp.deadline) < 0)
        return;
    if (dhcp.retries < 4u) {
        ++dhcp.retries;
        dhcp.deadline = net_ticks + 300u;
        if (dhcp.state == 1u) dhcp_send_message(1u, 0);
        else if (dhcp.state == 2u) dhcp_send_message(3u, 1);
        return;
    }
    /* QEMU SLIRP's documented default lease, used only if DHCP did not answer. */
    if (!net_configured) {
        net_ip = 0x0A00020Fu;
        net_mask = 0xFFFFFF00u;
        net_gateway = 0x0A000202u;
        net_dns = 0x0A000203u;
        net_configured = 1u;
        dhcp.state = 3u;
    }
}

int net_init(void)
{
    memset(net_mac, 0, sizeof(net_mac));
    memset(arp_cache, 0, sizeof(arp_cache));
    memset(&dhcp, 0, sizeof(dhcp));
    memset(&dns_query, 0, sizeof(dns_query));
    memset(&ping_state, 0, sizeof(ping_state));
    memset(&tcp_client, 0, sizeof(tcp_client));
    net_ip = net_mask = net_gateway = net_dns = 0;
    net_ticks = 0;
    net_ip_id = 1u;
    net_started = 0u;
    net_configured = 0u;
    net_service_running = 0u;
    if (rtl8139_init() != 0)
        return -1;
    memcpy(net_mac, rtl8139_mac(), 6u);
    net_started = 1u;
    dhcp.deadline = 0u;
    return 0;
}


int net_start_service(void)
{
    uint32_t task_id;
    if (!net_started) return -1;
    if (net_service_running) return 0;
    task_id = task_create(net_service, 0);
    if (!task_id) return -1;
    net_service_running = 1u;
    return 0;
}

void net_service(void *arg)
{
    (void)arg;
    for (;;) {
        int received;
        ++net_ticks;
        while ((received = rtl8139_receive(net_frame, sizeof(net_frame))) > 0)
            net_process_frame(net_frame, (uint16_t)received);
        dhcp_tick();
        task_sleep(1u);
    }
}

int net_is_ready(void)
{
    return net_started && net_configured;
}

int net_is_service_running(void)
{
    return net_service_running != 0u;
}

void net_get_ipv4(uint8_t out[4])
{
    if (!out) return;
    out[0] = (uint8_t)(net_ip >> 24);
    out[1] = (uint8_t)(net_ip >> 16);
    out[2] = (uint8_t)(net_ip >> 8);
    out[3] = (uint8_t)net_ip;
}

void net_get_mac(uint8_t out[6])
{
    if (out) memcpy(out, net_mac, 6u);
}

static int dns_query_name(const char *hostname, uint32_t *ip)
{
    uint8_t packet[512];
    uint32_t p = 12u;
    uint32_t label_start = 0;
    uint16_t id = (uint16_t)(0x5100u ^ (uint16_t)net_ticks);
    uint32_t start;
    if (!hostname || !*hostname || !ip || !net_dns) return -1;
    memset(packet, 0, sizeof(packet));
    write_be16(packet, id);
    write_be16(packet + 2u, 0x0100u);
    write_be16(packet + 4u, 1u);
    while (*hostname) {
        label_start = p++;
        while (*hostname && *hostname != '.') {
            if (p >= sizeof(packet) - 6u || p - label_start > 63u) return -1;
            packet[p++] = (uint8_t)*hostname++;
        }
        packet[label_start] = (uint8_t)(p - label_start - 1u);
        if (*hostname == '.') ++hostname;
    }
    packet[p++] = 0u;
    write_be16(packet + p, 1u); p += 2u;
    write_be16(packet + p, 1u); p += 2u;

    dns_query.id = id;
    dns_query.server_ip = net_dns;
    dns_query.result_ip = 0;
    dns_query.done = 0u;
    dns_query.waiting = 1u;
    if (net_send_udp(net_dns, NET_DNS_LOCAL_PORT, NET_DNS_PORT, packet, (uint16_t)p, 0u) != 0) {
        dns_query.waiting = 0u;
        return -1;
    }
    start = net_ticks;
    while (!dns_query.done && (uint32_t)(net_ticks - start) < 500u)
        task_sleep(1u);
    dns_query.waiting = 0u;
    if (!dns_query.done || !dns_query.result_ip) return -1;
    *ip = dns_query.result_ip;
    return 0;
}

int net_ping(const char *ipv4, uint32_t timeout_ms, uint32_t *rtt_ms)
{
    uint32_t destination;
    uint32_t start;
    if (!net_is_ready() || ipv4_parse(ipv4, &destination) != 0) return -1;
    ping_state.identifier = (uint16_t)(0x4950u ^ (uint16_t)net_ticks);
    ping_state.sequence++;
    ping_state.destination = destination;
    ping_state.done = 0u;
    ping_state.waiting = 1u;
    ping_state.sent_tick = net_ticks;
    if (net_send_icmp(destination, 8u, 0u, ping_state.identifier, ping_state.sequence) != 0) {
        ping_state.waiting = 0u;
        return -1;
    }
    start = net_ticks;
    if (!timeout_ms) timeout_ms = 1000u;
    while (!ping_state.done && (uint32_t)(net_ticks - start) * NET_TICK_MS < timeout_ms)
        task_sleep(1u);
    ping_state.waiting = 0u;
    if (!ping_state.done) return -2;
    if (rtt_ms) *rtt_ms = ping_state.rtt;
    return 0;
}

int net_tcp_connect(const char *host, uint16_t port)
{
    uint32_t remote_ip, start;
    int result;

    if (!host || !*host || !port || !net_started || !net_service_running || !net_is_ready())
        return -1;
    if (tcp_client.state != TCP_CLOSED && tcp_client.state != TCP_FAILED)
        return -1;
    if (ipv4_parse(host, &remote_ip) != 0 && dns_query_name(host, &remote_ip) != 0)
        return -2;

    memset(&tcp_client, 0, sizeof(tcp_client));
    tcp_client.remote_ip = remote_ip;
    tcp_client.remote_port = port;
    tcp_client.local_port = net_ephemeral++;
    if (net_ephemeral < NET_TCP_LOCAL_BASE) net_ephemeral = NET_TCP_LOCAL_BASE;
    /* This is a transport sequence number, not a cryptographic entropy source. */
    tcp_client.iss = (net_ticks * 7919u) ^ 0x4950534Fu;
    tcp_client.snd_nxt = tcp_client.iss;
    tcp_client.snd_una = tcp_client.iss;
    tcp_client.remote_mss = 536u;
    tcp_client.state = TCP_SYN_SENT;
    tcp_client.last_activity = net_ticks;

    /* Every retransmitted SYN must keep the original sequence number. */
    ++tcp_client.snd_nxt;
    for (uint32_t attempt = 0; attempt < 3u; ++attempt) {
        result = tcp_send_segment(0x02u, NULL, 0u, tcp_client.iss, 0u);
        if (result != 0) {
            tcp_client.state = TCP_CLOSED;
            return -3;
        }
        start = net_ticks;
        while (tcp_client.state == TCP_SYN_SENT &&
               (uint32_t)(net_ticks - start) < 150u)
            task_sleep(1u);
        if (tcp_client.state == TCP_ESTABLISHED)
            return 0;
        if (tcp_client.error)
            break;
    }
    tcp_client.state = TCP_CLOSED;
    return -4;
}

int net_tcp_write(const void *data, uint32_t length)
{
    const uint8_t *bytes = (const uint8_t *)data;
    uint32_t offset = 0;

    if ((!data && length) || tcp_client.state != TCP_ESTABLISHED || tcp_client.peer_closed)
        return -1;
    while (offset < length) {
        uint32_t maximum = tcp_client.remote_mss ? tcp_client.remote_mss : 536u;
        uint16_t chunk = (uint16_t)((length - offset) > maximum ? maximum : (length - offset));
        uint32_t sequence = tcp_client.snd_nxt;
        uint32_t acknowledged_bytes = 0u;
        int acknowledged = 0;
        uint32_t target_sequence = sequence + chunk;

        tcp_client.snd_nxt = target_sequence;
        for (uint32_t attempt = 0; attempt < 4u; ++attempt) {
            uint32_t start;
            uint32_t pending = chunk - acknowledged_bytes;
            if (pending && tcp_send_segment(0x18u, bytes + offset + acknowledged_bytes,
                    (uint16_t)pending, sequence + acknowledged_bytes,
                    tcp_client.rcv_nxt) != 0) {
                tcp_client.error = 1u;
                tcp_client.state = TCP_FAILED;
                return -2;
            }
            start = net_ticks;
            while ((int32_t)(tcp_client.snd_una - target_sequence) < 0 &&
                   tcp_client.state == TCP_ESTABLISHED &&
                   (uint32_t)(net_ticks - start) < 100u)
                task_sleep(1u);
            if ((int32_t)(tcp_client.snd_una - target_sequence) >= 0) {
                acknowledged = 1;
                break;
            }
            if ((int32_t)(tcp_client.snd_una - sequence) > 0) {
                acknowledged_bytes = (uint32_t)(tcp_client.snd_una - sequence);
                if (acknowledged_bytes > chunk) acknowledged_bytes = chunk;
            }
        }
        if (!acknowledged) {
            tcp_client.error = 1u;
            tcp_client.state = TCP_FAILED;
            return -3;
        }
        offset += chunk;
    }
    return (int)offset;
}

int net_tcp_read(void *data, uint32_t capacity, uint32_t timeout_ms)
{
    uint32_t start, timeout_ticks;
    uint8_t *destination = (uint8_t *)data;
    uint32_t amount, first;

    if (!data || !capacity)
        return -1;
    if (tcp_client.state != TCP_ESTABLISHED && tcp_client.state != TCP_CLOSING &&
        !(tcp_client.state == TCP_FAILED && tcp_client.data_length))
        return -1;
    timeout_ticks = timeout_ms ? ((timeout_ms + NET_TICK_MS - 1u) / NET_TICK_MS) : 0xFFFFFFFFu;
    start = net_ticks;
    while (!tcp_client.data_length && !tcp_client.peer_closed && !tcp_client.error) {
        if (timeout_ticks != 0xFFFFFFFFu &&
            (uint32_t)(net_ticks - start) >= timeout_ticks)
            return -2;
        task_sleep(1u);
    }
    if (tcp_client.error && !tcp_client.data_length)
        return -1;
    if (!tcp_client.data_length && tcp_client.peer_closed)
        return 0;

    amount = tcp_client.data_length < capacity ? tcp_client.data_length : capacity;
    first = NET_TCP_DATA_MAX - tcp_client.data_head;
    if (first > amount) first = amount;
    memcpy(destination, tcp_client.data + tcp_client.data_head, first);
    if (amount > first)
        memcpy(destination + first, tcp_client.data, amount - first);
    tcp_client.data_head = (tcp_client.data_head + amount) % NET_TCP_DATA_MAX;
    tcp_client.data_length -= amount;
    tcp_send_ack(); /* Advertise the newly available receive-window space. */
    return (int)amount;
}

void net_tcp_close(void)
{
    if ((tcp_client.state == TCP_ESTABLISHED || tcp_client.state == TCP_CLOSING) &&
        !tcp_client.local_closed) {
        uint32_t sequence = tcp_client.snd_nxt;
        uint32_t start;
        if (tcp_send_segment(0x11u, NULL, 0u, sequence, tcp_client.rcv_nxt) == 0) {
            ++tcp_client.snd_nxt;
            tcp_client.local_closed = 1u;
            start = net_ticks;
            while ((int32_t)(tcp_client.snd_una - tcp_client.snd_nxt) < 0 &&
                   (uint32_t)(net_ticks - start) < 50u)
                task_sleep(1u);
        }
    }
    tcp_client.state = TCP_CLOSED;
    tcp_client.peer_closed = 1u;
}

static int url_parse(const char *url, char *host, uint32_t host_capacity,
                     char *path, uint32_t path_capacity, uint16_t *port)
{
    const char *p;
    uint32_t h = 0, q = 0;
    uint32_t parsed_port = 80u;
    if (!url || !host || !path || !port) return -1;
    if (strncmp(url, "https://", 8u) == 0) return -2;
    if (strncmp(url, "http://", 7u) != 0) return -1;
    p = url + 7u;
    while (*p && *p != '/' && *p != ':' && *p != '?' && *p != '#') {
        if (h + 1u >= host_capacity) return -1;
        host[h++] = *p++;
    }
    host[h] = '\0';
    if (!h) return -1;
    if (*p == ':') {
        ++p;
        parsed_port = 0;
        while (*p >= '0' && *p <= '9') {
            parsed_port = parsed_port * 10u + (uint32_t)(*p++ - '0');
            if (parsed_port > 65535u) return -1;
        }
        if (!parsed_port) return -1;
    }
    if (*p == '#') return -1;
    if (*p == '?') {
        if (path_capacity < 2u) return -1;
        path[q++] = '/';
    }
    while (*p && *p != '#') {
        if (q + 1u >= path_capacity) return -1;
        path[q++] = *p++;
    }
    if (!q) path[q++] = '/';
    path[q] = '\0';
    *port = (uint16_t)parsed_port;
    return 0;
}

int net_http_get(const char *url, char *response, uint32_t capacity, uint32_t *response_size)
{
    char host[128];
    char path[512];
    char request[1024];
    uint16_t port;
    uint32_t used = 0;
    int result, request_length, timed_out = 0;

    if (response_size) *response_size = 0;
    if (!response || capacity < 2u) return -1;
    response[0] = '\0';
    if (!net_started) return -9;
    if (!net_service_running) return -10;
    if (!net_is_ready()) return -3;
    result = url_parse(url, host, sizeof(host), path, sizeof(path), &port);
    if (result != 0) return result;

    result = net_tcp_connect(host, port);
    if (result != 0)
        return result == -2 ? -4 : (result == -4 ? -6 : -9);

    request_length = snprintf(request, sizeof(request),
        "GET %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: IPSOSBrowser/0.1\r\n"
        "Accept: text/html,text/plain,image/png,image/jpeg,*/*\r\n"
        "Accept-Encoding: identity\r\nConnection: close\r\n\r\n", path, host);
    if (request_length <= 0 || (uint32_t)request_length >= sizeof(request) || request_length > 1460) {
        net_tcp_close();
        return -7;
    }
    result = net_tcp_write(request, (uint32_t)request_length);
    if (result != request_length) {
        net_tcp_close();
        return -9;
    }

    while (used < capacity - 1u) {
        result = net_tcp_read(response + used, capacity - 1u - used, 10000u);
        if (result > 0) {
            used += (uint32_t)result;
            continue;
        }
        if (result == 0)
            break;
        if (result == -2) {
            timed_out = 1;
            break;
        }
        net_tcp_close();
        response[0] = '\0';
        return -8;
    }
    response[used] = '\0';
    if (response_size) *response_size = used;
    net_tcp_close();
    if (!used || timed_out)
        return -8;
    return 0;
}
