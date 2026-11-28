#include <stdint.h>

#ifdef IPSOS_SELFHOST
/* The host image synchronizer installs examples as normal IPSFS files. */
void ips_seed_examples(void) { }
#else
extern const unsigned char _binary_build_cube3d_source_o_start[];
extern const unsigned char _binary_build_cube3d_source_o_end[];
void ips_seed_examples(void)
{
    (void)_binary_build_cube3d_source_o_start;
    (void)_binary_build_cube3d_source_o_end;
}
#endif
