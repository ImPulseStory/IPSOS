#include "http_client.h"
#include "tls_client.h"
#include "../../include/net.h"
#include "../../include/stdio.h"
#include "../../include/string.h"
#include <stdint.h>

#define IPS_HTTP_HOST_MAX 256u
#define IPS_HTTP_PATH_MAX 768u
#define IPS_HTTP_REQUEST_MAX 1200u

static int parse_https_url(const char *url, char *host, size_t host_cap,
                           char *path, size_t path_cap, uint16_t *port)
{
    const char *authority, *end, *colon, *path_start, *fragment;
    size_t host_len, path_len;
    unsigned long port_value = 443u;

    if (!url || strncmp(url, "https://", 8u) != 0) return -1;
    authority = url + 8u;
    end = authority;
    while (*end && *end != '/' && *end != '?' && *end != '#') ++end;
    if (end == authority || (size_t)(end - authority) >= host_cap) return -1;
    colon = NULL;
    for (const char *p = authority; p < end; ++p) {
        if (*p == '@') return -1; /* credentials in URLs are not supported */
        if (*p == ':') colon = p;
    }
    host_len = colon ? (size_t)(colon - authority) : (size_t)(end - authority);
    if (host_len == 0u || host_len >= host_cap) return -1;
    memcpy(host, authority, host_len);
    host[host_len] = '\0';
    /* Keep the authority strictly DNS/IPv4-hostname syntax. This rejects
       control characters, whitespace, IPv6 literals and header injection. */
    for (size_t i = 0; i < host_len; ++i) {
        unsigned char c = (unsigned char)host[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
              (c >= '0' && c <= '9') || c == '.' || c == '-'))
            return -1;
    }

    if (colon) {
        const char *p = colon + 1;
        if (p == end) return -1;
        port_value = 0;
        while (p < end) {
            if (*p < '0' || *p > '9') return -1;
            port_value = port_value * 10u + (unsigned long)(*p - '0');
            if (port_value > 65535u) return -1;
            ++p;
        }
        if (port_value == 0u) return -1;
    }
    *port = (uint16_t)port_value;

    path_start = end;
    if (*path_start == '?' ) {
        if (path_cap < 3u) return -1;
        path[0] = '/';
        path_start++;
        path_len = strlen(path_start);
        if (path_len + 2u > path_cap) return -1;
        memcpy(path + 1u, path_start, path_len + 1u);
    } else if (*path_start == '/') {
        ++path_start;
        path_len = strlen(path_start);
        if (path_len + 2u > path_cap) return -1;
        path[0] = '/';
        memcpy(path + 1u, path_start, path_len + 1u);
    } else {
        if (path_cap < 2u) return -1;
        path[0] = '/';
        path[1] = '\0';
    }
    fragment = strchr(path, '#');
    if (fragment) ((char *)fragment)[0] = '\0';
    /* A raw control character or space must never reach the HTTP request line. */
    for (const unsigned char *p = (const unsigned char *)path; *p; ++p) {
        if (*p <= 0x20u || *p == 0x7fu) return -1;
    }
    return 0;
}

int ips_http_get(const char *url, char *response, uint32_t capacity,
                 uint32_t *response_size)
{
    char host[IPS_HTTP_HOST_MAX];
    char path[IPS_HTTP_PATH_MAX];
    char request[IPS_HTTP_REQUEST_MAX];
    uint16_t port;
    int request_len, result;
    uint32_t received = 0;
    unsigned read_timeouts = 0;

    if (!url || !response || capacity < 2u || !response_size) return -1;
    *response_size = 0;
    response[0] = '\0';
    if (strncmp(url, "http://", 7u) == 0)
        return net_http_get(url, response, capacity, response_size);
    if (strncmp(url, "https://", 8u) != 0) return -1;
    if (parse_https_url(url, host, sizeof(host), path, sizeof(path), &port) != 0)
        return -1;
    if (!net_is_ready()) return -3;

    result = ips_tls_connect(host, port);
    if (result != 0) {
        /* Keep DNS and connect timeouts distinct; normalize TLS setup,
           certificate and handshake failures for the app error UI. */
        if (result == -4 || result == -6) return result;
        return -10;
    }
    if (port == 443u)
        request_len = snprintf(request, sizeof(request),
            "GET %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: IPSOS/0.1\r\nConnection: close\r\nAccept: */*\r\n\r\n",
            path, host);
    else
        request_len = snprintf(request, sizeof(request),
            "GET %s HTTP/1.0\r\nHost: %s:%u\r\nUser-Agent: IPSOS/0.1\r\nConnection: close\r\nAccept: */*\r\n\r\n",
            path, host, (unsigned)port);
    if (request_len <= 0 || (unsigned)request_len >= sizeof(request) ||
        ips_tls_write(request, (uint32_t)request_len) != request_len) {
        ips_tls_close();
        return -11;
    }

    while (received < capacity - 1u) {
        result = ips_tls_read(response + received, capacity - received - 1u,
                              3000u);
        if (result == 0) break;
        if (result == -2) {
            if (++read_timeouts >= 4u) {
                ips_tls_close();
                response[received] = '\0';
                return -12;
            }
            continue;
        }
        if (result < 0) {
            ips_tls_close();
            response[received] = '\0';
            return -12;
        }
        read_timeouts = 0;
        received += (uint32_t)result;
    }
    if (received == capacity - 1u) {
        ips_tls_close();
        response[received] = '\0';
        return -13; /* bounded response buffer filled; no silent truncation */
    }
    response[received] = '\0';
    *response_size = received;
    ips_tls_close();
    return received ? 0 : -14;
}
