#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../src/apps/net/http_client.h"
#include "../src/apps/net/tls_client.h"
#include "../src/include/net.h"

static int tls_connect_result;
static int tls_connect_calls;

int net_is_ready(void) { return 1; }
int net_http_get(const char *url, char *response, uint32_t capacity, uint32_t *received)
{
    (void)url; (void)response; (void)capacity;
    if (received) *received = 0;
    return -99;
}
int ips_tls_connect(const char *hostname, uint16_t port)
{
    assert(strcmp(hostname, "example.com") == 0);
    assert(port == 443u);
    ++tls_connect_calls;
    return tls_connect_result;
}
int ips_tls_write(const void *data, uint32_t length)
{ (void)data; (void)length; return -1; }
int ips_tls_read(void *data, uint32_t capacity, uint32_t timeout_ms)
{ (void)data; (void)capacity; (void)timeout_ms; return -1; }
void ips_tls_close(void) { }
const char *ips_tls_last_error(void) { return "stub TLS error"; }

int main(void)
{
    char response[64];
    uint32_t received = 0;
    int result;

    tls_connect_result = -1; /* certificate or handshake error */
    result = ips_http_get("https://example.com/", response,
                          sizeof(response), &received);
    assert(result == -10);
    assert(tls_connect_calls == 1);

    tls_connect_result = -4; /* DNS failure */
    result = ips_http_get("https://example.com/", response,
                          sizeof(response), &received);
    assert(result == -4);

    tls_connect_result = -6; /* TCP connect timeout */
    result = ips_http_get("https://example.com/", response,
                          sizeof(response), &received);
    assert(result == -6);

    result = ips_http_get("https://bad host/", response,
                          sizeof(response), &received);
    assert(result == -1); /* URL rejected before connecting */
    assert(tls_connect_calls == 3);

    puts("HTTPS TLS error dispatch tests: PASS");
    return 0;
}
