#include "../src/apps/get/http_response.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static void test_content_length_binary(void)
{
    uint8_t response[] = "HTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\nA" "\0" "BC";
    uint32_t offset = 0, size = 0;
    assert(get_http_parse_response(response, (uint32_t)sizeof(response) - 1u, &offset, &size) == 0);
    assert(size == 4u);
    assert(response[offset] == 'A' && response[offset + 1u] == 0 &&
           response[offset + 2u] == 'B' && response[offset + 3u] == 'C');
}

static void test_chunked(void)
{
    uint8_t response[] = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n4\r\nWiki\r\n5\r\npedia\r\n0\r\n\r\n";
    uint32_t offset = 0, size = 0;
    assert(get_http_parse_response(response, (uint32_t)sizeof(response) - 1u, &offset, &size) == 0);
    assert(size == 9u);
    assert(memcmp(response + offset, "Wikipedia", 9u) == 0);
}

static void test_status_and_truncation(void)
{
    uint8_t redirect[] = "HTTP/1.1 302 Found\r\nLocation: /file\r\nContent-Length: 0\r\n\r\n";
    uint8_t truncated[] = "HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\nabc";
    uint32_t offset = 0, size = 0;
    assert(get_http_parse_response(redirect, (uint32_t)sizeof(redirect) - 1u, &offset, &size) == 302);
    assert(get_http_parse_response(truncated, (uint32_t)sizeof(truncated) - 1u, &offset, &size) < 0);
}

int main(void)
{
    test_content_length_binary();
    test_chunked();
    test_status_and_truncation();
    puts("HTTP response parser tests: PASS");
    return 0;
}
