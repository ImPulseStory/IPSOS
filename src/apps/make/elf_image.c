#include "../../include/stdio.h"
#include "../../include/stdlib.h"
#include "../../include/string.h"
#include "../../include/stdint.h"
#include "../../tcc/tcc_port.h"

#define IPS_ELF_BASE       0x00010000u
#define IPS_STUB_RESERVE   0x100u
#define IPS_KERNEL_LIMIT   (572u * 1024u)
#define IPS_KERNEL_RAM_END 0x04000000u
#define PT_LOAD            1u
#define ET_EXEC            2u
#define EM_386             3u
#define ELFCLASS32         1u
#define ELFDATA2LSB        1u
#define EI_NIDENT          16u

typedef struct __attribute__((packed)) {
    uint8_t ident[EI_NIDENT];
    uint16_t type, machine;
    uint32_t version, entry, phoff, shoff, flags;
    uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
} ips_elf32_ehdr_t;

typedef struct __attribute__((packed)) {
    uint32_t type, offset, vaddr, paddr, filesz, memsz, flags, align;
} ips_elf32_phdr_t;

static void put32(uint8_t *p, uint32_t v)
{
    p[0]=(uint8_t)v; p[1]=(uint8_t)(v>>8); p[2]=(uint8_t)(v>>16); p[3]=(uint8_t)(v>>24);
}

/*
 * Convert a statically linked ELF32 kernel into the BIOS flat image.
 * The 0x10000 trampoline jumps to ELF e_entry. The shared _start routine
 * clears __bss_start..__bss_end, so the converter does not need to guess
 * which PT_LOAD padding bytes belong to .bss.
 */
int ips_tcc_elf_to_flat(const char *elf_path, const char *flat_path)
{
    FILE *in=NULL, *out=NULL;
    ips_elf32_ehdr_t eh;
    ips_elf32_phdr_t ph;
    long file_size;
    uint8_t *image=NULL;
    uint32_t image_size=IPS_STUB_RESERVE;
    int result=-1;

    if (!elf_path || !flat_path) return -1;
    in=fopen(elf_path,"rb");
    if (!in) return -1;
    if (fseek(in,0,SEEK_END)!=0) goto done;
    file_size=ftell(in);
    if (file_size<(long)sizeof(eh) || fseek(in,0,SEEK_SET)!=0) goto done;
    if (fread(&eh,1,sizeof(eh),in)!=sizeof(eh)) goto done;
    if (eh.ident[0]!=0x7f || eh.ident[1]!='E' || eh.ident[2]!='L' || eh.ident[3]!='F' ||
        eh.ident[4]!=ELFCLASS32 || eh.ident[5]!=ELFDATA2LSB || eh.type!=ET_EXEC || eh.machine!=EM_386 ||
        eh.phentsize!=sizeof(ips_elf32_phdr_t) || eh.phnum==0 || eh.phnum>64 ||
        eh.entry<IPS_ELF_BASE+IPS_STUB_RESERVE || eh.entry>=IPS_KERNEL_RAM_END)
        goto done;
    if ((uint64_t)eh.phoff+(uint64_t)eh.phnum*sizeof(ips_elf32_phdr_t)>(uint64_t)file_size) goto done;

    for (unsigned i=0;i<eh.phnum;++i) {
        if (fseek(in,(long)(eh.phoff+i*sizeof(ph)),SEEK_SET)!=0 || fread(&ph,1,sizeof(ph),in)!=sizeof(ph)) goto done;
        if (ph.type!=PT_LOAD) continue;
        if (ph.memsz<ph.filesz || ph.vaddr<IPS_ELF_BASE || ph.paddr!=ph.vaddr ||
            (uint64_t)ph.offset+ph.filesz>(uint64_t)file_size ||
            (uint64_t)ph.vaddr+ph.memsz>IPS_KERNEL_RAM_END ||
            (uint64_t)(ph.vaddr-IPS_ELF_BASE)+ph.filesz>IPS_KERNEL_LIMIT)
            goto done;
        if (ph.vaddr-IPS_ELF_BASE<IPS_STUB_RESERVE && ph.filesz) goto done;
        if (ph.vaddr-IPS_ELF_BASE+ph.filesz>image_size)
            image_size=ph.vaddr-IPS_ELF_BASE+ph.filesz;
    }
    if (image_size>IPS_KERNEL_LIMIT || image_size<5u) goto done;

    image=(uint8_t *)malloc(image_size);
    if (!image) goto done;
    memset(image,0,image_size);

    for (unsigned i=0;i<eh.phnum;++i) {
        if (fseek(in,(long)(eh.phoff+i*sizeof(ph)),SEEK_SET)!=0 || fread(&ph,1,sizeof(ph),in)!=sizeof(ph)) goto done;
        if (ph.type!=PT_LOAD || !ph.filesz) continue;
        if (fseek(in,(long)ph.offset,SEEK_SET)!=0) goto done;
        if (fread(image+(ph.vaddr-IPS_ELF_BASE),1,ph.filesz,in)!=ph.filesz) goto done;
    }

    /* E9 rel32: jump from physical 0x10000 to ELF e_entry. */
    image[0]=0xE9;
    put32(image+1,(uint32_t)(eh.entry-(IPS_ELF_BASE+5u)));

    out=fopen(flat_path,"wb");
    if (!out) goto done;
    if (fwrite(image,1,image_size,out)!=image_size || fflush(out)!=0) goto done;
    result=0;

done:
    if (out) fclose(out);
    if (in) fclose(in);
    free(image);
    return result;
}
