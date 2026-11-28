#include "../include/ipsfs.h"
#include "../include/ata.h"
#include <stddef.h>
#include <stdint.h>

#define IPSFS_OLD_SUPER_BLOCKS 6u
#define IPSFS_OLD_INODES       128u
#define IPSFS_OLD_DATA_START   (IPSFS_OLD_SUPER_BLOCKS + IPSFS_OLD_INODES)
#define IPSFS_ENTRIES_PER_BLOCK (BLOCK_SIZE / sizeof(ips_dirent_t))

static ips_super_t g_super;
static int g_mounted;

static void ips_memset(void *dst, uint8_t value, size_t count)
{
    uint8_t *p = (uint8_t *)dst;
    for (size_t i = 0; i < count; ++i) p[i] = value;
}

static void ips_memcpy(void *dst, const void *src, size_t count)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0; i < count; ++i) d[i] = s[i];
}

static size_t ips_strlen(const char *s)
{
    size_t n = 0;
    if (!s) return 0;
    while (s[n]) ++n;
    return n;
}

static int ips_streq(const char *a, const char *b)
{
    size_t i = 0;
    if (!a || !b) return 0;
    while (a[i] && b[i] && a[i] == b[i]) ++i;
    return a[i] == '\0' && b[i] == '\0';
}

static int ips_name_eq(const char *stored, const char *name)
{
    size_t i = 0;
    if (!stored || !name) return 0;
    while (i < IPSFS_NAME_MAX && stored[i] && name[i] && stored[i] == name[i]) ++i;
    return i < IPSFS_NAME_MAX && stored[i] == '\0' && name[i] == '\0';
}

static int ips_name_valid(const char *name)
{
    size_t len = ips_strlen(name);
    if (!len || len >= IPSFS_NAME_MAX || ips_streq(name, ".") || ips_streq(name, "..")) return 0;
    for (size_t i = 0; i < len; ++i) if (name[i] == '/') return 0;
    return 1;
}

static int ips_valid_inode_num(int n)
{
    return g_mounted && n > 0 && (uint32_t)n < g_super.total_inodes && (uint32_t)n < MAX_INODES;
}

static int ips_valid_data_block(uint32_t block)
{
    return block >= IPSFS_DATA_START && block < g_super.total_blocks &&
           block < IPSFS_BLOCK_BITMAP_BYTES * 8u;
}

static int ips_bitmap_get(const uint8_t *bitmap, uint32_t bit)
{
    return (bitmap[bit / 8u] & (uint8_t)(1u << (bit % 8u))) != 0;
}

static void ips_bitmap_set(uint8_t *bitmap, uint32_t bit)
{
    bitmap[bit / 8u] |= (uint8_t)(1u << (bit % 8u));
}

static void ips_bitmap_clear(uint8_t *bitmap, uint32_t bit)
{
    bitmap[bit / 8u] &= (uint8_t)~(1u << (bit % 8u));
}

static void ips_read_block(uint32_t block, void *buf)
{
    read_sector((unsigned int)(uintptr_t)buf, IPSFS_START_LBA + block, 1);
}

static void ips_write_block(uint32_t block, const void *buf)
{
    ata_write_sector(IPSFS_START_LBA + block, (uint8_t *)buf, 1);
}

static void ips_load_super(void)
{
    uint8_t sectors[IPSFS_SUPER_BLOCKS * BLOCK_SIZE];
    for (uint32_t i = 0; i < IPSFS_SUPER_BLOCKS; ++i)
        ips_read_block(i, sectors + i * BLOCK_SIZE);
    ips_memcpy(&g_super, sectors, sizeof(g_super));
}

static void ips_save_super(void)
{
    uint8_t sectors[IPSFS_SUPER_BLOCKS * BLOCK_SIZE];
    ips_memset(sectors, 0, sizeof(sectors));
    ips_memcpy(sectors, &g_super, sizeof(g_super));
    for (uint32_t i = 0; i < IPSFS_SUPER_BLOCKS; ++i)
        ips_write_block(i, sectors + i * BLOCK_SIZE);
}

static void ips_read_inode(uint32_t num, ips_inode_t *out)
{
    uint8_t sector[BLOCK_SIZE];
    if (!out || num >= MAX_INODES) return;
    ips_read_block(IPSFS_INODE_START + num, sector);
    ips_memcpy(out, sector, sizeof(*out));
}

static void ips_write_inode(uint32_t num, const ips_inode_t *inode)
{
    uint8_t sector[BLOCK_SIZE];
    if (!inode || num >= MAX_INODES) return;
    ips_memset(sector, 0, sizeof(sector));
    ips_memcpy(sector, inode, sizeof(*inode));
    ips_write_block(IPSFS_INODE_START + num, sector);
}

static int ips_alloc_inode(void)
{
    for (uint32_t i = 2; i < g_super.total_inodes && i < MAX_INODES; ++i) {
        if (!ips_bitmap_get(g_super.inode_bitmap, i)) {
            ips_bitmap_set(g_super.inode_bitmap, i);
            return (int)i;
        }
    }
    return -1;
}

static int ips_alloc_block(void)
{
    for (uint32_t i = IPSFS_DATA_START; i < g_super.total_blocks; ++i) {
        if (!ips_bitmap_get(g_super.block_bitmap, i)) {
            ips_bitmap_set(g_super.block_bitmap, i);
            return (int)i;
        }
    }
    return -1;
}

static void ips_free_block(uint32_t block)
{
    if (ips_valid_data_block(block)) ips_bitmap_clear(g_super.block_bitmap, block);
}

static void ips_free_inode(uint32_t inode_num)
{
    if (inode_num > 1 && inode_num < g_super.total_inodes && inode_num < MAX_INODES)
        ips_bitmap_clear(g_super.inode_bitmap, inode_num);
}

static uint32_t ips_inode_blocks_used(const ips_inode_t *inode)
{
    if (inode->type == TYPE_DIR) return inode->size / BLOCK_SIZE;
    return (inode->size + BLOCK_SIZE - 1u) / BLOCK_SIZE;
}

/* Logical file block -> physical IPSFS block. Zero means unmapped. */
static uint32_t ips_inode_get_block(const ips_inode_t *inode, uint32_t logical)
{
    uint32_t table[INDIRECT_BLOCKS];
    if (logical < DIRECT_BLOCKS) return inode->blocks[logical];
    logical -= DIRECT_BLOCKS;
    if (logical < INDIRECT_BLOCKS) {
        if (!inode->indirect || !ips_valid_data_block(inode->indirect)) return 0;
        ips_read_block(inode->indirect, table);
        return table[logical];
    }
    logical -= INDIRECT_BLOCKS;
    if (logical >= DOUBLE_INDIRECT_BLOCKS || !inode->double_indirect ||
        !ips_valid_data_block(inode->double_indirect)) return 0;
    ips_read_block(inode->double_indirect, table);
    {
        uint32_t outer = logical / INDIRECT_BLOCKS;
        uint32_t inner = logical % INDIRECT_BLOCKS;
        uint32_t second = table[outer];
        if (!second || !ips_valid_data_block(second)) return 0;
        ips_read_block(second, table);
        return table[inner];
    }
}

/* Store one mapping, allocating pointer blocks as necessary. */
static int ips_inode_set_block(ips_inode_t *inode, uint32_t logical, uint32_t physical)
{
    uint32_t table[INDIRECT_BLOCKS];
    if (!ips_valid_data_block(physical)) return -1;
    if (logical < DIRECT_BLOCKS) {
        inode->blocks[logical] = physical;
        return 0;
    }
    logical -= DIRECT_BLOCKS;
    if (logical < INDIRECT_BLOCKS) {
        if (!inode->indirect) {
            int b = ips_alloc_block();
            if (b < 0) return -1;
            inode->indirect = (uint32_t)b;
            ips_memset(table, 0, sizeof(table));
            ips_write_block(inode->indirect, table);
        }
        if (!ips_valid_data_block(inode->indirect)) return -1;
        ips_read_block(inode->indirect, table);
        table[logical] = physical;
        ips_write_block(inode->indirect, table);
        return 0;
    }
    logical -= INDIRECT_BLOCKS;
    if (logical >= DOUBLE_INDIRECT_BLOCKS) return -1;
    if (!inode->double_indirect) {
        int b = ips_alloc_block();
        if (b < 0) return -1;
        inode->double_indirect = (uint32_t)b;
        ips_memset(table, 0, sizeof(table));
        ips_write_block(inode->double_indirect, table);
    }
    if (!ips_valid_data_block(inode->double_indirect)) return -1;
    ips_read_block(inode->double_indirect, table);
    {
        uint32_t outer = logical / INDIRECT_BLOCKS;
        uint32_t inner = logical % INDIRECT_BLOCKS;
        uint32_t second = table[outer];
        if (!second) {
            int b = ips_alloc_block();
            if (b < 0) return -1;
            second = (uint32_t)b;
            ips_memset(table, 0, sizeof(table));
            ips_write_block(second, table);
            ips_read_block(inode->double_indirect, table);
            table[outer] = second;
            ips_write_block(inode->double_indirect, table);
        }
        if (!ips_valid_data_block(second)) return -1;
        ips_read_block(second, table);
        table[inner] = physical;
        ips_write_block(second, table);
    }
    return 0;
}

static void ips_inode_free_storage(const ips_inode_t *inode)
{
    uint32_t used = ips_inode_blocks_used(inode);
    uint32_t table[INDIRECT_BLOCKS];
    for (uint32_t i = 0; i < used; ++i) {
        uint32_t b = ips_inode_get_block(inode, i);
        if (b) ips_free_block(b);
    }
    if (inode->indirect) ips_free_block(inode->indirect);
    if (inode->double_indirect && ips_valid_data_block(inode->double_indirect)) {
        ips_read_block(inode->double_indirect, table);
        for (uint32_t i = 0; i < INDIRECT_BLOCKS; ++i) {
            if (table[i] && ips_valid_data_block(table[i])) ips_free_block(table[i]);
        }
        ips_free_block(inode->double_indirect);
    }
}

static int ips_find_in_dir(uint32_t dir_inode, const char *name)
{
    ips_inode_t dir;
    uint8_t sector[BLOCK_SIZE];
    ips_dirent_t *entries = (ips_dirent_t *)sector;
    if (!ips_valid_inode_num((int)dir_inode) || !name) return -1;
    ips_read_inode(dir_inode, &dir);
    if (dir.type != TYPE_DIR) return -1;
    for (uint32_t b = 0; b < ips_inode_blocks_used(&dir); ++b) {
        uint32_t block = ips_inode_get_block(&dir, b);
        if (!block || !ips_valid_data_block(block)) continue;
        ips_read_block(block, sector);
        for (uint32_t i = 0; i < IPSFS_ENTRIES_PER_BLOCK; ++i) {
            if (!entries[i].inode || entries[i].inode >= g_super.total_inodes ||
                entries[i].inode >= MAX_INODES) continue;
            if (ips_name_eq(entries[i].name, name)) return (int)entries[i].inode;
        }
    }
    return -1;
}

static int ips_add_to_dir(uint32_t dir_inode, const char *name, uint32_t target_inode)
{
    ips_inode_t dir;
    uint8_t sector[BLOCK_SIZE];
    ips_dirent_t *entries = (ips_dirent_t *)sector;
    uint32_t blocks_used;
    if (!ips_valid_inode_num((int)dir_inode) || !ips_valid_inode_num((int)target_inode) ||
        !ips_name_valid(name)) return -1;
    ips_read_inode(dir_inode, &dir);
    if (dir.type != TYPE_DIR || ips_find_in_dir(dir_inode, name) >= 0) return -1;
    blocks_used = ips_inode_blocks_used(&dir);
    for (uint32_t b = 0; b <= blocks_used; ++b) {
        uint32_t block = (b < blocks_used) ? ips_inode_get_block(&dir, b) : 0;
        if (!block) {
            int allocated = ips_alloc_block();
            if (allocated < 0) return -1;
            block = (uint32_t)allocated;
            ips_memset(sector, 0, sizeof(sector));
            ips_write_block(block, sector);
            if (ips_inode_set_block(&dir, b, block) != 0) {
                ips_free_block(block);
                return -1;
            }
            dir.size += BLOCK_SIZE;
            ips_write_inode(dir_inode, &dir);
            ips_save_super();
            ++blocks_used;
        }
        if (!ips_valid_data_block(block)) return -1;
        ips_read_block(block, sector);
        for (uint32_t i = 0; i < IPSFS_ENTRIES_PER_BLOCK; ++i) {
            if (entries[i].inode == 0) {
                size_t len = ips_strlen(name);
                entries[i].inode = target_inode;
                ips_memset(entries[i].name, 0, sizeof(entries[i].name));
                ips_memcpy(entries[i].name, name, len);
                ips_write_block(block, sector);
                return 0;
            }
        }
    }
    return -1;
}

static int ips_split_parent(const char *path, char *parent_path, char *name)
{
    size_t len, slash = 0, name_len;
    if (!path || path[0] != '/') return -1;
    len = ips_strlen(path);
    if (len < 2 || len > IPSFS_PATH_MAX || path[len - 1] == '/') return -1;
    for (size_t i = 0; i < len; ++i) if (path[i] == '/') slash = i;
    name_len = len - slash - 1;
    if (!name_len || name_len >= IPSFS_NAME_MAX) return -1;
    if (slash == 0) { parent_path[0] = '/'; parent_path[1] = '\0'; }
    else { ips_memcpy(parent_path, path, slash); parent_path[slash] = '\0'; }
    ips_memcpy(name, path + slash + 1, name_len);
    name[name_len] = '\0';
    return ips_name_valid(name) ? 0 : -1;
}

int ips_resolve_path(const char *path)
{
    uint32_t current;
    size_t i = 0;
    if (!g_mounted || !path || path[0] != '/') return -1;
    current = g_super.root_inode;
    while (path[i] == '/') ++i;
    if (!path[i]) return (int)current;
    while (path[i]) {
        char name[IPSFS_NAME_MAX];
        size_t len = 0;
        int next;
        while (path[i] && path[i] != '/') {
            if (len >= sizeof(name) - 1u) return -1;
            name[len++] = path[i++];
        }
        name[len] = '\0';
        if (!len) return -1;
        next = ips_find_in_dir(current, name);
        if (next < 0) return -1;
        current = (uint32_t)next;
        while (path[i] == '/') ++i;
    }
    return (int)current;
}

static int ips_create_node(const char *path, uint8_t type)
{
    char parent_path[IPSFS_PATH_MAX + 1], name[IPSFS_NAME_MAX];
    ips_inode_t parent, node;
    int parent_num, new_num;
    if (!g_mounted || ips_split_parent(path, parent_path, name) != 0) return -1;
    if (ips_resolve_path(path) >= 0) return -1;
    parent_num = ips_resolve_path(parent_path);
    if (parent_num < 0) return -1;
    ips_read_inode((uint32_t)parent_num, &parent);
    if (parent.type != TYPE_DIR) return -1;
    new_num = ips_alloc_inode();
    if (new_num < 0) return -1;
    ips_save_super();
    ips_memset(&node, 0, sizeof(node));
    node.type = type;
    ips_write_inode((uint32_t)new_num, &node);
    if (ips_add_to_dir((uint32_t)parent_num, name, (uint32_t)new_num) != 0) {
        ips_free_inode((uint32_t)new_num);
        ips_memset(&node, 0, sizeof(node));
        ips_write_inode((uint32_t)new_num, &node);
        ips_save_super();
        return -1;
    }
    return 0;
}

int ips_format(void)
{
    ips_inode_t root;
    ips_memset(&g_super, 0, sizeof(g_super));
    g_super.magic = IPSFS_MAGIC;
    g_super.total_inodes = MAX_INODES;
    g_super.total_blocks = IPSFS_TOTAL_BLOCKS;
    g_super.root_inode = 1;
    ips_bitmap_set(g_super.inode_bitmap, 0);
    ips_bitmap_set(g_super.inode_bitmap, 1);
    for (uint32_t i = 0; i < IPSFS_DATA_START; ++i) ips_bitmap_set(g_super.block_bitmap, i);
    g_mounted = 1;
    ips_save_super();
    ips_memset(&root, 0, sizeof(root));
    root.type = TYPE_DIR;
    ips_write_inode(1, &root);
    return 0;
}

void ips_init(void)
{
    ips_load_super();
    if (g_super.magic == IPSFS_MAGIC && g_super.total_inodes == MAX_INODES &&
        g_super.total_blocks == IPSFS_TOTAL_BLOCKS && g_super.root_inode == 1) {
        g_mounted = 1;
        return;
    }
    /* Never silently destroy an older or unknown filesystem. Host tool performs migration. */
    if (g_super.magic == IPSFS_LEGACY_MAGIC) {
        g_mounted = 0;
        return;
    }
    {
        int blank = 1;
        const uint8_t *bytes = (const uint8_t *)&g_super;
        for (size_t i = 0; i < sizeof(g_super); ++i) if (bytes[i]) { blank = 0; break; }
        if (blank) (void)ips_format();
        else g_mounted = 0;
    }
}

int ips_fs_ready(void) { return g_mounted; }
int ips_mkdir(const char *path) { return ips_create_node(path, TYPE_DIR); }
int ips_create_file(const char *path) { return ips_create_node(path, TYPE_FILE); }

int ips_write_file(const char *path, const void *data, uint32_t size)
{
    int inode_num = ips_resolve_path(path);
    ips_inode_t old_inode, new_inode;
    const uint8_t *bytes = (const uint8_t *)data;
    uint32_t needed, written = 0;
    if (inode_num < 0 || size > IPSFS_MAX_FILE_SIZE || (size && !data)) return -1;
    ips_read_inode((uint32_t)inode_num, &old_inode);
    if (old_inode.type != TYPE_FILE) return -1;
    new_inode = old_inode;
    ips_memset(new_inode.blocks, 0, sizeof(new_inode.blocks));
    new_inode.indirect = 0;
    new_inode.double_indirect = 0;
    needed = (size + BLOCK_SIZE - 1u) / BLOCK_SIZE;
    /* Set the temporary span first so rollback can release partially allocated blocks. */
    new_inode.size = needed * BLOCK_SIZE;
    for (uint32_t i = 0; i < needed; ++i) {
        int b = ips_alloc_block();
        uint8_t sector[BLOCK_SIZE];
        uint32_t chunk = size - written;
        if (b < 0 || ips_inode_set_block(&new_inode, i, (uint32_t)b) != 0) {
            if (b >= 0) ips_free_block((uint32_t)b);
            ips_inode_free_storage(&new_inode);
            ips_save_super();
            return -1;
        }
        if (chunk > BLOCK_SIZE) chunk = BLOCK_SIZE;
        ips_memset(sector, 0, sizeof(sector));
        ips_memcpy(sector, bytes + written, chunk);
        ips_write_block((uint32_t)b, sector);
        written += chunk;
    }
    new_inode.size = size;
    ips_write_inode((uint32_t)inode_num, &new_inode);
    ips_inode_free_storage(&old_inode);
    ips_save_super();
    return (int)written;
}

int ips_read_file(const char *path, void *buf, uint32_t max_size, uint32_t *out_size)
{
    int inode_num = ips_resolve_path(path);
    ips_inode_t inode;
    uint32_t to_read, read_bytes = 0;
    uint8_t *out = (uint8_t *)buf;
    if (out_size) *out_size = 0;
    if (inode_num < 0 || (max_size && !buf)) return -1;
    ips_read_inode((uint32_t)inode_num, &inode);
    if (inode.type != TYPE_FILE || inode.size > IPSFS_MAX_FILE_SIZE) return -1;
    to_read = inode.size < max_size ? inode.size : max_size;
    while (read_bytes < to_read) {
        uint32_t logical = read_bytes / BLOCK_SIZE;
        uint32_t offset = read_bytes % BLOCK_SIZE;
        uint32_t physical = ips_inode_get_block(&inode, logical);
        uint32_t chunk = BLOCK_SIZE - offset;
        uint8_t sector[BLOCK_SIZE];
        if (chunk > to_read - read_bytes) chunk = to_read - read_bytes;
        if (!physical || !ips_valid_data_block(physical)) return -1;
        ips_read_block(physical, sector);
        ips_memcpy(out + read_bytes, sector + offset, chunk);
        read_bytes += chunk;
    }
    if (out_size) *out_size = read_bytes;
    return 0;
}

static int ips_directory_is_empty(const ips_inode_t *dir)
{
    uint8_t sector[BLOCK_SIZE];
    ips_dirent_t *entries = (ips_dirent_t *)sector;
    for (uint32_t b = 0; b < ips_inode_blocks_used(dir); ++b) {
        uint32_t block = ips_inode_get_block(dir, b);
        if (!block || !ips_valid_data_block(block)) return 0;
        ips_read_block(block, sector);
        for (uint32_t i = 0; i < IPSFS_ENTRIES_PER_BLOCK; ++i)
            if (entries[i].inode) return 0;
    }
    return 1;
}

int ips_delete(const char *path)
{
    char parent_path[IPSFS_PATH_MAX + 1], name[IPSFS_NAME_MAX];
    int inode_num = ips_resolve_path(path);
    int parent_num, found = 0;
    ips_inode_t inode, parent;
    uint8_t sector[BLOCK_SIZE];
    ips_dirent_t *entries = (ips_dirent_t *)sector;
    if (inode_num <= 1 || !ips_valid_inode_num(inode_num)) return -1;
    if (ips_split_parent(path, parent_path, name) != 0) return -1;
    parent_num = ips_resolve_path(parent_path);
    if (parent_num < 0) return -1;
    ips_read_inode((uint32_t)inode_num, &inode);
    if (inode.type != TYPE_FILE && inode.type != TYPE_DIR) return -1;
    if (inode.type == TYPE_DIR && !ips_directory_is_empty(&inode)) return -1;
    ips_read_inode((uint32_t)parent_num, &parent);
    for (uint32_t b = 0; b < ips_inode_blocks_used(&parent) && !found; ++b) {
        uint32_t block = ips_inode_get_block(&parent, b);
        if (!block || !ips_valid_data_block(block)) return -1;
        ips_read_block(block, sector);
        for (uint32_t i = 0; i < IPSFS_ENTRIES_PER_BLOCK; ++i) {
            if (entries[i].inode == (uint32_t)inode_num && ips_name_eq(entries[i].name, name)) {
                entries[i].inode = 0;
                ips_memset(entries[i].name, 0, sizeof(entries[i].name));
                ips_write_block(block, sector);
                found = 1;
                break;
            }
        }
    }
    if (!found) return -1;
    ips_inode_free_storage(&inode);
    ips_free_inode((uint32_t)inode_num);
    ips_memset(&inode, 0, sizeof(inode));
    ips_write_inode((uint32_t)inode_num, &inode);
    ips_save_super();
    return 0;
}

int ips_list(const char *dir_path, char *out_buf, int max_len)
{
    int inode_num;
    ips_inode_t dir;
    uint8_t sector[BLOCK_SIZE];
    ips_dirent_t *entries = (ips_dirent_t *)sector;
    int pos = 0, count = 0;
    if (!out_buf || max_len <= 0 || !dir_path) return -1;
    out_buf[0] = '\0';
    inode_num = ips_resolve_path(dir_path);
    if (!ips_valid_inode_num(inode_num)) return -1;
    ips_read_inode((uint32_t)inode_num, &dir);
    if (dir.type != TYPE_DIR) return -2;
    for (uint32_t b = 0; b < ips_inode_blocks_used(&dir); ++b) {
        uint32_t block = ips_inode_get_block(&dir, b);
        if (!block || !ips_valid_data_block(block)) return -1;
        ips_read_block(block, sector);
        for (uint32_t i = 0; i < IPSFS_ENTRIES_PER_BLOCK; ++i) {
            size_t len = 0;
            if (!entries[i].inode || !ips_valid_inode_num((int)entries[i].inode)) continue;
            while (len < IPSFS_NAME_MAX && entries[i].name[len]) ++len;
            if (!len || len == IPSFS_NAME_MAX) continue;
            if (pos + (int)len + 2 > max_len) { out_buf[0] = '\0'; return -1; }
            ips_memcpy(out_buf + pos, entries[i].name, len);
            pos += (int)len;
            out_buf[pos++] = '\n';
            ++count;
        }
    }
    out_buf[pos] = '\0';
    return count;
}

int ips_stat_path(const char *path, uint8_t *type, uint32_t *size)
{
    ips_inode_t inode;
    int inode_num = ips_resolve_path(path);
    if (inode_num < 0) return -1;
    ips_read_inode((uint32_t)inode_num, &inode);
    if (inode.type != TYPE_FILE && inode.type != TYPE_DIR) return -1;
    if (type) *type = inode.type;
    if (size) *size = inode.size;
    return 0;
}
