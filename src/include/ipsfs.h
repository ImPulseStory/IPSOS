#ifndef IPSFS_H
#define IPSFS_H

#include <stdint.h>

/* Compatibility API: implementation and on-disk format are standard FAT32. */
#define IPSFS_START_LBA          2048u
#define BLOCK_SIZE               512u
#define IPSFS_PATH_MAX           255u
#define IPSFS_LIST_BUFFER_SIZE   8192u
/* Compatibility limits used by existing apps/stdio, not on-disk FAT limits. */
#define IPSFS_NAME_MAX           256u
#define DIRECT_BLOCKS            110u
#define IPSFS_MAX_FILE_SIZE      ((110u + 128u + 128u * 128u) * BLOCK_SIZE)
#define TYPE_FREE 0u
#define TYPE_FILE 1u
#define TYPE_DIR  2u

void ips_init(void);
int ips_fs_ready(void);
/* Kernel-side formatting is intentionally disabled; use fat32_sync.py. */
int ips_format(void);
int ips_resolve_path(const char *path);
int ips_stat_path(const char *path, uint8_t *type, uint32_t *size);
int ips_mkdir(const char *path);
int ips_create_file(const char *path);
int ips_write_file(const char *path, const void *data, uint32_t size);
int ips_read_file(const char *path, void *buf, uint32_t max_size, uint32_t *out_size);
int ips_delete(const char *path);
int ips_list(const char *dir_path, char *out_buf, int max_len);

#endif
