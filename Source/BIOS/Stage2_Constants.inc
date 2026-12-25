%define BIOS_BOOT_PARAMS_SIGNATURE 0x534F4942
%define BIOS_BOOT_INFO_ADDRESS     0x00007000
%define BIOS_MEMORY_MAP_ADDRESS    0x00007200
%define BIOS_MEMORY_MAP_MAX        100

; Where Tools/fat_image.py puts the BIOS boot code: the sectors between the GPT
; and the first partition. Same values in BIOS_Handoff.h.
%define BIOS_STAGE2_LBA            34
%define BIOS_STAGE2_SECTORS        64
%define BIOS_BOOTMANAGER_MAGIC     0x4D424D49

; int 13h reads into this buffer below 1 MiB.
%define BIOS_BOUNCE_SEGMENT        0x7000
%define BIOS_BOUNCE_ADDRESS        0x00070000

%define CODE32_SEL 0x08
%define DATA32_SEL 0x10
%define CODE16_SEL 0x18
%define CODE64_SEL 0x20
%define DATA16_SEL 0x28
