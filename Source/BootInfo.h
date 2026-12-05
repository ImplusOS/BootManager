#ifndef BOOTMANAGER_BOOT_INFO_H
#define BOOTMANAGER_BOOT_INFO_H

#include <stdint.h>
#include <stddef.h>

#ifndef BASE_LIBRARY_JUMP_BUFFER_ALIGNMENT

typedef unsigned long long UINTN;
typedef unsigned int       UINT32;
typedef unsigned long long EFI_PHYSICAL_ADDRESS;

#endif

/* Keep in sync with Kernel/Source/include/kernel/boot_info.h. 32 covers every
 * module the image stages today; at 16 the tail of the alphabetical preload
 * list (VirtIO_Driver.ELF, WiFi_Driver.ELF) was silently dropped. */
#define MAX_LOADED_FILES     32
#define LOADED_FILE_NAME_MAX 64

#define BOOT_DRIVE_TYPE_UNKNOWN 0
#define BOOT_DRIVE_TYPE_IDE     1
#define BOOT_DRIVE_TYPE_USB     2
#define BOOT_DRIVE_TYPE_AHCI    3
#define BOOT_DRIVE_TYPE_NVME    4
#define BOOT_DRIVE_TYPE_VIRTIO  5

#define BOOT_STORAGE_IDENTITY_VERSION 1u
#define BOOT_STORAGE_FLAG_PCI_VALID   (1u << 0)

#define EFI_RESERVED_MEMORY_TYPE 0u
#define EFI_CONVENTIONAL_MEMORY  7u

typedef struct {
    char                 Name[LOADED_FILE_NAME_MAX];
    EFI_PHYSICAL_ADDRESS PhysAddr;
    uint64_t             Size;
} LOADED_FILE;

#pragma pack(push, 1)
typedef struct {
    void    *MemoryMap;
    uint64_t MemoryMapSize;
    UINTN    MemoryMapDescriptorSize;
    uint32_t MemoryMapDescriptorVersion;

    uint64_t FrameBufferBase;
    uint64_t FrameBufferSize;
    uint32_t HorizontalResolution;
    uint32_t VerticalResolution;
    uint32_t PixelsPerScanLine;

    uint64_t PartitionStartLBA;

    uint64_t AcpiRsdpAddress;
    uint32_t AcpiRsdpSize;
    uint32_t AcpiRsdpRevision;

    uint32_t BootDriveType;

    uint64_t RamDiskBase;
    uint64_t RamDiskSize;
    uint32_t RamDiskSectorSize;
    uint32_t RamDiskReserved;

    uint64_t    LoadedFileCount;
    LOADED_FILE LoadedFiles[MAX_LOADED_FILES];

    uint64_t FontDataAddress;
    uint64_t FontDataSize;

    uint32_t BootStorageIdentityVersion;
    uint32_t BootStorageIdentityFlags;
    uint16_t BootStoragePciSegment;
    uint8_t  BootStoragePciBus;
    uint8_t  BootStoragePciDevice;
    uint8_t  BootStoragePciFunction;
    uint8_t  BootStorageTransport;
    uint16_t BootStoragePort;
    uint32_t BootStorageNamespace;
    uint64_t BootStoragePartitionLBA;

    uint8_t  KaslrEnabled;
    uint8_t  KaslrReserved[7];
    uint64_t KernelSlide;
    uint64_t KernelVirtBase;
    uint64_t KernelPhysBase;

    /* Wall-clock time (Unix seconds, UTC) the firmware's clock read just
     * before ExitBootServices; 0 when there is none (legacy BIOS boot). The
     * kernel's CLOCK_REALTIME starts from this unless an RTC driver module
     * (DEVICE_TYPE_RTC) is loaded. Appended last: keep both copies of this
     * struct (Kernel/Source/include/kernel/boot_info.h and
     * BootManager/Source/BootInfo.h) identical. */
    uint64_t BootWallClock;
} BOOT_INFO;
#pragma pack(pop)

#endif
