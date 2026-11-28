/*
 * IPSOS FAT32 driver.
 *
 * The public ips_* API is kept for application compatibility, but all on-disk
 * metadata is standard FAT32.  Formatting/migration is deliberately a host
 * operation: the kernel never formats a disk as a side effect of mounting.
 */
#include "../include/ipsfs.h"
#include "../include/ata.h"
#include <stddef.h>
#include <stdint.h>

#define FAT32_PARTITION_START_DEFAULT 2048u
#define FAT32_ATTR_READ_ONLY 0x01u
#define FAT32_ATTR_HIDDEN    0x02u
#define FAT32_ATTR_SYSTEM    0x04u
#define FAT32_ATTR_VOLUME    0x08u
#define FAT32_ATTR_DIRECTORY 0x10u
#define FAT32_ATTR_ARCHIVE   0x20u
#define FAT32_ATTR_LFN       0x0Fu
#define FAT32_EOC            0x0FFFFFFFu
#define FAT32_EOC_MIN        0x0FFFFFF8u
#define FAT32_BAD_CLUSTER    0x0FFFFFF7u
#define FAT32_MAX_LFN_UNITS  255u
#define FAT32_MAX_LFN_ENTRIES 20u
#define FAT32_MAX_PATH       255u
#define FAT32_DIR_ENTRIES_PER_SECTOR 16u

#define TYPE_FREE 0u
#define TYPE_FILE 1u
#define TYPE_DIR  2u

/* One-sector write-back cache for the active FAT sector. */
typedef struct {
    uint32_t partition_start;
    uint32_t partition_sectors;
    uint32_t total_sectors;
    uint32_t fat_sectors;
    uint32_t data_start;
    uint32_t data_clusters;
    uint32_t max_cluster;
    uint32_t root_cluster;
    uint32_t next_free_hint;
    uint32_t sectors_per_cluster;
    uint32_t reserved_sectors;
    uint32_t fat_count;
    uint32_t fat_cache_index;
    int fat_cache_valid;
    int fat_cache_dirty;
    int mounted;
    uint8_t fat_cache[512];
} fat32_fs_t;

static fat32_fs_t g_fs;

/* A directory item includes the short entry and the physical locations of
 * its preceding LFN records, so delete can reclaim the complete name. */
typedef struct {
    char name[256];
    uint8_t attr;
    uint8_t short_name[11];
    uint32_t first_cluster;
    uint32_t size;
    uint32_t short_lba;
    uint16_t short_offset;
    uint32_t lfn_lba[FAT32_MAX_LFN_ENTRIES];
    uint16_t lfn_offset[FAT32_MAX_LFN_ENTRIES];
    uint8_t lfn_count;
} fat32_dirent_t;

typedef int (*fat32_dir_callback_t)(const fat32_dirent_t *entry, void *context);

typedef struct {
    const char *name;
    fat32_dirent_t *result;
    int found;
} fat32_find_context_t;

typedef struct {
    char *buffer;
    int capacity;
    int position;
    int count;
} fat32_list_context_t;

typedef struct {
    const uint8_t *alias;
    int found;
} fat32_alias_context_t;

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void mem_zero(void *dst, size_t n)
{
    uint8_t *p = (uint8_t *)dst;
    while (n--) *p++ = 0;
}

static void mem_copy(void *dst, const void *src, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    while (n--) *d++ = *s++;
}

static size_t str_len(const char *s)
{
    size_t n = 0;
    if (!s) return 0;
    while (s[n]) ++n;
    return n;
}

static int ascii_lower(int c)
{
    return (c >= 'A' && c <= 'Z') ? c + ('a' - 'A') : c;
}

static int name_equal(const char *a, const char *b)
{
    size_t i = 0;
    if (!a || !b) return 0;
    while (a[i] && b[i]) {
        if (ascii_lower((uint8_t)a[i]) != ascii_lower((uint8_t)b[i])) return 0;
        ++i;
    }
    return a[i] == 0 && b[i] == 0;
}

static int sector_read(uint32_t lba, void *buffer)
{
    if (!buffer) return -1;
    return read_sector((unsigned int)(uintptr_t)buffer, lba, 1);
}

static int sector_write(uint32_t lba, const void *buffer)
{
    return ata_write_sector(lba, (uint8_t *)buffer, 1);
}

static int cluster_valid(uint32_t cluster)
{
    return cluster >= 2u && cluster <= g_fs.max_cluster;
}

static uint32_t cluster_lba(uint32_t cluster)
{
    return g_fs.data_start + (cluster - 2u) * g_fs.sectors_per_cluster;
}

static int cluster_zero(uint32_t cluster)
{
    uint8_t zero[512];
    uint32_t lba;
    mem_zero(zero, sizeof(zero));
    if (!cluster_valid(cluster)) return -1;
    lba = cluster_lba(cluster);
    for (uint32_t i = 0; i < g_fs.sectors_per_cluster; ++i)
        if (sector_write(lba + i, zero) != 0) return -1;
    return 0;
}

static int fat_flush(void)
{
    uint32_t fat_lba;
    if (!g_fs.fat_cache_valid || !g_fs.fat_cache_dirty) return 0;
    fat_lba = g_fs.partition_start + g_fs.reserved_sectors + g_fs.fat_cache_index;
    for (uint32_t copy = 0; copy < g_fs.fat_count; ++copy) {
        if (sector_write(fat_lba + copy * g_fs.fat_sectors, g_fs.fat_cache) != 0)
            return -1;
    }
    if (ata_flush_cache() != 0) return -1;
    g_fs.fat_cache_dirty = 0;
    return 0;
}

static int fat_load_sector(uint32_t fat_sector_index)
{
    uint32_t lba;
    if (fat_sector_index >= g_fs.fat_sectors) return -1;
    if (g_fs.fat_cache_valid && g_fs.fat_cache_index == fat_sector_index) return 0;
    if (fat_flush() != 0) return -1;
    lba = g_fs.partition_start + g_fs.reserved_sectors + fat_sector_index;
    if (sector_read(lba, g_fs.fat_cache) != 0) {
        g_fs.fat_cache_valid = 0;
        return -1;
    }
    g_fs.fat_cache_index = fat_sector_index;
    g_fs.fat_cache_valid = 1;
    g_fs.fat_cache_dirty = 0;
    return 0;
}

static int fat_get(uint32_t cluster, uint32_t *value)
{
    uint32_t byte_offset, sector_index, in_sector;
    if (!value || cluster > g_fs.max_cluster) return -1;
    byte_offset = cluster * 4u;
    sector_index = byte_offset / 512u;
    in_sector = byte_offset % 512u;
    if (fat_load_sector(sector_index) != 0) return -1;
    *value = rd32(g_fs.fat_cache + in_sector) & 0x0FFFFFFFu;
    return 0;
}

static int fat_set(uint32_t cluster, uint32_t value)
{
    uint32_t byte_offset, sector_index, in_sector;
    if (cluster > g_fs.max_cluster) return -1;
    byte_offset = cluster * 4u;
    sector_index = byte_offset / 512u;
    in_sector = byte_offset % 512u;
    if (fat_load_sector(sector_index) != 0) return -1;
    value = (rd32(g_fs.fat_cache + in_sector) & 0xF0000000u) |
            (value & 0x0FFFFFFFu);
    wr32(g_fs.fat_cache + in_sector, value);
    g_fs.fat_cache_dirty = 1;
    return 0;
}

static int fat_next(uint32_t cluster, uint32_t *next)
{
    uint32_t value;
    if (!cluster_valid(cluster) || fat_get(cluster, &value) != 0) return -1;
    if (value >= FAT32_EOC_MIN) {
        *next = 0;
        return 0;
    }
    if (value == FAT32_BAD_CLUSTER || !cluster_valid(value)) return -1;
    *next = value;
    return 0;
}

static int fat_alloc_cluster(uint32_t *out_cluster)
{
    uint32_t start, c;
    if (!out_cluster) return -1;
    start = g_fs.next_free_hint;
    if (!cluster_valid(start)) start = 2;
    c = start;
    do {
        uint32_t value;
        if (fat_get(c, &value) != 0) return -1;
        if (value == 0) {
            if (fat_set(c, FAT32_EOC) != 0 || fat_flush() != 0) return -1;
            if (cluster_zero(c) != 0) {
                (void)fat_set(c, 0);
                (void)fat_flush();
                return -1;
            }
            g_fs.next_free_hint = (c >= g_fs.max_cluster) ? 2u : c + 1u;
            *out_cluster = c;
            return 0;
        }
        c = (c >= g_fs.max_cluster) ? 2u : c + 1u;
    } while (c != start);
    return -1;
}

static int fat_free_chain(uint32_t first)
{
    uint32_t current = first;
    uint32_t steps = 0;
    while (current) {
        uint32_t next;
        if (!cluster_valid(current) || ++steps > g_fs.data_clusters) return -1;
        if (fat_next(current, &next) != 0) return -1;
        if (fat_set(current, 0) != 0) return -1;
        current = next;
    }
    return fat_flush();
}

static int cluster_read(uint32_t cluster, uint32_t sector_in_cluster, void *buffer)
{
    if (!cluster_valid(cluster) || sector_in_cluster >= g_fs.sectors_per_cluster) return -1;
    return sector_read(cluster_lba(cluster) + sector_in_cluster, buffer);
}

static int cluster_write(uint32_t cluster, uint32_t sector_in_cluster, const void *buffer)
{
    if (!cluster_valid(cluster) || sector_in_cluster >= g_fs.sectors_per_cluster) return -1;
    return sector_write(cluster_lba(cluster) + sector_in_cluster, buffer);
}

static int utf8_decode_one(const uint8_t *s, uint32_t *codepoint, uint32_t *used)
{
    uint32_t c;
    if (s[0] < 0x80) { *codepoint = s[0]; *used = 1; return 0; }
    if ((s[0] & 0xE0) == 0xC0 && s[1] && (s[1] & 0xC0) == 0x80) {
        c = ((uint32_t)(s[0] & 0x1F) << 6) | (s[1] & 0x3F);
        if (c < 0x80) return -1;
        *codepoint = c; *used = 2; return 0;
    }
    if ((s[0] & 0xF0) == 0xE0 && s[1] && s[2] &&
        (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80) {
        c = ((uint32_t)(s[0] & 0x0F) << 12) |
            ((uint32_t)(s[1] & 0x3F) << 6) | (s[2] & 0x3F);
        if (c < 0x800 || (c >= 0xD800 && c <= 0xDFFF)) return -1;
        *codepoint = c; *used = 3; return 0;
    }
    if ((s[0] & 0xF8) == 0xF0 && s[1] && s[2] && s[3] &&
        (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80 &&
        (s[3] & 0xC0) == 0x80) {
        c = ((uint32_t)(s[0] & 0x07) << 18) |
            ((uint32_t)(s[1] & 0x3F) << 12) |
            ((uint32_t)(s[2] & 0x3F) << 6) | (s[3] & 0x3F);
        if (c < 0x10000 || c > 0x10FFFF) return -1;
        *codepoint = c; *used = 4; return 0;
    }
    return -1;
}

static int utf8_to_utf16(const char *name, uint16_t *out, uint32_t capacity, uint32_t *units)
{
    uint32_t count = 0;
    const uint8_t *p = (const uint8_t *)name;
    if (!name || !out || !units || !*name) return -1;
    { size_t n = str_len(name); if (!n || name[n - 1] == ' ' || name[n - 1] == '.') return -1; }
    while (*p) {
        uint32_t cp, used;
        if (utf8_decode_one(p, &cp, &used) != 0 || cp == 0 || cp < 0x20 ||
            cp == '/' || cp == '\\' || cp == ':' || cp == '*' || cp == '?' ||
            cp == '"' || cp == '<' || cp == '>' || cp == '|') return -1;
        if (cp <= 0xFFFF) {
            if (count >= capacity) return -1;
            out[count++] = (uint16_t)cp;
        } else {
            cp -= 0x10000;
            if (count + 2u > capacity) return -1;
            out[count++] = (uint16_t)(0xD800u + (cp >> 10));
            out[count++] = (uint16_t)(0xDC00u + (cp & 0x3FFu));
        }
        p += used;
    }
    if ((count == 1 && out[0] == '.') || (count == 2 && out[0] == '.' && out[1] == '.')) return -1;
    *units = count;
    return count ? 0 : -1;
}

static int utf16_to_utf8(const uint16_t *in, uint32_t units, char *out, uint32_t capacity)
{
    uint32_t pos = 0;
    for (uint32_t i = 0; i < units; ++i) {
        uint32_t cp = in[i];
        if (cp == 0 || cp == 0xFFFF) break;
        if (cp >= 0xD800 && cp <= 0xDBFF) {
            uint32_t low;
            if (i + 1 >= units) return -1;
            low = in[++i];
            if (low < 0xDC00 || low > 0xDFFF) return -1;
            cp = 0x10000u + ((cp - 0xD800u) << 10) + (low - 0xDC00u);
        } else if (cp >= 0xDC00 && cp <= 0xDFFF) return -1;
        if (cp < 0x80) {
            if (pos + 1 >= capacity) return -1;
            out[pos++] = (char)cp;
        } else if (cp < 0x800) {
            if (pos + 2 >= capacity) return -1;
            out[pos++] = (char)(0xC0 | (cp >> 6));
            out[pos++] = (char)(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            if (pos + 3 >= capacity) return -1;
            out[pos++] = (char)(0xE0 | (cp >> 12));
            out[pos++] = (char)(0x80 | ((cp >> 6) & 0x3F));
            out[pos++] = (char)(0x80 | (cp & 0x3F));
        } else {
            if (pos + 4 >= capacity) return -1;
            out[pos++] = (char)(0xF0 | (cp >> 18));
            out[pos++] = (char)(0x80 | ((cp >> 12) & 0x3F));
            out[pos++] = (char)(0x80 | ((cp >> 6) & 0x3F));
            out[pos++] = (char)(0x80 | (cp & 0x3F));
        }
    }
    if (pos >= capacity) return -1;
    out[pos] = 0;
    return 0;
}

static uint8_t short_checksum(const uint8_t name[11])
{
    uint8_t sum = 0;
    for (uint32_t i = 0; i < 11; ++i)
        sum = (uint8_t)(((sum & 1u) ? 0x80u : 0u) + (sum >> 1) + name[i]);
    return sum;
}

static void short_name_to_utf8(const uint8_t *entry, char *out, uint32_t capacity)
{
    uint32_t p = 0;
    for (uint32_t i = 0; i < 8 && entry[i] != ' '; ++i) {
        uint8_t c = entry[i] == 0x05 ? 0xE5 : entry[i];
        if (p + 1 >= capacity) break;
        if (entry[12] & 0x08) c = (uint8_t)ascii_lower(c);
        out[p++] = (char)c;
    }
    if (entry[8] != ' ') {
        if (p + 1 < capacity) out[p++] = '.';
        for (uint32_t i = 8; i < 11 && entry[i] != ' '; ++i) {
            uint8_t c = entry[i];
            if (entry[12] & 0x10) c = (uint8_t)ascii_lower(c);
            if (p + 1 >= capacity) break;
            out[p++] = (char)c;
        }
    }
    out[p] = 0;
}

static void lfn_copy_piece(uint16_t *name, const uint8_t *entry, uint32_t ordinal)
{
    static const uint8_t offsets[13] = {1,3,5,7,9,14,16,18,20,22,24,28,30};
    uint32_t base = (ordinal - 1u) * 13u;
    for (uint32_t i = 0; i < 13; ++i)
        name[base + i] = rd16(entry + offsets[i]);
}

static int dir_iterate(uint32_t dir_cluster, fat32_dir_callback_t callback, void *context)
{
    uint32_t cluster = dir_cluster, steps = 0;
    uint16_t lfn_name[260];
    uint32_t lfn_expected = 0;
    uint8_t lfn_checksum = 0;
    uint8_t lfn_count = 0;
    uint32_t lfn_lba[FAT32_MAX_LFN_ENTRIES];
    uint16_t lfn_offset[FAT32_MAX_LFN_ENTRIES];
    int lfn_valid = 0;

    if (!cluster_valid(dir_cluster)) return -1;
    for (;;) {
        if (!cluster_valid(cluster) || ++steps > g_fs.data_clusters) return -1;
        for (uint32_t s = 0; s < g_fs.sectors_per_cluster; ++s) {
            uint8_t sector[512];
            uint32_t lba = cluster_lba(cluster) + s;
            if (sector_read(lba, sector) != 0) return -1;
            for (uint32_t slot = 0; slot < FAT32_DIR_ENTRIES_PER_SECTOR; ++slot) {
                uint8_t *raw = sector + slot * 32u;
                uint8_t first = raw[0];
                if (first == 0x00) return 0;
                if (first == 0xE5) {
                    lfn_valid = 0; lfn_count = 0; lfn_expected = 0;
                    continue;
                }
                if (raw[11] == FAT32_ATTR_LFN) {
                    uint32_t ordinal = raw[0] & 0x1Fu;
                    if (raw[0] & 0x40u) {
                        for (uint32_t z = 0; z < 260; ++z) lfn_name[z] = 0xFFFFu;
                        lfn_valid = (ordinal >= 1u && ordinal <= FAT32_MAX_LFN_ENTRIES);
                        lfn_expected = ordinal;
                        lfn_checksum = raw[13];
                        lfn_count = 0;
                    }
                    if (!lfn_valid || ordinal != lfn_expected || raw[12] != 0 ||
                        rd16(raw + 26) != 0 || raw[13] != lfn_checksum ||
                        lfn_count >= FAT32_MAX_LFN_ENTRIES) {
                        lfn_valid = 0; lfn_count = 0; lfn_expected = 0;
                        continue;
                    }
                    lfn_copy_piece(lfn_name, raw, ordinal);
                    lfn_lba[lfn_count] = lba;
                    lfn_offset[lfn_count] = (uint16_t)(slot * 32u);
                    ++lfn_count;
                    --lfn_expected;
                    continue;
                }
                if (raw[11] & FAT32_ATTR_VOLUME) {
                    lfn_valid = 0; lfn_count = 0; lfn_expected = 0;
                    continue;
                }
                {
                    fat32_dirent_t item;
                    mem_zero(&item, sizeof(item));
                    item.attr = raw[11];
                    mem_copy(item.short_name, raw, 11);
                    item.first_cluster = ((uint32_t)rd16(raw + 20) << 16) | rd16(raw + 26);
                    item.first_cluster &= 0x0FFFFFFFu;
                    item.size = rd32(raw + 28);
                    item.short_lba = lba;
                    item.short_offset = (uint16_t)(slot * 32u);
                    if (lfn_valid && lfn_expected == 0 &&
                        short_checksum(raw) == lfn_checksum &&
                        utf16_to_utf8(lfn_name, 260, item.name, sizeof(item.name)) == 0) {
                        item.lfn_count = lfn_count;
                        for (uint32_t q = 0; q < lfn_count; ++q) {
                            item.lfn_lba[q] = lfn_lba[q];
                            item.lfn_offset[q] = lfn_offset[q];
                        }
                    } else {
                        short_name_to_utf8(raw, item.name, sizeof(item.name));
                        item.lfn_count = 0;
                    }
                    lfn_valid = 0; lfn_count = 0; lfn_expected = 0;
                    if (item.name[0] && callback) {
                        int r = callback(&item, context);
                        if (r != 0) return r;
                    }
                }
            }
        }
        {
            uint32_t next;
            if (fat_next(cluster, &next) != 0) return -1;
            if (!next) return 0;
            cluster = next;
        }
    }
}

static int find_callback(const fat32_dirent_t *entry, void *context)
{
    fat32_find_context_t *ctx = (fat32_find_context_t *)context;
    if (name_equal(entry->name, ctx->name)) {
        *ctx->result = *entry;
        ctx->found = 1;
        return 1;
    }
    return 0;
}

static int find_in_dir(uint32_t dir_cluster, const char *name, fat32_dirent_t *out)
{
    fat32_find_context_t ctx;
    int result;
    if (!name || !out) return -1;
    ctx.name = name;
    ctx.result = out;
    ctx.found = 0;
    result = dir_iterate(dir_cluster, find_callback, &ctx);
    if (result < 0) return -2;
    return ctx.found ? 0 : -1;
}

static int resolve_internal(const char *path, fat32_dirent_t *out, uint32_t *parent_out)
{
    char component[256];
    size_t path_len, pos = 0;
    uint32_t current = g_fs.root_cluster;
    fat32_dirent_t current_entry;
    int have_current = 0;
    if (!g_fs.mounted || !path) return -1;
    path_len = str_len(path);
    if (path_len > FAT32_MAX_PATH) return -1;
    if (path_len == 0 || (path_len == 1 && path[0] == '/')) {
        mem_zero(&current_entry, sizeof(current_entry));
        current_entry.attr = FAT32_ATTR_DIRECTORY;
        current_entry.first_cluster = g_fs.root_cluster;
        current_entry.name[0] = '/'; current_entry.name[1] = 0;
        if (out) *out = current_entry;
        if (parent_out) *parent_out = g_fs.root_cluster;
        return 0;
    }
    while (pos < path_len) {
        size_t n = 0;
        fat32_dirent_t found;
        while (pos < path_len && path[pos] == '/') ++pos;
        if (pos >= path_len) break;
        while (pos < path_len && path[pos] != '/') {
            if (n + 1 >= sizeof(component)) return -1;
            component[n++] = path[pos++];
        }
        component[n] = 0;
        if (!n || (n == 1 && component[0] == '.')) continue;
        if (n == 2 && component[0] == '.' && component[1] == '.') {
            if (current != g_fs.root_cluster) {
                if (find_in_dir(current, "..", &found) != 0 ||
                    !(found.attr & FAT32_ATTR_DIRECTORY) || !cluster_valid(found.first_cluster)) return -1;
                current = found.first_cluster;
            }
            have_current = 0;
            continue;
        }
        if (find_in_dir(current, component, &found) != 0) return -1;
        if (parent_out) *parent_out = current;
        have_current = 1;
        current_entry = found;
        /* More components follow: the current item must be a directory. */
        {
            size_t look = pos;
            while (look < path_len && path[look] == '/') ++look;
            if (look < path_len) {
                if (!(found.attr & FAT32_ATTR_DIRECTORY) || !cluster_valid(found.first_cluster)) return -1;
                current = found.first_cluster;
            }
        }
    }
    if (!have_current) {
        /* A path ending in slash or dot components denotes the current dir. */
        mem_zero(&current_entry, sizeof(current_entry));
        current_entry.attr = FAT32_ATTR_DIRECTORY;
        current_entry.first_cluster = current;
        current_entry.name[0] = '/'; current_entry.name[1] = 0;
    }
    if (out) *out = current_entry;
    return 0;
}

static int split_parent(const char *path, char *parent, uint32_t parent_capacity,
                        char *name, uint32_t name_capacity)
{
    char copy[FAT32_MAX_PATH + 1];
    size_t len, slash = (size_t)-1;
    if (!path || !parent || !name) return -1;
    len = str_len(path);
    if (!len || len > FAT32_MAX_PATH) return -1;
    mem_copy(copy, path, len + 1);
    while (len > 1 && copy[len - 1] == '/') copy[--len] = 0;
    for (size_t i = 0; i < len; ++i) if (copy[i] == '/') slash = i;
    if (slash == (size_t)-1) {
        if (parent_capacity < 2) return -1;
        parent[0] = '/'; parent[1] = 0;
        if (len + 1 > name_capacity) return -1;
        mem_copy(name, copy, len + 1);
    } else {
        size_t nlen = len - slash - 1;
        if (!nlen || nlen + 1 > name_capacity) return -1;
        mem_copy(name, copy + slash + 1, nlen);
        name[nlen] = 0;
        if (slash == 0) {
            if (parent_capacity < 2) return -1;
            parent[0] = '/'; parent[1] = 0;
        } else {
            if (slash + 1 > parent_capacity) return -1;
            mem_copy(parent, copy, slash);
            parent[slash] = 0;
        }
    }
    return 0;
}

static int alias_callback(const fat32_dirent_t *entry, void *context)
{
    fat32_alias_context_t *ctx = (fat32_alias_context_t *)context;
    for (uint32_t i = 0; i < 11; ++i) if (entry->short_name[i] != ctx->alias[i]) return 0;
    ctx->found = 1;
    return 1;
}

static int make_short_alias(uint32_t parent_cluster, const char *name, uint8_t alias[11])
{
    char base[256], ext[256];
    size_t len = str_len(name), dot = (size_t)-1;
    if (!len || len > FAT32_MAX_PATH) return -1;
    for (size_t i = 0; i < len; ++i) if (name[i] == '.') dot = i;
    size_t base_len = (dot == (size_t)-1) ? len : dot;
    size_t ext_len = (dot == (size_t)-1) ? 0 : len - dot - 1;
    size_t bp = 0, ep = 0;
    for (size_t i = 0; i < base_len && bp + 1 < sizeof(base); ++i) {
        uint8_t c = (uint8_t)name[i];
        if (c >= 0x80) continue;
        c = (uint8_t)ascii_lower(c);
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-')
            base[bp++] = (char)(c >= 'a' && c <= 'z' ? c - 32 : c);
    }
    for (size_t i = 0; i < ext_len && ep + 1 < sizeof(ext); ++i) {
        uint8_t c = (uint8_t)name[dot + 1 + i];
        if (c >= 0x80) continue;
        c = (uint8_t)ascii_lower(c);
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))
            ext[ep++] = (char)(c >= 'a' && c <= 'z' ? c - 32 : c);
    }
    if (!bp) { base[0] = 'F'; base[1] = 'I'; base[2] = 'L'; base[3] = 'E'; bp = 4; }
    base[bp] = 0; ext[ep] = 0;
    for (uint32_t suffix = 1; suffix < 1000000u; ++suffix) {
        char digits[12]; uint32_t dn = 0, v = suffix;
        uint8_t candidate[11];
        while (v) { digits[dn++] = (char)('0' + (v % 10u)); v /= 10u; }
        for (uint32_t i = 0; i < 11; ++i) candidate[i] = ' ';
        {
            char tail[12]; uint32_t tn = 0;
            tail[tn++] = '~';
            while (dn) tail[tn++] = digits[--dn];
            uint32_t prefix = bp < (8u - tn) ? (uint32_t)bp : (8u - tn);
            for (uint32_t i = 0; i < prefix; ++i) candidate[i] = (uint8_t)base[i];
            for (uint32_t i = 0; i < tn; ++i) candidate[prefix + i] = (uint8_t)tail[i];
        }
        for (uint32_t i = 0; i < ep && i < 3u; ++i) candidate[8u + i] = (uint8_t)ext[i];
        {
            fat32_alias_context_t ctx;
            ctx.alias = candidate; ctx.found = 0;
            if (dir_iterate(parent_cluster, alias_callback, &ctx) < 0) return -1;
            if (!ctx.found) { mem_copy(alias, candidate, 11); return 0; }
        }
    }
    return -1;
}

static int find_free_slots(uint32_t dir_cluster, uint32_t needed,
                           uint32_t *lbas, uint16_t *offsets)
{
    uint32_t cluster = dir_cluster, steps = 0, run = 0;
    int end_seen = 0;
    if (!needed || needed > FAT32_MAX_LFN_ENTRIES + 1u) return -1;
    for (;;) {
        if (!cluster_valid(cluster) || ++steps > g_fs.data_clusters) return -1;
        for (uint32_t s = 0; s < g_fs.sectors_per_cluster; ++s) {
            uint8_t sector[512];
            uint32_t lba = cluster_lba(cluster) + s;
            if (sector_read(lba, sector) != 0) return -1;
            for (uint32_t slot = 0; slot < FAT32_DIR_ENTRIES_PER_SECTOR; ++slot) {
                uint8_t first = sector[slot * 32u];
                int free_slot;
                if (first == 0) end_seen = 1;
                free_slot = end_seen || first == 0xE5;
                if (free_slot) {
                    lbas[run] = lba;
                    offsets[run] = (uint16_t)(slot * 32u);
                    if (++run == needed) return 0;
                } else run = 0;
            }
        }
        {
            uint32_t next;
            if (fat_next(cluster, &next) != 0) return -1;
            if (!next) {
                uint32_t new_cluster;
                if (fat_alloc_cluster(&new_cluster) != 0) return -1;
                if (fat_set(cluster, new_cluster) != 0 || fat_flush() != 0)
                    return -1;
                /* A new cluster is all zeroes; end_seen remains true only if
                 * the directory already had a terminator. */
                cluster = new_cluster;
            } else cluster = next;
        }
    }
}

static int write_dir_slot(uint32_t lba, uint16_t offset, const uint8_t entry[32])
{
    uint8_t sector[512];
    if (offset > 480u || (offset & 31u)) return -1;
    if (sector_read(lba, sector) != 0) return -1;
    mem_copy(sector + offset, entry, 32);
    return sector_write(lba, sector);
}

static void build_short_entry(uint8_t raw[32], const uint8_t alias[11],
                              uint8_t attr, uint32_t first_cluster, uint32_t size)
{
    mem_zero(raw, 32);
    mem_copy(raw, alias, 11);
    raw[11] = attr;
    raw[12] = 0;
    wr16(raw + 14, 0);
    wr16(raw + 16, 0x5C21u); /* 2026-01-01 */
    wr16(raw + 18, 0x5C21u);
    wr16(raw + 20, (uint16_t)(first_cluster >> 16));
    wr16(raw + 22, 0);
    wr16(raw + 24, 0x5C21u);
    wr16(raw + 26, (uint16_t)first_cluster);
    wr32(raw + 28, size);
}

static int append_entry(uint32_t parent_cluster, const char *name, uint8_t attr,
                        uint32_t first_cluster, uint32_t size)
{
    uint16_t utf16[FAT32_MAX_LFN_UNITS];
    uint32_t units, lfn_entries, needed;
    uint8_t alias[11], checksum;
    uint8_t records[FAT32_MAX_LFN_ENTRIES + 1u][32];
    uint32_t lbas[FAT32_MAX_LFN_ENTRIES + 1u];
    uint16_t offsets[FAT32_MAX_LFN_ENTRIES + 1u];
    if (utf8_to_utf16(name, utf16, FAT32_MAX_LFN_UNITS, &units) != 0) return -1;
    if (make_short_alias(parent_cluster, name, alias) != 0) return -1;
    lfn_entries = (units + 12u) / 13u;
    needed = lfn_entries + 1u;
    checksum = short_checksum(alias);
    for (uint32_t i = 0; i < lfn_entries; ++i) {
        uint32_t ordinal = lfn_entries - i;
        uint8_t *e = records[i];
        static const uint8_t offsets13[13] = {1,3,5,7,9,14,16,18,20,22,24,28,30};
        mem_zero(e, 32);
        e[0] = (uint8_t)(ordinal | (i == 0 ? 0x40u : 0u));
        e[11] = FAT32_ATTR_LFN;
        e[12] = 0;
        e[13] = checksum;
        wr16(e + 26, 0);
        for (uint32_t j = 0; j < 13; ++j) {
            uint32_t pos = (ordinal - 1u) * 13u + j;
            uint16_t value = (pos < units) ? utf16[pos] : (pos == units ? 0 : 0xFFFFu);
            wr16(e + offsets13[j], value);
        }
    }
    build_short_entry(records[lfn_entries], alias, attr, first_cluster, size);
    if (find_free_slots(parent_cluster, needed, lbas, offsets) != 0) return -1;
    for (uint32_t i = 0; i < needed; ++i) {
        if (write_dir_slot(lbas[i], offsets[i], records[i]) != 0) {
            /* A partial LFN run must not become a phantom file. Mark every
             * slot attempted so far as deleted; the short entry is included
             * because the failed sector write may have partially completed. */
            uint8_t sector[512];
            for (uint32_t q = 0; q <= i; ++q) {
                if (sector_read(lbas[q], sector) == 0) {
                    sector[offsets[q]] = 0xE5;
                    (void)sector_write(lbas[q], sector);
                }
            }
            (void)ata_flush_cache();
            return -1;
        }
    }
    return ata_flush_cache();
}

static int dir_empty_callback(const fat32_dirent_t *entry, void *context)
{
    int *empty = (int *)context;
    if (!name_equal(entry->name, ".") && !name_equal(entry->name, "..")) {
        *empty = 0;
        return 1;
    }
    return 0;
}

static int directory_is_empty(uint32_t cluster)
{
    int empty = 1;
    int r = dir_iterate(cluster, dir_empty_callback, &empty);
    return r < 0 ? -1 : empty;
}

static int list_callback(const fat32_dirent_t *entry, void *context)
{
    fat32_list_context_t *ctx = (fat32_list_context_t *)context;
    size_t n;
    if (name_equal(entry->name, ".") || name_equal(entry->name, "..")) return 0;
    n = str_len(entry->name);
    if (ctx->position + (int)n + 2 > ctx->capacity) return -1;
    mem_copy(ctx->buffer + ctx->position, entry->name, n);
    ctx->position += (int)n;
    ctx->buffer[ctx->position++] = '\n';
    ++ctx->count;
    return 0;
}

static int delete_entry_records(const fat32_dirent_t *entry)
{
    uint8_t sector[512];
    /* Remove the short entry first. If I/O fails before it is deleted, the
     * visible name remains intact; leftover LFN slots are merely reclaimable
     * orphan records, never a half-deleted file. */
    if (sector_read(entry->short_lba, sector) != 0) return -1;
    sector[entry->short_offset] = 0xE5;
    if (sector_write(entry->short_lba, sector) != 0 || ata_flush_cache() != 0) return -1;
    for (uint32_t i = 0; i < entry->lfn_count; ++i) {
        if (sector_read(entry->lfn_lba[i], sector) != 0) return -1;
        sector[entry->lfn_offset[i]] = 0xE5;
        if (sector_write(entry->lfn_lba[i], sector) != 0) return -1;
    }
    return ata_flush_cache();
}

void ips_init(void)
{
    uint8_t mbr[512], boot[512];
    uint32_t partition_start = 0, partition_size = 0;
    uint32_t total, fat_size, data_sectors, clusters;
    int mbr_has_partitions = 0;
    uint8_t *part;

    mem_zero(&g_fs, sizeof(g_fs));
    g_fs.mounted = 0;
    if (!ata_init()) return;
    if (read_sector((unsigned int)(uintptr_t)mbr, 0, 1) != 0) return;

    if (mbr[510] == 0x55 && mbr[511] == 0xAA) {
        for (uint32_t i = 0; i < 4; ++i) {
            part = mbr + 446u + i * 16u;
            if (part[4] != 0 && rd32(part + 8) != 0 && rd32(part + 12) != 0) {
                mbr_has_partitions = 1;
                if (part[4] == 0x0Bu || part[4] == 0x0Cu ||
                    part[4] == 0x1Bu || part[4] == 0x1Cu) {
                    partition_start = rd32(part + 8);
                    partition_size = rd32(part + 12);
                    break;
                }
            }
        }
    }
    if (!partition_start) {
        if (mbr_has_partitions) return; /* Never guess inside an unknown partition map. */
        partition_start = FAT32_PARTITION_START_DEFAULT;
    }
    if (read_sector((unsigned int)(uintptr_t)boot, partition_start, 1) != 0) return;
    if (boot[510] != 0x55 || boot[511] != 0xAA) return;
    if (rd16(boot + 11) != 512u || boot[13] == 0 ||
        (boot[13] & (boot[13] - 1u)) != 0 || boot[13] > 128u ||
        rd16(boot + 14) < 16u || boot[16] < 1u || boot[16] > 2u ||
        rd16(boot + 17) != 0 || rd16(boot + 19) != 0 || rd16(boot + 22) != 0)
        return;

    total = rd32(boot + 32);
    fat_size = rd32(boot + 36);
    if (!total || !fat_size || (partition_size && total > partition_size)) return;
    if (partition_start > 0x0FFFFFFFu || total > 0x0FFFFFFFu - partition_start) return;
    if (rd16(boot + 40) & 0x0080u) return; /* mirrored FATs are required */
    if ((rd16(boot + 40) & 0x000Fu) != 0) return;

    g_fs.partition_start = partition_start;
    g_fs.partition_sectors = partition_size ? partition_size : total;
    g_fs.total_sectors = total;
    g_fs.fat_sectors = fat_size;
    g_fs.reserved_sectors = rd16(boot + 14);
    g_fs.fat_count = boot[16];
    g_fs.sectors_per_cluster = boot[13];
    if (g_fs.reserved_sectors >= total ||
        fat_size > (total - g_fs.reserved_sectors) / g_fs.fat_count) return;
    data_sectors = total - g_fs.reserved_sectors - g_fs.fat_count * fat_size;
    clusters = data_sectors / g_fs.sectors_per_cluster;
    if (clusters < 65525u) return; /* FAT32, not FAT16 disguised as FAT32. */
    g_fs.data_clusters = clusters;
    g_fs.max_cluster = clusters + 1u;
    g_fs.data_start = partition_start + g_fs.reserved_sectors + g_fs.fat_count * fat_size;
    g_fs.root_cluster = rd32(boot + 44) & 0x0FFFFFFFu;
    if (!cluster_valid(g_fs.root_cluster)) return;
    if ((clusters + 2u) * 4u > fat_size * 512u) return;
    g_fs.next_free_hint = 2;
    g_fs.fat_cache_valid = 0;
    g_fs.fat_cache_dirty = 0;
    g_fs.mounted = 1;
    {
        uint32_t root_value;
        if (fat_get(g_fs.root_cluster, &root_value) != 0 || root_value == 0 ||
            (root_value < FAT32_EOC_MIN && !cluster_valid(root_value))) {
            g_fs.mounted = 0;
            return;
        }
    }
    g_fs.next_free_hint = 3;
}

int ips_fs_ready(void)
{
    return g_fs.mounted;
}

/* Formatting is intentionally unavailable in the kernel.  The host-side
 * fat32_sync.py tool owns explicit disk creation and migration with backups. */
int ips_format(void)
{
    return -1;
}

int ips_resolve_path(const char *path)
{
    return resolve_internal(path, NULL, NULL) == 0 ? 1 : -1;
}

int ips_stat_path(const char *path, uint8_t *type, uint32_t *size)
{
    fat32_dirent_t entry;
    if (resolve_internal(path, &entry, NULL) != 0) return -1;
    if (type) *type = (entry.attr & FAT32_ATTR_DIRECTORY) ? TYPE_DIR : TYPE_FILE;
    if (size) *size = entry.size;
    return 0;
}

static int create_node(const char *path, uint8_t type)
{
    char parent_path[FAT32_MAX_PATH + 1], name[256];
    fat32_dirent_t parent_entry, existing;
    uint32_t parent_cluster, new_cluster = 0;
    uint8_t attr;
    if (!g_fs.mounted || split_parent(path, parent_path, sizeof(parent_path), name, sizeof(name)) != 0)
        return -1;
    if (resolve_internal(parent_path, &parent_entry, NULL) != 0 ||
        !(parent_entry.attr & FAT32_ATTR_DIRECTORY) || !cluster_valid(parent_entry.first_cluster))
        return -1;
    parent_cluster = parent_entry.first_cluster;
    {
        int lookup = find_in_dir(parent_cluster, name, &existing);
        if (lookup == 0 || lookup == -2) return -1;
    }
    if (type == TYPE_DIR) {
        uint8_t dot[32], dotdot[32], sector[512], alias_dot[11], alias_dotdot[11];
        if (fat_alloc_cluster(&new_cluster) != 0) return -1;
        mem_copy(alias_dot, ".          ", 11);
        mem_copy(alias_dotdot, "..         ", 11);
        build_short_entry(dot, alias_dot, FAT32_ATTR_DIRECTORY, new_cluster, 0);
        build_short_entry(dotdot, alias_dotdot, FAT32_ATTR_DIRECTORY, parent_cluster, 0);
        mem_zero(sector, sizeof(sector));
        mem_copy(sector, dot, 32);
        mem_copy(sector + 32, dotdot, 32);
        if (cluster_write(new_cluster, 0, sector) != 0 || ata_flush_cache() != 0) {
            (void)fat_free_chain(new_cluster);
            return -1;
        }
        attr = FAT32_ATTR_DIRECTORY;
    } else attr = FAT32_ATTR_ARCHIVE;
    if (append_entry(parent_cluster, name, attr, new_cluster, 0) != 0) {
        /* The short directory entry may have reached disk despite an I/O
         * error. Keep its cluster allocated rather than risk a dangling ref. */
        return -1;
    }
    return 0;
}

int ips_mkdir(const char *path)
{
    return create_node(path, TYPE_DIR);
}

int ips_create_file(const char *path)
{
    return create_node(path, TYPE_FILE);
}

int ips_read_file(const char *path, void *buf, uint32_t max_size, uint32_t *out_size)
{
    fat32_dirent_t entry;
    uint32_t remaining, cluster, output = 0, steps = 0;
    if (!g_fs.mounted || !buf) return -1;
    if (resolve_internal(path, &entry, NULL) != 0 || (entry.attr & FAT32_ATTR_DIRECTORY)) return -1;
    if (entry.size > max_size) return -1;
    if (out_size) *out_size = entry.size;
    if (entry.size == 0) return 0;
    if (!cluster_valid(entry.first_cluster)) return -1;
    remaining = entry.size;
    cluster = entry.first_cluster;
    while (remaining) {
        if (!cluster_valid(cluster) || ++steps > g_fs.data_clusters) return -1;
        for (uint32_t s = 0; s < g_fs.sectors_per_cluster && remaining; ++s) {
            uint8_t sector[512];
            uint32_t take = remaining > 512u ? 512u : remaining;
            if (cluster_read(cluster, s, sector) != 0) return -1;
            mem_copy((uint8_t *)buf + output, sector, take);
            output += take;
            remaining -= take;
        }
        if (remaining) {
            uint32_t next;
            if (fat_next(cluster, &next) != 0 || !next) return -1;
            cluster = next;
        }
    }
    return 0;
}

int ips_write_file(const char *path, const void *data, uint32_t size)
{
    fat32_dirent_t entry;
    uint32_t parent_cluster, old_first, new_first = 0, last = 0;
    uint32_t remaining = size, offset = 0, steps = 0;
    uint8_t sector[512];
    if (!g_fs.mounted || (size && !data)) return -1;
    if (resolve_internal(path, &entry, &parent_cluster) != 0 ||
        (entry.attr & FAT32_ATTR_DIRECTORY)) return -1;
    old_first = entry.first_cluster;
    while (remaining) {
        uint32_t fresh;
        if (fat_alloc_cluster(&fresh) != 0) {
            if (new_first) (void)fat_free_chain(new_first);
            return -1;
        }
        if (!new_first) new_first = fresh;
        if (last && fat_set(last, fresh) != 0) {
            (void)fat_free_chain(new_first);
            (void)fat_free_chain(fresh);
            return -1;
        }
        last = fresh;
        for (uint32_t s = 0; s < g_fs.sectors_per_cluster && remaining; ++s) {
            uint32_t take = remaining > 512u ? 512u : remaining;
            mem_zero(sector, sizeof(sector));
            mem_copy(sector, (const uint8_t *)data + offset, take);
            if (cluster_write(fresh, s, sector) != 0) {
                (void)fat_free_chain(new_first);
                return -1;
            }
            offset += take;
            remaining -= take;
        }
        if (++steps > g_fs.data_clusters) {
            (void)fat_free_chain(new_first);
            return -1;
        }
    }
    if (fat_flush() != 0 || ata_flush_cache() != 0) {
        if (new_first) (void)fat_free_chain(new_first);
        return -1;
    }
    /* Replace the directory record only after the new chain is complete. */
    if (sector_read(entry.short_lba, sector) != 0) {
        if (new_first) (void)fat_free_chain(new_first);
        return -1;
    }
    {
        uint8_t *raw = sector + entry.short_offset;
        wr16(raw + 20, (uint16_t)(new_first >> 16));
        wr16(raw + 26, (uint16_t)new_first);
        wr32(raw + 28, size);
    }
    /* Once the directory-sector write is attempted, keep the new chain on
     * any reported I/O error: the sector may have reached disk even if the
     * flush/status phase failed. Leaking clusters is safer than a dangling
     * directory reference. */
    if (sector_write(entry.short_lba, sector) != 0 || ata_flush_cache() != 0)
        return -1;
    if (old_first && fat_free_chain(old_first) != 0) return -1;
    (void)parent_cluster;
    return 0;
}

int ips_delete(const char *path)
{
    fat32_dirent_t entry;
    if (!g_fs.mounted || resolve_internal(path, &entry, NULL) != 0) return -1;
    if (entry.name[0] == '/' || name_equal(entry.name, ".") || name_equal(entry.name, "..")) return -1;
    if (entry.attr & FAT32_ATTR_DIRECTORY) {
        int empty;
        if (!cluster_valid(entry.first_cluster)) return -1;
        empty = directory_is_empty(entry.first_cluster);
        if (empty <= 0) return -1;
    }
    if (delete_entry_records(&entry) != 0) return -1;
    if (entry.first_cluster && fat_free_chain(entry.first_cluster) != 0) return -1;
    return 0;
}

int ips_list(const char *dir_path, char *out_buf, int max_len)
{
    fat32_dirent_t entry;
    fat32_list_context_t ctx;
    if (!out_buf || max_len <= 0 || !dir_path) return -1;
    if (resolve_internal(dir_path, &entry, NULL) != 0) return -1;
    /* Preserve the old API distinction used by chdir(): -2 means not a dir. */
    if (!(entry.attr & FAT32_ATTR_DIRECTORY) || !cluster_valid(entry.first_cluster)) return -2;
    out_buf[0] = 0;
    ctx.buffer = out_buf;
    ctx.capacity = max_len;
    ctx.position = 0;
    ctx.count = 0;
    if (dir_iterate(entry.first_cluster, list_callback, &ctx) < 0) {
        out_buf[0] = 0;
        return -1;
    }
    out_buf[ctx.position] = 0;
    return ctx.count;
}
