#include "make.h"
#include "../../include/ipsfs.h"
#include "../../include/ata.h"
#include "../../include/stdio.h"
#include "../../include/stdlib.h"
#include "../../include/string.h"
#include "../../tcc/tcc_port.h"
#include "../terminal/terminal.h"
#include <stdint.h>

#define PROJECT_ROOT       "/src/IPSOS"
#define BUILD_DIR          PROJECT_ROOT "/build"
#define OBJECT_DIR         BUILD_DIR "/obj"
#define BUILDFILE_PATH     PROJECT_ROOT "/Buildfile"
#define KERNEL_ELF_PATH    BUILD_DIR "/kernel.new.elf"
#define KERNEL_BIN_PATH    BUILD_DIR "/kernel.new.bin"
#define MAX_BUILD_ITEMS    96
#define MAX_BUILD_HEADERS  160
#define MAX_PATH_LEN       256
#define KERNEL_BASE_LBA    1u
#define KERNEL_SECTORS     1144u
#define KERNEL_MAX_BYTES   (KERNEL_SECTORS * 512u)
#define BUILD_HASH_PATH     BUILD_DIR "/build.hash"

typedef struct {
    char kind[4];
    char source[MAX_PATH_LEN];
    char object[MAX_PATH_LEN];
} build_item_t;

static build_item_t build_items[MAX_BUILD_ITEMS];
static const char *object_paths[MAX_BUILD_ITEMS];
static char build_headers[MAX_BUILD_HEADERS][MAX_PATH_LEN];
static unsigned build_count;
static unsigned build_header_count;

static void make_print(const char *s) { if (s) term_print(s); }
static int path_exists(const char *path);
static int make_read_buildfile(void);

/* FNV-1a detects stale build outputs; it is not a security checksum. */
static uint32_t make_hash_bytes(uint32_t hash, const void *data, size_t size)
{
    const uint8_t *p = (const uint8_t *)data;
    for (size_t i = 0; i < size; ++i) {
        hash ^= p[i];
        hash *= 16777619u;
    }
    return hash;
}

static int make_source_hash(uint32_t *result)
{
    FILE *f;
    uint8_t buffer[1024];
    size_t n;
    uint32_t hash = 2166136261u;

    if (!result || make_read_buildfile() != 0) return -1;
    f = fopen(BUILDFILE_PATH, "rb");
    if (!f) return -1;
    while ((n = fread(buffer, 1, sizeof(buffer), f)) != 0)
        hash = make_hash_bytes(hash, buffer, n);
    if (ferror(f)) { fclose(f); return -1; }
    fclose(f);

    for (unsigned i = 0; i < build_count; ++i) {
        hash = make_hash_bytes(hash, build_items[i].kind, strlen(build_items[i].kind));
        hash = make_hash_bytes(hash, build_items[i].source, strlen(build_items[i].source));
        f = fopen(build_items[i].source, "rb");
        if (!f) return -1;
        while ((n = fread(buffer, 1, sizeof(buffer), f)) != 0)
            hash = make_hash_bytes(hash, buffer, n);
        if (ferror(f)) { fclose(f); return -1; }
        fclose(f);
    }
    for (unsigned i = 0; i < build_header_count; ++i) {
        hash = make_hash_bytes(hash, build_headers[i], strlen(build_headers[i]));
        f = fopen(build_headers[i], "rb");
        if (!f) return -1;
        while ((n = fread(buffer, 1, sizeof(buffer), f)) != 0)
            hash = make_hash_bytes(hash, buffer, n);
        if (ferror(f)) { fclose(f); return -1; }
        fclose(f);
    }
    *result = hash;
    return 0;
}

static int make_write_build_hash(uint32_t hash)
{
    FILE *f = fopen(BUILD_HASH_PATH, "wb");
    int ok;
    if (!f) return -1;
    ok = fwrite(&hash, sizeof(hash), 1, f) == 1 && fflush(f) == 0;
    fclose(f);
    return ok ? 0 : -1;
}

static int make_build_is_current(void)
{
    FILE *f;
    uint32_t stored, current;
    int valid;
    if (make_source_hash(&current) != 0) return 0;
    f = fopen(BUILD_HASH_PATH, "rb");
    if (!f) return 0;
    valid = fread(&stored, sizeof(stored), 1, f) == 1;
    fclose(f);
    return valid && stored == current && path_exists(KERNEL_BIN_PATH);
}

static int path_exists(const char *path)
{
    uint8_t type;
    return ips_stat_path(path, &type, NULL) == 0;
}

static int ensure_dir(const char *path)
{
    if (path_exists(path)) return 0;
    return ips_mkdir(path);
}

static void make_clean_outputs(void)
{
    char path[MAX_PATH_LEN];
    /* Delete all known object slots, including leftovers from an older Buildfile. */
    for (unsigned i = 0; i < MAX_BUILD_ITEMS; ++i) {
        if (snprintf(path, sizeof(path), OBJECT_DIR "/%02u.o", i) >= 0 && path_exists(path))
            (void)ips_delete(path);
    }
    if (path_exists(KERNEL_ELF_PATH)) (void)ips_delete(KERNEL_ELF_PATH);
    if (path_exists(KERNEL_BIN_PATH)) (void)ips_delete(KERNEL_BIN_PATH);
    if (path_exists(BUILD_DIR "/kernel.elf")) (void)ips_delete(BUILD_DIR "/kernel.elf");
    if (path_exists(BUILD_DIR "/kernel.bin")) (void)ips_delete(BUILD_DIR "/kernel.bin");
    if (path_exists(BUILD_HASH_PATH)) (void)ips_delete(BUILD_HASH_PATH);
}

static int make_read_buildfile(void)
{
    FILE *f;
    char line[512];
    build_count=0;
    build_header_count=0;
    f=fopen(BUILDFILE_PATH,"rb");
    if (!f) { make_print("make: cannot open /src/IPSOS/Buildfile\n"); return -1; }
    while (fgets(line,sizeof(line),f)) {
        char *p=line, *kind, *source, *comment;
        while (*p==' ' || *p=='\t') ++p;
        if (!*p || *p=='#' || *p=='\n' || *p=='\r') continue;
        comment=strchr(p,'#'); if(comment)*comment='\0';
        kind=strtok(p," \t\r\n");
        source=strtok(NULL," \t\r\n");
        if (!kind || !source) continue;
        if (strcmp(kind,"H")==0) {
            if (source[0]=='/' || strcmp(source,"..")==0 || strstr(source,"../") || strstr(source,"/..")) {
                make_print("make: header path escapes project root\n"); fclose(f); return -1;
            }
            if (build_header_count>=MAX_BUILD_HEADERS || strlen(source)+1u>=MAX_PATH_LEN) {
                make_print("make: too many or invalid header entries\n"); fclose(f); return -1;
            }
            strcpy(build_headers[build_header_count], PROJECT_ROOT "/");
            strcat(build_headers[build_header_count], source);
            ++build_header_count;
            continue;
        }
        if (strcmp(kind,"CC")!=0 && strcmp(kind,"AS")!=0) {
            make_print("make: Buildfile accepts CC, AS and H entries\n"); fclose(f); return -1;
        }
        if (source[0]=='/' || strcmp(source,"..")==0 || strstr(source,"../") || strstr(source,"/..")) {
            make_print("make: Buildfile path escapes project root\n"); fclose(f); return -1;
        }
        if (build_count>=MAX_BUILD_ITEMS) {
            make_print("make: too many build entries\n"); fclose(f); return -1;
        }
        if (strlen(source)+1u>=MAX_PATH_LEN) { fclose(f); return -1; }
        strcpy(build_items[build_count].kind,kind);
        strcpy(build_items[build_count].source,PROJECT_ROOT "/");
        strcat(build_items[build_count].source,source);
        if (snprintf(build_items[build_count].object,MAX_PATH_LEN,
                     OBJECT_DIR "/%02u.o",build_count)<0) { fclose(f); return -1; }
        object_paths[build_count]=build_items[build_count].object;
        ++build_count;
    }
    fclose(f);
    return build_count && build_header_count ? 0 : -1;
}

static int make_prepare_dirs(void)
{
    if (ensure_dir(BUILD_DIR)!=0 && !path_exists(BUILD_DIR)) return -1;
    if (ensure_dir(OBJECT_DIR)!=0 && !path_exists(OBJECT_DIR)) return -1;
    return 0;
}

static int make_all(void)
{
    if (make_read_buildfile()!=0 || make_prepare_dirs()!=0) return -1;
    make_clean_outputs();
    make_print("IPSOS Make 0.1: compiling project\n");
    for (unsigned i=0;i<build_count;++i) {
        term_print(build_items[i].kind);
        term_print(" ");
        term_print(build_items[i].source);
        term_print("\n");
        if (strcmp(build_items[i].kind,"CC")==0) {
            if (ips_tcc_compile_object(build_items[i].source,build_items[i].object)!=0) {
                make_print("make: C compilation failed\n"); return -1;
            }
        } else {
            if (ips_tcc_compile_object(build_items[i].source,build_items[i].object)!=0) {
                make_print("make: assembly failed\n"); return -1;
            }
        }
    }
    make_print("LD build/kernel.new.elf\n");
    if (ips_tcc_link_kernel(object_paths,(int)build_count,KERNEL_ELF_PATH)!=0) {
        make_print("make: internal linker failed\n"); return -1;
    }
    make_print("OBJCOPY build/kernel.new.bin\n");
    if (ips_tcc_elf_to_flat(KERNEL_ELF_PATH,KERNEL_BIN_PATH)!=0) {
        make_print("make: ELF validation / flat image conversion failed\n"); return -1;
    }
    {
        FILE *f=fopen(KERNEL_BIN_PATH,"rb");
        long n;
        if (!f) return -1;
        fseek(f,0,SEEK_END); n=ftell(f); fclose(f);
        if (n<=0 || n>(long)KERNEL_MAX_BYTES) {
            make_print("make: kernel image exceeds the BIOS loader's 572 KiB limit\n");
            return -1;
        }
        uint32_t source_hash;
        if (make_source_hash(&source_hash) != 0 || make_write_build_hash(source_hash) != 0) {
            make_print("make: could not store source build hash\n");
            return -1;
        }
        term_print("Build successful: "); term_print_int((int)n); make_print(" bytes\n");
    }
    return 0;
}

static int make_install(void)
{
    FILE *f;
    uint8_t *image, *previous, verify[512];
    long size;
    unsigned sectors;
    int ok=1, rollback_ok=1;

    if (!make_build_is_current()) {
        make_print("make install: build is missing or stale; running make all\n");
        if (make_all()!=0) return -1;
    } else {
        make_print("make install: using current verified build\n");
    }
    f=fopen(KERNEL_BIN_PATH,"rb");
    if (!f) return -1;
    if (fseek(f,0,SEEK_END)!=0) { fclose(f); return -1; }
    size=ftell(f);
    if (size<=0 || size>(long)KERNEL_MAX_BYTES || fseek(f,0,SEEK_SET)!=0) { fclose(f); return -1; }

    image=(uint8_t *)malloc(KERNEL_MAX_BYTES);
    previous=(uint8_t *)malloc(KERNEL_MAX_BYTES);
    if (!image || !previous) {
        if (image) free(image);
        if (previous) free(previous);
        fclose(f);
        make_print("make install: not enough RAM for verified replacement\n");
        return -1;
    }
    memset(image,0,KERNEL_MAX_BYTES);
    memset(previous,0,KERNEL_MAX_BYTES);
    if (fread(image,1,(size_t)size,f)!=(size_t)size) {
        fclose(f); free(image); free(previous); return -1;
    }
    fclose(f);

    if (!ata_init()) {
        make_print("INSTALL: ATA disk not available\n");
        free(image); free(previous); return -1;
    }

    /* Keep the active kernel in RAM until the replacement passes read-back. */
    make_print("INSTALL: snapshotting current kernel slot\n");
    sectors=KERNEL_SECTORS;
    for (unsigned i=0;i<sectors;++i) {
        if (read_sector((unsigned int)(uintptr_t)(previous+i*512u),KERNEL_BASE_LBA+i,1)!=0) {
            make_print("INSTALL: could not snapshot active kernel; disk unchanged\n");
            free(image); free(previous); return -1;
        }
    }

    make_print("INSTALL: writing new kernel slot\n");
    for (unsigned i=0;i<sectors;++i) {
        if (ata_write_sector(KERNEL_BASE_LBA+i,image+i*512u,1)!=0) { ok=0; break; }
    }
    if (ok && ata_flush_cache()!=0) ok=0;

    for (unsigned i=0;ok && i<sectors;++i) {
        if (read_sector((unsigned int)(uintptr_t)verify,KERNEL_BASE_LBA+i,1)!=0 ||
            memcmp(verify,image+i*512u,512u)!=0) { ok=0; break; }
    }

    if (!ok) {
        make_print("INSTALL FAILED: restoring previous kernel from RAM\n");
        for (unsigned i=0;i<sectors;++i)
            if (ata_write_sector(KERNEL_BASE_LBA+i,previous+i*512u,1)!=0) rollback_ok=0;
        if (ata_flush_cache()!=0) rollback_ok=0;
        for (unsigned i=0;i<sectors;++i) {
            if (read_sector((unsigned int)(uintptr_t)verify,KERNEL_BASE_LBA+i,1)!=0 ||
                memcmp(verify,previous+i*512u,512u)!=0) { rollback_ok=0; break; }
        }
        free(image); free(previous);
        if (rollback_ok)
            make_print("ROLLBACK OK: previous kernel restored; do not install again until disk issue is fixed\n");
        else
            make_print("ROLLBACK FAILED: kernel slot may be damaged; do not reboot\n");
        return -1;
    }

    free(image);
    free(previous);
    make_print("INSTALL OK: new kernel verified on disk\n");
    make_print("Cleaning temporary objects and stale kernel outputs\n");
    make_clean_outputs();
    make_print("Reboot to start the newly installed kernel\n");
    return 0;
}

int ips_make_command(const char *arguments)
{
    char action[32];
    size_t n=0;
    if (!arguments) arguments="";
    while (*arguments==' ' || *arguments=='\t') ++arguments;
    while (arguments[n] && arguments[n]!=' ' && arguments[n]!='\t' && arguments[n]!='\r' && arguments[n]!='\n' && n+1<sizeof(action)) {
        action[n]=arguments[n]; ++n;
    }
    action[n]='\0';
    if (!n || strcmp(action,"all")==0) return make_all();
    if (strcmp(action,"clean")==0) {
        if (make_read_buildfile()!=0) return -1;
        make_clean_outputs();
        make_print("Clean complete (source tree preserved)\n");
        return 0;
    }
    if (strcmp(action,"install")==0) return make_install();
    make_print("Usage: make [clean|all|install]\n");
    return -1;
}
