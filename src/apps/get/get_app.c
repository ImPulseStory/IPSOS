#include "http_response.h"
#include "../../include/net.h"
#include "../net/http_client.h"
#include "../net/tls_client.h"
#include "../../include/unistd.h"
#include "../../include/stdio.h"
#include <stdint.h>
#include <stddef.h>
#include <string.h>

#define GET_RESPONSE_CAPACITY 24576u
#define GET_PATH_CAPACITY 256u

extern void term_print(const char *text);
extern void term_print_int(int value);

static uint8_t response_buffer[GET_RESPONSE_CAPACITY];
static char destination_path[GET_PATH_CAPACITY];

static int get_make_destination(const char *input)
{
    char cwd[GET_PATH_CAPACITY];
    uint32_t cwd_length, input_length;
    if (!input || !*input) return -1;
    input_length = (uint32_t)strlen(input);
    if (input_length >= sizeof(destination_path)) return -1;
    if (input[0] == '/') {
        memcpy(destination_path, input, input_length + 1u);
        return 0;
    }
    if (!getcwd(cwd, sizeof(cwd))) return -1;
    cwd_length = (uint32_t)strlen(cwd);
    if (cwd_length + input_length + 2u > sizeof(destination_path)) return -1;
    memcpy(destination_path, cwd, cwd_length);
    if (cwd_length > 1u && destination_path[cwd_length - 1u] == '/') --cwd_length;
    if (cwd_length == 0u || destination_path[cwd_length - 1u] != '/')
        destination_path[cwd_length++] = '/';
    memcpy(destination_path + cwd_length, input, input_length + 1u);
    return 0;
}

int main(int argc, char **argv, char **envp)
{
    uint32_t received = 0, body_offset = 0, body_size = 0;
    size_t written;
    FILE *output;
    int result;
    int is_https;
    (void)envp;

    if (argc < 3 || !argv[1] || !argv[2]) {
        term_print("Usage: get <http[s]://URL> <destination>\n");
        return 1;
    }
    is_https = strncmp(argv[1], "https://", 8u) == 0;
    if (strncmp(argv[1], "http://", 7u) != 0 && !is_https) {
        term_print("get: only http:// and https:// URLs are supported\n");
        return 1;
    }
    if (!net_is_ready()) {
        term_print("get: network is not configured; run 'net' first\n");
        return 1;
    }
    if (get_make_destination(argv[2]) != 0) {
        term_print("get: invalid or too long destination path\n");
        return 1;
    }

    term_print("GET ");
    term_print(argv[1]);
    term_print("\n");
    result = ips_http_get(argv[1], (char *)response_buffer,
                          sizeof(response_buffer), &received);
    if (result != 0) {
        if (result == -4) term_print("get: DNS lookup failed\n");
        else if (result == -6) term_print("get: TCP connection timed out\n");
        else if (result == -8) term_print("get: empty or incomplete HTTP response\n");
        else if (result == -10 && is_https) { term_print("get: TLS setup/verification failed: "); term_print(ips_tls_last_error()); term_print("\n"); }
        else if (result == -10) term_print("get: network service is not running\n");
        else if (result == -11) term_print("get: TLS request write failed\n");
        else if (result == -12) term_print("get: TLS response read failed\n");
        else if (result == -13) term_print("get: response exceeds the 24 KiB limit\n");
        else if (result == -14) term_print("get: HTTPS server returned an empty response\n");
        else term_print("get: HTTP request failed\n");
        return 1;
    }

    result = get_http_parse_response(response_buffer, received, &body_offset, &body_size);
    if (result > 0) {
        term_print("get: server returned HTTP status ");
        term_print_int(result);
        term_print("\n");
        return 1;
    }
    if (result < 0) {
        term_print("get: malformed or incomplete HTTP response\n");
        return 1;
    }

    /* Use the public stdio API already exported to embedded TCC.  Its FAT32
       backend creates/truncates the destination and commits data on fclose. */
    output = fopen(destination_path, "wb");
    if (!output) {
        term_print("get: cannot open destination (check FAT32 and the path)\n");
        return 1;
    }
    written = fwrite(response_buffer + body_offset, 1u, body_size, output);
    if (written != body_size) {
        (void)fclose(output);
        term_print("get: FAT32 write failed or file is too large\n");
        return 1;
    }
    if (fclose(output) != 0) {
        term_print("get: FAT32 could not commit the downloaded file\n");
        return 1;
    }
    term_print("Downloaded ");
    term_print_int((int)body_size);
    term_print(" bytes\nSaved: ");
    term_print(destination_path);
    term_print("\n");
    if (received >= sizeof(response_buffer) - 1u)
        term_print("Warning: response reached the current 24 KiB receive limit\n");
    return 0;
}
