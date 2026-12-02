#ifndef IPSOS_CPU_H
#define IPSOS_CPU_H
#include <stdint.h>
/* Returns 1 and stores one hardware-generated 32-bit word, or returns 0.
   There is deliberately no software/time-based fallback. */
int cpu_rdrand32(uint32_t *value);
#endif
