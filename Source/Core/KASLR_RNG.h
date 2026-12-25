#ifndef IMPLUSOS_BOOT_KASLR_RNG_H
#define IMPLUSOS_BOOT_KASLR_RNG_H

#include <stdint.h>
#include <stddef.h>

/* Must match KERNEL_IMAGE_* in the kernel's MemoryManagement/KernelImage.h. */
#define KASLR_IMAGE_ALIGN  0x200000ULL
#define KASLR_REGION_BASE  0xFFFFFF8000000000ULL
#define KASLR_SLOT_SIZE    0x40000000ULL

/* Mixes a value into the generator. Any value helps; none can weaken it. */
void kaslr_add_entropy(uint64_t value);

/* Mixes in the CPU's random instruction, if any, and its cycle counter. */
uint64_t kaslr_get_random64(void);

/* Uniform in [0, count); 0 if count is 0. */
uint64_t kaslr_random_below(uint64_t count);

/*
 * Picks the virtual base of a kernel image of `span` bytes: 2 MiB aligned, in
 * the top 512 GiB and inside one 1 GiB slot, so that a loader needs one page
 * directory to map it. The first and the last slot stay unused. About 18 bits.
 * Returns 0 if the image does not fit a slot.
 */
uint64_t kaslr_pick_virtual_base(uint64_t span);

#endif
