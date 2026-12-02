#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#define STBI_NO_THREAD_LOCALS
#define STBI_MAX_DIMENSIONS 8192
#include "../external/src/stb/stb_image.h"

static int test_valid(const char *path, int expected_width, int expected_height,
                      int expect_alpha)
{
    FILE *file = fopen(path, "rb");
    long length;
    unsigned char *data;
    unsigned char *rgba;
    int width = 0, height = 0, channels = 0;
    int result = 1;

    if (!file || fseek(file, 0, SEEK_END) != 0 || (length = ftell(file)) <= 0 ||
        fseek(file, 0, SEEK_SET) != 0) {
        if (file) fclose(file);
        return 1;
    }
    data = (unsigned char *)malloc((size_t)length);
    if (!data) { fclose(file); return 1; }
    if (fread(data, 1, (size_t)length, file) != (size_t)length) goto done;
    if (!stbi_info_from_memory(data, (int)length, &width, &height, &channels)) goto done;
    if (width != expected_width || height != expected_height) goto done;
    rgba = stbi_load_from_memory(data, (int)length, &width, &height, &channels, 4);
    if (!rgba) goto done;
    if (expect_alpha && rgba[3] != 0u) {
        stbi_image_free(rgba);
        goto done;
    }
    stbi_image_free(rgba);
    result = 0;
done:
    free(data);
    fclose(file);
    return result;
}

static int test_truncated(const char *path)
{
    FILE *file = fopen(path, "rb");
    long length;
    unsigned char *data;
    unsigned char *rgba;
    int width = 0, height = 0, channels = 0;
    int rejected = 0;
    if (!file || fseek(file, 0, SEEK_END) != 0 || (length = ftell(file)) <= 0 ||
        fseek(file, 0, SEEK_SET) != 0) {
        if (file) fclose(file);
        return 0;
    }
    data = (unsigned char *)malloc((size_t)length);
    if (!data) { fclose(file); return 0; }
    if (fread(data, 1, (size_t)length, file) == (size_t)length) {
        rgba = stbi_load_from_memory(data, (int)length, &width, &height, &channels, 4);
        if (!rgba) rejected = 1;
        if (rgba) stbi_image_free(rgba);
    }
    free(data);
    fclose(file);
    return rejected;
}

int main(int argc, char **argv)
{
    if (argc != 4) return 2;
    if (test_valid(argv[1], 9, 7, 1) != 0) return 3;
    if (test_valid(argv[2], 11, 5, 0) != 0) return 4;
    if (!test_truncated(argv[3])) return 5;
    puts("imgview decoder tests: PASS (transparent PNG, JPEG, truncated input)");
    return 0;
}
