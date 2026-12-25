#include "KASLR_RNG.h"

static uint64_t g_state = 0x123456789ABCDEF0ULL;

static uint64_t cycle_counter(void)
{
#if defined(__x86_64__) || defined(__i386__) || defined(_M_X64)
    uint32_t low, high;
    __asm__ __volatile__("rdtsc" : "=a"(low), "=d"(high));
    return ((uint64_t)high << 32) | low;
#elif defined(__aarch64__)
    uint64_t value;
    __asm__ __volatile__("isb; mrs %0, cntvct_el0" : "=r"(value));
    return value;
#else
    return 0;
#endif
}

static int cpu_random(uint64_t *value)
{
#if defined(__x86_64__) || defined(__i386__) || defined(_M_X64)
    uint32_t eax = 1, ebx, ecx = 0, edx;
    __asm__ __volatile__("cpuid" : "+a"(eax), "=b"(ebx), "+c"(ecx), "=d"(edx));
    if ((ecx & (1u << 30)) == 0u) {
        return 0;
    }
    uint64_t out = 0;
    for (int word = 0; word < 2; ++word) {
        uint32_t part = 0;
        unsigned char ok = 0;
        for (int retry = 0; retry < 10 && !ok; ++retry) {
            __asm__ __volatile__("rdrand %0; setc %1" : "=r"(part), "=q"(ok) :: "cc");
        }
        if (!ok) {
            return 0;
        }
        out = (out << 32) | part;
    }
    *value = out;
    return 1;
#elif defined(__aarch64__)
    uint64_t isar0;
    __asm__ __volatile__("mrs %0, id_aa64isar0_el1" : "=r"(isar0));
    if ((isar0 >> 60) == 0u) {
        return 0;
    }
    for (int retry = 0; retry < 10; ++retry) {
        uint64_t out, ok;
        /* RNDR; it clears Z on success */
        __asm__ __volatile__("mrs %0, s3_3_c2_c4_0; cset %1, ne"
                             : "=r"(out), "=r"(ok) :: "cc");
        if (ok) {
            *value = out;
            return 1;
        }
    }
    return 0;
#else
    (void)value;
    return 0;
#endif
}

static uint64_t mix(uint64_t z)
{
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
}

void kaslr_add_entropy(uint64_t value)
{
    g_state = mix((g_state ^ value) + 0x9e3779b97f4a7c15ULL);
}

uint64_t kaslr_get_random64(void)
{
    uint64_t value;
    if (cpu_random(&value)) {
        kaslr_add_entropy(value);
    }
    kaslr_add_entropy(cycle_counter());
    return mix(g_state + 0x9e3779b97f4a7c15ULL);
}

uint64_t kaslr_random_below(uint64_t count)
{
    if (count == 0u) {
        return 0;
    }
    /* The high half of a 32x32 multiply. Keeps 64-bit division out of the
       32-bit BIOS build; the counts here are far below 2^32. */
    return ((kaslr_get_random64() >> 32) * count) >> 32;
}

uint64_t kaslr_pick_virtual_base(uint64_t span)
{
    if (span == 0u || span > KASLR_SLOT_SIZE) {
        return 0;
    }
    const uint64_t offsets = ((KASLR_SLOT_SIZE - span) >> 21) + 1u;
    const uint64_t slot = 1u + kaslr_random_below(510u);
    return KASLR_REGION_BASE + slot * KASLR_SLOT_SIZE +
           kaslr_random_below(offsets) * KASLR_IMAGE_ALIGN;
}
