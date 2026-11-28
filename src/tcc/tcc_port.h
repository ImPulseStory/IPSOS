#ifndef IPSOS_TCC_PORT_H
#define IPSOS_TCC_PORT_H

int ips_tcc_compile(const char *arguments);
int ips_tcc_compile_object(const char *source_path, const char *object_path);
int ips_tcc_link_kernel(const char *const *object_paths, int object_count, const char *output_path);
int ips_tcc_elf_to_flat(const char *elf_path, const char *flat_path);

#endif
