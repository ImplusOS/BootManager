#ifndef IMPLUSOS_BIOS_HANDOFF_H
#define IMPLUSOS_BIOS_HANDOFF_H

#include <stdint.h>

#define BIOS_BOOT_PARAMS_SIGNATURE 0x534f4942u
#define BIOS_BOOT_INFO_ADDRESS     0x00007000u
#define BIOS_MEMORY_MAP_ADDRESS    0x00007200u

/* Where Tools/fat_image.py puts the BIOS boot code: the sectors between the GPT
   and the first partition. Same values in Stage2_Constants.inc. */
#define BIOS_BOOTMANAGER_LBA       98u
#define BIOS_BOOTMANAGER_ADDRESS   0x00010000u
#define BIOS_BOOTMANAGER_MAX_SIZE  0x00060000u
#define BIOS_BOOTMANAGER_MAGIC     0x4D424D49u

#define BIOS_READ_MAX_SECTORS      64u

#pragma pack(push, 1)
typedef struct {
    uint32_t signature;
    uint32_t version;
    uint8_t  boot_drive;
    uint8_t  reserved0[7];

    uint64_t partition_start_lba;

    uint64_t framebuffer_base;
    uint32_t framebuffer_size;
    uint32_t horizontal_resolution;
    uint32_t vertical_resolution;
    uint32_t pixels_per_scan_line;
    uint32_t vbe_mode;

    uint64_t e820_map;
    uint32_t e820_count;
    uint32_t e820_desc_size;

    uint64_t acpi_rsdp;

    uint32_t read_sectors_ptr;
    uint32_t enter_kernel_ptr;
} BIOS_BOOT_PARAMS;

/* At the start of the boot manager binary (BIOSMain_Entry.asm). */
typedef struct {
    uint8_t  jump[4];
    uint32_t magic;
    uint32_t image_size;
} BIOS_BOOTMANAGER_HEADER;
#pragma pack(pop)

typedef int (*bios_read_sectors_fn)(uint32_t drive, uint32_t lba_low, uint32_t lba_high,
                                    uint32_t count, void *buffer);
typedef void (*bios_enter_kernel_fn)(uint64_t entry, uint32_t boot_info, uint32_t pml4);

static inline void bios_out8(uint16_t port, uint8_t value)
{
    __asm__ volatile("outb %0, %1" :: "a"(value), "Nd"(port));
}

static inline uint8_t bios_in8(uint16_t port)
{
    uint8_t value;
    __asm__ volatile("inb %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

/* Report on COM1 and stop. */
static inline __attribute__((noreturn)) void bios_fail(const char *message)
{
    static const char prefix[] = "ImplusOS BIOS boot: ";
    for (int part = 0; part < 3; ++part) {
        const char *s = part == 0 ? prefix : part == 1 ? message : "\r\n";
        for (; *s; ++s) {
            for (uint32_t i = 0; i < 100000u && (bios_in8(0x3FDu) & 0x20u) == 0u; ++i) {}
            bios_out8(0x3F8u, (uint8_t)*s);
        }
    }
    for (;;) __asm__ volatile("cli; hlt");
}

#endif
