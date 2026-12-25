#ifndef IMPLUSOS_BOOT_KASLR_RNG_H
#define IMPLUSOS_BOOT_KASLR_RNG_H

#include <stdint.h>
#include <stddef.h>

#define KASLR_IMAGE_ALIGN  0x200000ULL
#define KASLR_REGION_BASE  0xFFFFFF8000000000ULL
#define KASLR_SLOT_SIZE    0x40000000ULL

void kaslr_add_entropy(uint64_t value);
uint64_t kaslr_get_random64(void);
uint64_t kaslr_random_below(uint64_t count);
uint64_t kaslr_pick_virtual_base(uint64_t span);

#endif
