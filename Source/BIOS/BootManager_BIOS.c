#include "BIOS_Handoff.h"
#include "../ACPI/BGRT.h"
#include "../BootManager_libc/Include/string.h"

#include "../FileSystem/ISO9660.h"
#include <stdint.h>
#include <stddef.h>

#define SECTOR_SIZE 512u
#define ISO_SECTOR_SIZE 2048u
#include "../BootInfo.h"
#include "../ELFDefs.h"
#include "../Core/KASLR_RNG.h"

#define PAGE_SIZE 4096u
#define FOUR_GIB  0x100000000ULL

/* The kernel is 64-bit; this is the layout it reads. */
_Static_assert(offsetof(BOOT_INFO, MemoryMapSize) == 8u, "BOOT_INFO layout");

typedef struct {
    uint32_t Type;
    uint32_t Pad;
    uint64_t PhysicalStart;
    uint64_t VirtualStart;
    uint64_t NumberOfPages;
    uint64_t Attribute;
} BIOS_MEMORY_DESCRIPTOR;
_Static_assert(sizeof(BIOS_MEMORY_DESCRIPTOR) == 40u, "memory descriptor layout");

#define EFI_LOADER_DATA_MEMORY 2u

static double sqrt(double x) {
    if (x <= 0) return 0;
    double r = x;
    for (int i = 0; i < 10; i++) r = 0.5 * (r + x / r);
    return r;
}
static double pow(double x, double y) { (void)y; return x; }
static double fmod(double x, double y) { int q = (int)(x / y); return x - q * y; }
static double cos(double x) { (void)x; return 1.0; }
static double acos(double x) { (void)x; return 0.0; }
static double fabs(double x) { return (x < 0) ? -x : x; }
static double floor(double x) { return (double)(int)x; }
static double ceil(double x) { return (double)(int)(x + 0.999999); }

/* Everything handed to the kernel comes from the top of the RAM below 4 GiB, away
   from the low addresses it wants free. g_heap_top is exclusive. */
static uint32_t g_heap_floor;
static uint32_t g_heap_low;
static uint32_t g_heap_top;

static void *bios_malloc(size_t size) {
    if (size == 0 || size > g_heap_low - g_heap_floor) return NULL;
    uint32_t address = (g_heap_low - size) & ~(PAGE_SIZE - 1u);
    if (address < g_heap_floor) return NULL;
    g_heap_low = address;
    return (void *)(uintptr_t)address;
}
static void bios_free(void *ptr) { (void)ptr; }

#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#define STB_TRUETYPE_NO_STDIO
#define STBTT_assert(x)
#define STBTT_memcpy  memcpy
#define STBTT_memset  memset
#define STBTT_memmove memmove
#define STBTT_strlen  strlen

#define STBTT_sqrt(x)   sqrt(x)
#define STBTT_pow(x,y)  pow(x,y)
#define STBTT_fmod(x,y) fmod(x,y)
#define STBTT_cos(x)    cos(x)
#define STBTT_acos(x)   acos(x)
#define STBTT_fabs(x)   fabs(x)
#define STBTT_ifloor(x) ((int)floor(x))
#define STBTT_iceil(x)  ((int)ceil(x))

#define STBTT_malloc(x,u) bios_malloc(x)
#define STBTT_free(x,u)   bios_free(x)
#define STBTT__NOTUSED(v) (void)sizeof(v)
#define STB_TRUETYPE_NO_MATH

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wempty-body"
#include "../../../Vendor/Header/stb_truetype.h"
#pragma GCC diagnostic pop

#pragma pack(push, 1)
typedef struct {
    uint16_t bytes_per_sector;
    uint8_t  sectors_per_cluster;
    uint8_t  _reserved0;
    uint16_t reserved_sectors;
    uint8_t  num_fats;
    uint8_t  _reserved1;
    uint32_t fat_size_sectors;
    uint32_t root_cluster;
    uint32_t total_sectors;
} FAT32_BPB;
#pragma pack(pop)

typedef struct {
    uint8_t boot_ind;
    uint8_t start_chs[3];
    uint8_t sys_id;
    uint8_t end_chs[3];
    uint32_t start_lba;
    uint32_t sectors;
} __attribute__((packed)) MBR_PARTITION;

typedef struct {
    uint8_t jump[3];
    uint8_t oem[8];
    uint16_t bytes_per_sector;
    uint8_t sectors_per_cluster;
    uint16_t reserved_sectors;
    uint8_t num_fats;
    uint16_t root_entries;
    uint16_t total_sectors16;
    uint8_t media;
    uint16_t fat_size16;
    uint16_t sectors_per_track;
    uint16_t heads;
    uint32_t hidden_sectors;
    uint32_t total_sectors32;
    uint32_t fat_size32;
    uint16_t ext_flags;
    uint16_t fs_version;
    uint32_t root_cluster;
} __attribute__((packed)) FAT32_BOOT_SECTOR;

typedef struct {
    char Name[11];
    uint8_t Attr;
    uint8_t Reserved;
    uint8_t CreateTimeTenths;
    uint16_t CreateTime;
    uint16_t CreateDate;
    uint16_t LastAccessDate;
    uint16_t FirstClusterHigh;
    uint16_t WriteTime;
    uint16_t WriteDate;
    uint16_t FirstClusterLow;
    uint32_t FileSize;
} __attribute__((packed)) FAT32_DIR_ENTRY;

typedef struct {
    uint8_t order;
    uint16_t name1[5];
    uint8_t attr;
    uint8_t type;
    uint8_t checksum;
    uint16_t name2[6];
    uint16_t zero;
    uint16_t name3[2];
} __attribute__((packed)) FAT32_LFN_ENTRY;

typedef struct {
    FAT32_BPB bpb;
    uint8_t boot_drive;
    uint64_t partition_lba;
    uint32_t first_data_sector;
    uint32_t bytes_per_cluster;
} BIOS_FAT32;

typedef struct {
    ISO9660_FS iso;
} BIOS_ISO9660;

typedef struct {
    uint64_t base;
    uint64_t length;
    uint32_t type;
    uint32_t attr;
} __attribute__((packed)) E820_ENTRY;

static bios_read_sectors_fn g_bios_read_sectors;

static uint8_t g_sector[ISO_SECTOR_SIZE] __attribute__((aligned(16)));
static uint8_t g_fat_sector[SECTOR_SIZE] __attribute__((aligned(16)));
static uint64_t g_fat_sector_lba;

#define MEMORY_MAP_MAX 256u
static BIOS_MEMORY_DESCRIPTOR g_memory_map[MEMORY_MAP_MAX] __attribute__((aligned(16)));

static BOOT_INFO g_boot_info __attribute__((aligned(16)));

static int read_sectors(uint8_t drive, uint64_t lba, uint32_t count, void *buffer) {
    uint8_t *dst = (uint8_t *)buffer;
    while (count > 0) {
        uint32_t n = count < BIOS_READ_MAX_SECTORS ? count : BIOS_READ_MAX_SECTORS;
        if (g_bios_read_sectors(drive, (uint32_t)lba, (uint32_t)(lba >> 32), n, dst) != 0) return -1;
        dst += n * SECTOR_SIZE;
        lba += n;
        count -= n;
    }
    return 0;
}

static int read_absolute(uint8_t drive, uint64_t lba, void *buffer) {
    return read_sectors(drive, lba, 1, buffer);
}

static int read_sector(BIOS_FAT32 *fs, uint64_t sector, void *buffer) {
    return read_absolute(fs->boot_drive, fs->partition_lba + sector, buffer);
}

static char bios_tolower(char c) {
    if (c >= 'A' && c <= 'Z') return (char)(c + ('a' - 'A'));
    return c;
}

static int bios_strcasecmp(const char *a, const char *b) {
    while (*a && bios_tolower(*a) == bios_tolower(*b)) {
        a++;
        b++;
    }
    return (int)(unsigned char)bios_tolower(*a) - (int)(unsigned char)bios_tolower(*b);
}

static void iso_normalize_name(char *name) {
    char *semicolon = NULL;
    for (int i = 0; name[i]; i++) {
        if (name[i] == ';') {
            semicolon = &name[i];
            break;
        }
    }
    if (semicolon) *semicolon = 0;

    int len = strlen(name);
    if (len > 0 && name[len - 1] == '.') name[len - 1] = 0;
}

static void iso_get_record_name(ISO9660_DIR_RECORD *rec, uint8_t *record_end, char *out, size_t out_size) {
    if (!out || out_size == 0) return;
    out[0] = 0;

    size_t len = rec->name_length;
    if (len >= out_size) len = out_size - 1;
    memcpy(out, rec->name, len);
    out[len] = 0;

    size_t sys_use_offset = offsetof(ISO9660_DIR_RECORD, name) + rec->name_length;
    if (sys_use_offset & 1) sys_use_offset++;
    uint8_t *sus = (uint8_t *)rec + sys_use_offset;

    while (sus + 4 <= record_end) {
        uint8_t sus_len = sus[2];
        if (sus_len < 4 || sus + sus_len > record_end) break;

        if (sus[0] == 'N' && sus[1] == 'M' && sus_len >= 5) {
            uint8_t flags = sus[4];
            size_t name_len = sus_len - 5;
            if ((flags & 0x06) == 0 && name_len > 0) {
                if (name_len >= out_size) name_len = out_size - 1;
                memcpy(out, sus + 5, name_len);
                out[name_len] = 0;
            }
            break;
        }

        sus += sus_len;
    }

    iso_normalize_name(out);
}

static int iso_init(BIOS_ISO9660 *fs, uint8_t drive) {
    memset(fs, 0, sizeof(*fs));
    fs->iso.boot_drive = drive;
    
    if (read_absolute(drive, 64, g_sector) != 0) return -1;
    ISO9660_PVD *pvd = (ISO9660_PVD *)g_sector;
    if (pvd->type != 1 || memcmp(pvd->identifier, "CD001", 5) != 0) return -1;
    
    fs->iso.root_lba = pvd->root_dir_record.extent_lba_le;
    fs->iso.root_size = pvd->root_dir_record.data_length_le;
    return 0;
}

static int iso_find_in_dir(BIOS_ISO9660 *fs, uint32_t dir_lba, uint32_t dir_size, const char *name, uint32_t *lba_out, uint32_t *size_out, int *is_dir) {
    uint32_t sectors = (dir_size + ISO_SECTOR_SIZE - 1) / ISO_SECTOR_SIZE;
    for (uint32_t s = 0; s < sectors; ++s) {
        for (int b = 0; b < 4; ++b) {
            if (read_absolute(fs->iso.boot_drive, (uint64_t)dir_lba * 4 + s * 4 + b, g_sector + b * 512) != 0) return -1;
        }
        
        uint8_t *ptr = g_sector;
        while (ptr < g_sector + ISO_SECTOR_SIZE && *ptr != 0) {
            ISO9660_DIR_RECORD *rec = (ISO9660_DIR_RECORD *)ptr;
            if (rec->length == 0 || ptr + rec->length > g_sector + ISO_SECTOR_SIZE) break;
            if (rec->name_length > 0) {
                char entry_name[256];
                iso_get_record_name(rec, ptr + rec->length, entry_name, sizeof(entry_name));

                if (bios_strcasecmp(entry_name, name) == 0) {
                    *lba_out = rec->extent_lba_le;
                    *size_out = rec->data_length_le;
                    *is_dir = (rec->flags & 2) != 0;
                    return 0;
                }
            }
            ptr += rec->length;
        }
    }
    return -1;
}

static int iso_find_path(BIOS_ISO9660 *fs, const char *path, uint32_t *lba_out, uint32_t *size_out) {
    uint32_t cur_lba = fs->iso.root_lba;
    uint32_t cur_size = fs->iso.root_size;
    const char *p = path;
    while (*p == '/') ++p;
    
    while (*p) {
        char component[128];
        int n = 0;
        while (p[n] && p[n] != '/' && n < 127) {
            component[n] = p[n];
            ++n;
        }
        component[n] = 0;
        
        int is_dir = 0;
        if (iso_find_in_dir(fs, cur_lba, cur_size, component, &cur_lba, &cur_size, &is_dir) != 0) return -1;
        
        p += n;
        while (*p == '/') ++p;
        if (*p && !is_dir) return -1;
    }
    
    *lba_out = cur_lba;
    *size_out = cur_size;
    return 0;
}

static int iso_read_file_to(BIOS_ISO9660 *fs, const char *path, void *dest, uint32_t *size_out) {
    uint32_t lba, size;
    if (iso_find_path(fs, path, &lba, &size) != 0) return -1;
    
    uint8_t *dst = (uint8_t *)dest;
    uint32_t remaining = size;
    uint32_t cur_lba = lba;
    
    while (remaining > 0) {
        for (int b = 0; b < 4; ++b) {
            if (read_absolute(fs->iso.boot_drive, (uint64_t)cur_lba * 4 + b, g_sector + b * 512) != 0) return -1;
        }
        uint32_t copy = (remaining < ISO_SECTOR_SIZE) ? remaining : ISO_SECTOR_SIZE;
        memcpy(dst, g_sector, copy);
        dst += copy;
        remaining -= copy;
        cur_lba++;
    }
    
    if (size_out) *size_out = size;
    return 0;
}

static void bpb_from_sector(const FAT32_BOOT_SECTOR *bs, FAT32_BPB *bpb) {
    memset(bpb, 0, sizeof(FAT32_BPB));
    bpb->bytes_per_sector = bs->bytes_per_sector;
    bpb->sectors_per_cluster = bs->sectors_per_cluster;
    bpb->reserved_sectors = bs->reserved_sectors;
    bpb->num_fats = bs->num_fats;
    bpb->fat_size_sectors = bs->fat_size32;
    bpb->root_cluster = bs->root_cluster;
    bpb->total_sectors = bs->total_sectors16 ? bs->total_sectors16 : bs->total_sectors32;
}

static int is_fat32_partition(uint8_t type) {
    return type == 0x0B || type == 0x0C || type == 0x1B || type == 0x1C || type == 0xEF;
}

/* First sector of the EFI System Partition, 0 when the disk has no GPT or none. */
static uint64_t gpt_find_esp(uint8_t drive) {
    static const uint8_t esp_type[16] = {
        0x28, 0x73, 0x2A, 0xC1, 0x1F, 0xF8, 0xD2, 0x11,
        0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B
    };
    if (read_absolute(drive, 1, g_sector) != 0 ||
        memcmp(g_sector, "EFI PART", 8) != 0) return 0;

    uint64_t entries_lba;
    uint32_t count, size;
    memcpy(&entries_lba, g_sector + 72, sizeof(entries_lba));
    memcpy(&count, g_sector + 80, sizeof(count));
    memcpy(&size, g_sector + 84, sizeof(size));
    if (size < 128u || size > SECTOR_SIZE || (size & (size - 1u)) != 0u) return 0;
    if (count > 128u) count = 128u;

    const uint32_t per_sector = SECTOR_SIZE / size;
    for (uint32_t i = 0; i < count; ++i) {
        if (i % per_sector == 0 &&
            read_absolute(drive, entries_lba + i / per_sector, g_sector) != 0) return 0;
        const uint8_t *entry = g_sector + (i % per_sector) * size;
        if (memcmp(entry, esp_type, sizeof(esp_type)) == 0) {
            uint64_t first;
            memcpy(&first, entry + 32, sizeof(first));
            return first;
        }
    }
    return 0;
}

static int fat32_init(BIOS_FAT32 *fs, const BIOS_BOOT_PARAMS *params) {
    memset(fs, 0, sizeof(*fs));
    fs->boot_drive = params->boot_drive;

    if (read_absolute(fs->boot_drive, 0, g_sector) != 0) return -1;

    uint64_t partition_lba = 0;
    MBR_PARTITION *parts = (MBR_PARTITION *)(g_sector + 0x1BE);
    for (int i = 0; i < 4; ++i) {
        if (is_fat32_partition(parts[i].sys_id) && parts[i].start_lba != 0) {
            partition_lba = parts[i].start_lba;
            break;
        }
    }

    if (partition_lba == 0) partition_lba = gpt_find_esp(fs->boot_drive);

    fs->partition_lba = partition_lba;
    if (read_absolute(fs->boot_drive, fs->partition_lba, g_sector) != 0) return -1;
    FAT32_BOOT_SECTOR *bs = (FAT32_BOOT_SECTOR *)g_sector;
    if (bs->bytes_per_sector != SECTOR_SIZE || bs->sectors_per_cluster == 0 || bs->fat_size32 == 0) {
        return -1;
    }

    bpb_from_sector(bs, &fs->bpb);
    fs->first_data_sector = fs->bpb.reserved_sectors + (fs->bpb.num_fats * fs->bpb.fat_size_sectors);
    fs->bytes_per_cluster = fs->bpb.bytes_per_sector * fs->bpb.sectors_per_cluster;
    return 0;
}

static uint32_t cluster_first_sector(BIOS_FAT32 *fs, uint32_t cluster) {
    return fs->first_data_sector + ((cluster - 2u) * fs->bpb.sectors_per_cluster);
}

static int fat32_next_cluster(BIOS_FAT32 *fs, uint32_t cluster, uint32_t *next) {
    uint32_t fat_offset = cluster * 4u;
    uint32_t sector = fs->bpb.reserved_sectors + (fat_offset / fs->bpb.bytes_per_sector);
    uint32_t offset = fat_offset % fs->bpb.bytes_per_sector;
    uint64_t lba = fs->partition_lba + sector;
    if (g_fat_sector_lba != lba) {
        g_fat_sector_lba = 0;
        if (read_absolute(fs->boot_drive, lba, g_fat_sector) != 0) return -1;
        g_fat_sector_lba = lba;
    }
    *next = (*(uint32_t *)(g_fat_sector + offset)) & 0x0FFFFFFFu;
    return 0;
}

static uint32_t entry_cluster(const FAT32_DIR_ENTRY *entry) {
    return ((uint32_t)entry->FirstClusterHigh << 16) | entry->FirstClusterLow;
}

static int path_component_equal(const char *a, const char *b) {
    while (*a && *b) {
        char ca = *a++;
        char cb = *b++;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
        if (ca != cb) return 0;
    }
    return *a == 0 && *b == 0;
}

static void lfn_copy_chars(char *lfn, int order, const FAT32_LFN_ENTRY *e) {
    int base = (order - 1) * 13;
    int pos = base;
    for (int i = 0; i < 13; ++i) {
        uint16_t ch;
        if (i < 5) ch = e->name1[i];
        else if (i < 11) ch = e->name2[i - 5];
        else ch = e->name3[i - 11];
        if (ch == 0x0000 || ch == 0xFFFF) return;
        if (pos < 255) lfn[pos++] = (ch < 0x80) ? (char)ch : '?';
    }
}

static void short_name_to_string(const FAT32_DIR_ENTRY *entry, char *out) {
    int p = 0;
    for (int i = 0; i < 8 && entry->Name[i] != ' '; ++i) out[p++] = entry->Name[i];
    if (entry->Name[8] != ' ') {
        out[p++] = '.';
        for (int i = 8; i < 11 && entry->Name[i] != ' '; ++i) out[p++] = entry->Name[i];
    }
    out[p] = 0;
}

static int find_in_directory(BIOS_FAT32 *fs, uint32_t dir_cluster, const char *name, FAT32_DIR_ENTRY *out) {
    uint32_t cluster = dir_cluster;
    char lfn[256];
    memset(lfn, 0, sizeof(lfn));

    while (cluster < 0x0FFFFFF8u) {
        uint32_t first = cluster_first_sector(fs, cluster);
        for (uint32_t s = 0; s < fs->bpb.sectors_per_cluster; ++s) {
            if (read_sector(fs, first + s, g_sector) != 0) return -1;
            FAT32_DIR_ENTRY *entries = (FAT32_DIR_ENTRY *)g_sector;
            for (uint32_t i = 0; i < SECTOR_SIZE / sizeof(FAT32_DIR_ENTRY); ++i) {
                FAT32_DIR_ENTRY *entry = &entries[i];
                if ((uint8_t)entry->Name[0] == 0x00) return -1;
                if ((uint8_t)entry->Name[0] == 0xE5) {
                    memset(lfn, 0, sizeof(lfn));
                    continue;
                }
                if (entry->Attr == 0x0F) {
                    FAT32_LFN_ENTRY *lfn_entry = (FAT32_LFN_ENTRY *)entry;
                    int order = lfn_entry->order & 0x1F;
                    if (lfn_entry->order & 0x40) memset(lfn, 0, sizeof(lfn));
                    if (order > 0) lfn_copy_chars(lfn, order, lfn_entry);
                    continue;
                }

                char short_name[16];
                short_name_to_string(entry, short_name);
                if ((lfn[0] && path_component_equal(lfn, name)) ||
                    path_component_equal(short_name, name)) {
                    memcpy(out, entry, sizeof(*out));
                    return 0;
                }
                memset(lfn, 0, sizeof(lfn));
            }
        }
        if (fat32_next_cluster(fs, cluster, &cluster) != 0) return -1;
    }
    return -1;
}

static int fat32_find_path(BIOS_FAT32 *fs, const char *path, FAT32_DIR_ENTRY *out) {
    uint32_t dir = fs->bpb.root_cluster;
    const char *p = path;
    while (*p == '/') ++p;

    while (*p) {
        char component[96];
        int n = 0;
        while (p[n] && p[n] != '/' && n + 1 < (int)sizeof(component)) {
            component[n] = p[n];
            ++n;
        }
        component[n] = 0;
        if (find_in_directory(fs, dir, component, out) != 0) return -1;
        p += n;
        while (*p == '/') ++p;
        if (*p) {
            if ((out->Attr & 0x10u) == 0) return -1;
            dir = entry_cluster(out);
        }
    }
    return 0;
}

typedef void (*fat32_dir_callback)(BIOS_FAT32 *fs, const char *name, FAT32_DIR_ENTRY *entry);
static int fat32_iterate_directory(BIOS_FAT32 *fs, uint32_t dir_cluster, fat32_dir_callback cb) {
    uint32_t cluster = dir_cluster;
    char lfn[256];
    memset(lfn, 0, sizeof(lfn));

    while (cluster < 0x0FFFFFF8u) {
        uint32_t first = cluster_first_sector(fs, cluster);
        for (uint32_t s = 0; s < fs->bpb.sectors_per_cluster; ++s) {
            uint8_t local_sector[SECTOR_SIZE];
            if (read_sector(fs, first + s, local_sector) != 0) return -1;
            FAT32_DIR_ENTRY *entries = (FAT32_DIR_ENTRY *)local_sector;
            for (uint32_t i = 0; i < SECTOR_SIZE / sizeof(FAT32_DIR_ENTRY); ++i) {
                FAT32_DIR_ENTRY *entry = &entries[i];
                if ((uint8_t)entry->Name[0] == 0x00) return 0;
                if ((uint8_t)entry->Name[0] == 0xE5) {
                    memset(lfn, 0, sizeof(lfn));
                    continue;
                }
                if (entry->Attr == 0x0F) {
                    FAT32_LFN_ENTRY *lfn_entry = (FAT32_LFN_ENTRY *)entry;
                    int order = lfn_entry->order & 0x1F;
                    if (lfn_entry->order & 0x40) memset(lfn, 0, sizeof(lfn));
                    if (order > 0) lfn_copy_chars(lfn, order, lfn_entry);
                    continue;
                }

                char short_name[16];
                short_name_to_string(entry, short_name);

                cb(fs, lfn[0] ? lfn : short_name, entry);
                memset(lfn, 0, sizeof(lfn));
            }
        }
        if (fat32_next_cluster(fs, cluster, &cluster) != 0) return -1;
    }
    return 0;
}


/* dest has room for the size rounded up to whole sectors, as bios_malloc gives. */
static int fat32_read_entry_to(BIOS_FAT32 *fs, FAT32_DIR_ENTRY *entry, void *dest) {
    uint8_t *dst = (uint8_t *)dest;
    uint32_t sectors = entry->FileSize / SECTOR_SIZE + (entry->FileSize % SECTOR_SIZE != 0u);
    uint32_t cluster = entry_cluster(entry);
    while (sectors > 0) {
        if (cluster < 2u || cluster >= 0x0FFFFFF8u) return -1;
        /* Join the clusters that follow each other on disk. */
        const uint32_t first = cluster;
        uint32_t run = 0;
        do {
            run += fs->bpb.sectors_per_cluster;
            if (run >= sectors) {
                run = sectors;
                break;
            }
            if (fat32_next_cluster(fs, cluster, &cluster) != 0) return -1;
        } while (cluster == first + run / fs->bpb.sectors_per_cluster);
        if (read_sectors(fs->boot_drive, fs->partition_lba + cluster_first_sector(fs, first),
                         run, dst) != 0) return -1;
        dst += run * SECTOR_SIZE;
        sectors -= run;
    }
    return 0;
}

static uint64_t g_kernel_pdpt[512] __attribute__((aligned(4096)));
static uint64_t g_kernel_pd[512] __attribute__((aligned(4096)));

static void map_kernel_image(uint64_t virt, uint64_t phys, uint64_t span) {
    memset(g_kernel_pdpt, 0, sizeof(g_kernel_pdpt));
    memset(g_kernel_pd, 0, sizeof(g_kernel_pd));
    g_kernel_pdpt[(uint32_t)(virt >> 30) & 0x1FFu] = (uint32_t)(uintptr_t)g_kernel_pd | 3u;
    for (uint64_t off = 0; off < span; off += KASLR_IMAGE_ALIGN)
        g_kernel_pd[(uint32_t)((virt + off) >> 21) & 0x1FFu] = (phys + off) | 0x83u;
}

static uint64_t pick_kernel_base(uint64_t span);

static int load_kernel_elf(void *image, uint32_t image_size, uint64_t *entry_out,
                           uint64_t *phys_base_out, uint64_t *virt_base_out,
                           uint64_t *slide_out) {
    Elf64_Ehdr *eh = (Elf64_Ehdr *)image;
    if (image_size < sizeof(*eh) || eh->e_ident[0] != 0x7F || eh->e_ident[1] != 'E' ||
        eh->e_ident[2] != 'L' || eh->e_ident[3] != 'F') return -1;
    if (eh->e_machine != EM_X86_64 || eh->e_phoff + (uint64_t)eh->e_phnum * sizeof(Elf64_Phdr) > image_size) return -1;

    Elf64_Phdr *ph = (Elf64_Phdr *)((uint8_t *)image + eh->e_phoff);
    uint64_t min = UINT64_MAX;
    uint64_t max = 0;
    for (uint16_t i = 0; i < eh->e_phnum; ++i) {
        if (ph[i].p_type != PT_LOAD) continue;
        if (ph[i].p_vaddr < min) min = ph[i].p_vaddr;
        if (ph[i].p_vaddr + ph[i].p_memsz > max) max = ph[i].p_vaddr + ph[i].p_memsz;
    }
    if (max <= min) return -1;

    uint64_t virt_base = kaslr_pick_virtual_base(max - min);
    uint64_t phys_base = pick_kernel_base(max - min);
    if (virt_base == 0 || phys_base == 0) return -1;
    uint64_t slide = virt_base - min;

    for (uint16_t i = 0; i < eh->e_phnum; ++i) {
        if (ph[i].p_type != PT_LOAD) continue;
        if (ph[i].p_offset + ph[i].p_filesz > image_size || ph[i].p_memsz < ph[i].p_filesz) return -1;
        uint64_t dest = phys_base + (ph[i].p_vaddr - min);
        memcpy((void *)(uintptr_t)dest, (uint8_t *)image + ph[i].p_offset, (size_t)ph[i].p_filesz);
        memset((void *)(uintptr_t)(dest + ph[i].p_filesz), 0, (size_t)(ph[i].p_memsz - ph[i].p_filesz));
    }

    if (eh->e_shoff != 0 && eh->e_shnum != 0) {
        Elf64_Shdr *sh = (Elf64_Shdr *)((uint8_t *)image + (uint32_t)eh->e_shoff);
        for (uint16_t i = 0; i < eh->e_shnum; ++i) {
            if (sh[i].sh_type != SHT_RELA) continue;
            Elf64_Rela *rela = (Elf64_Rela *)((uint8_t *)image + (uint32_t)sh[i].sh_offset);
            uint64_t rela_offset = 0;
            while (rela_offset + sizeof(Elf64_Rela) <= sh[i].sh_size) {
                Elf64_Rela *cur = (Elf64_Rela *)((uint8_t *)rela + (uint32_t)rela_offset);
                uint32_t type = (uint32_t)(cur->r_info & 0xFFFFFFFFu);
                if (type == R_X86_64_RELATIVE) {
                    uint64_t *target = (uint64_t *)(uintptr_t)(phys_base + (cur->r_offset - min));
                    *target = slide + (uint64_t)cur->r_addend;
                }
                rela_offset += sizeof(Elf64_Rela);
            }
        }
    }

    map_kernel_image(virt_base, phys_base, max - min);
    *entry_out = eh->e_entry + slide;
    *phys_base_out = phys_base;
    *virt_base_out = virt_base;
    *slide_out = slide;
    return 0;
}

static const E820_ENTRY *g_e820;
static uint32_t g_e820_count;

#define E820_USABLE 1u

/* Take the heap from the highest range below 4 GiB that has a comfortable size,
   or from the largest one. */
static void init_heap(void) {
    uint32_t best_base = 0, best_end = 0;
    const uint32_t enough = 64u << 20;
    for (uint32_t i = 0; i < g_e820_count; ++i) {
        uint64_t base = g_e820[i].base, end = base + g_e820[i].length;
        if (g_e820[i].type != E820_USABLE || base >= FOUR_GIB) continue;
        if (base < 0x100000u) base = 0x100000u;
        if (end >= FOUR_GIB) end = FOUR_GIB - PAGE_SIZE;
        base = (base + PAGE_SIZE - 1u) & ~(uint64_t)(PAGE_SIZE - 1u);
        end &= ~(uint64_t)(PAGE_SIZE - 1u);
        if (end <= base) continue;
        const uint32_t size = (uint32_t)(end - base), best = best_end - best_base;
        if (size >= enough ? best < enough || end > best_end : size > best) {
            best_base = (uint32_t)base;
            best_end = (uint32_t)end;
        }
    }
    g_heap_floor = best_base;
    g_heap_top = g_heap_low = best_end;
}

static uint32_t g_memory_map_count;

static void add_memory(uint32_t type, uint64_t base, uint64_t end) {
    if (end <= base || g_memory_map_count >= MEMORY_MAP_MAX) return;
    BIOS_MEMORY_DESCRIPTOR *d = &g_memory_map[g_memory_map_count++];
    memset(d, 0, sizeof(*d));
    d->Type = type;
    d->PhysicalStart = base;
    d->NumberOfPages = (end - base) >> 12;
}

/* Add base..end without the parts that other E820 entries reserve and without
   the heap, the entry after the last. */
static void add_free_memory(uint64_t base, uint64_t end, uint32_t hole) {
    for (; hole <= g_e820_count && base < end; ++hole) {
        uint64_t from = g_heap_low, to = g_heap_top;
        if (hole < g_e820_count) {
            if (g_e820[hole].type == E820_USABLE || g_e820[hole].length == 0u) continue;
            from = g_e820[hole].base & ~(uint64_t)(PAGE_SIZE - 1u);
            to = (g_e820[hole].base + g_e820[hole].length + PAGE_SIZE - 1u) &
                 ~(uint64_t)(PAGE_SIZE - 1u);
        }
        if (to <= base || from >= end) continue;
        if (from > base) add_free_memory(base, from, hole + 1u);
        base = to;
    }
    add_memory(EFI_CONVENTIONAL_MEMORY, base, end);
}

static void build_memory_map(BOOT_INFO *bi) {
    g_memory_map_count = 0;
    add_memory(EFI_LOADER_DATA_MEMORY, g_heap_low, g_heap_top);
    for (uint32_t i = 0; i < g_e820_count; ++i) {
        const uint64_t base = g_e820[i].base, end = base + g_e820[i].length;
        if (g_e820[i].type == E820_USABLE) {
            add_free_memory((base + PAGE_SIZE - 1u) & ~(uint64_t)(PAGE_SIZE - 1u),
                            end & ~(uint64_t)(PAGE_SIZE - 1u), 0);
        } else {
            add_memory(EFI_RESERVED_MEMORY_TYPE, base & ~(uint64_t)(PAGE_SIZE - 1u),
                       (end + PAGE_SIZE - 1u) & ~(uint64_t)(PAGE_SIZE - 1u));
        }
    }

    bi->MemoryMap = (uint32_t)(uintptr_t)g_memory_map;
    bi->MemoryMapSize = g_memory_map_count * sizeof(BIOS_MEMORY_DESCRIPTOR);
    bi->MemoryMapDescriptorSize = sizeof(BIOS_MEMORY_DESCRIPTOR);
    bi->MemoryMapDescriptorVersion = 1;
}

static uint32_t image_slots(const BIOS_MEMORY_DESCRIPTOR *d, uint64_t low, uint64_t high,
                            uint64_t span, uint64_t *first) {
    if (d->Type != EFI_CONVENTIONAL_MEMORY) return 0;
    uint64_t start = d->PhysicalStart, end = start + (d->NumberOfPages << 12);
    if (start < low) start = low;
    if (end > high) end = high;
    start = (start + KASLR_IMAGE_ALIGN - 1u) & ~(KASLR_IMAGE_ALIGN - 1u);
    if (end < start || end - start < span) return 0;
    *first = start;
    return (uint32_t)((end - start - span) >> 21) + 1u;
}

/* A random place in free RAM for the kernel image, 0 if there is none. The
   ranges are those of the UEFI boot manager. */
static uint64_t pick_kernel_base(uint64_t span) {
    static const struct { uint32_t low; uint64_t high; } ranges[] = {
        { 0x18000000u, 0x7FE00000ULL },
        { 0x18000000u, FOUR_GIB },
        { 0x01000000u, FOUR_GIB },
    };
    span = (span + KASLR_IMAGE_ALIGN - 1u) & ~(KASLR_IMAGE_ALIGN - 1u);
    for (uint32_t r = 0; r < sizeof(ranges) / sizeof(ranges[0]); ++r) {
        uint64_t first = 0;
        uint32_t slots = 0;
        for (uint32_t i = 0; i < g_memory_map_count; ++i)
            slots += image_slots(&g_memory_map[i], ranges[r].low, ranges[r].high, span, &first);
        if (slots == 0) continue;
        uint32_t pick = (uint32_t)kaslr_random_below(slots);
        for (uint32_t i = 0; i < g_memory_map_count; ++i) {
            uint32_t here = image_slots(&g_memory_map[i], ranges[r].low, ranges[r].high,
                                        span, &first);
            if (pick < here) return first + (uint64_t)pick * KASLR_IMAGE_ALIGN;
            pick -= here;
        }
    }
    return 0;
}

/* Identity-map the first 4 GiB and all RAM, and the kernel image in the last
   512 GiB. The kernel uses these tables until it has its own. */
static uint32_t build_page_tables(void) {
    uint64_t top = FOUR_GIB;
    for (uint32_t i = 0; i < g_e820_count; ++i) {
        const uint64_t end = g_e820[i].base + g_e820[i].length;
        if (g_e820[i].type == E820_USABLE && end > top) top = end;
    }
    uint32_t gigabytes = (uint32_t)((top + 0x3FFFFFFFu) >> 30);
    if (gigabytes > 512u) gigabytes = 512u;

    uint64_t *tables = bios_malloc((2u + gigabytes) * PAGE_SIZE);
    if (!tables) return 0;
    uint64_t *pml4 = tables, *pdpt = tables + 512, *pd = tables + 1024;
    memset(tables, 0, 2u * PAGE_SIZE);
    pml4[0] = (uint32_t)(uintptr_t)pdpt | 3u;
    pml4[511] = (uint32_t)(uintptr_t)g_kernel_pdpt | 3u;
    for (uint32_t g = 0; g < gigabytes; ++g)
        pdpt[g] = (uint32_t)(uintptr_t)(pd + g * 512u) | 3u;
    for (uint32_t i = 0; i < gigabytes * 512u; ++i)
        pd[i] = ((uint64_t)i << 21) | 0x83u;
    return (uint32_t)(uintptr_t)pml4;
}

static int cpu_has_long_mode(void) {
    uint32_t eax = 0x80000000u, ebx, ecx, edx;
    __asm__ volatile("cpuid" : "+a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx));
    if (eax < 0x80000001u) return 0;
    eax = 0x80000001u;
    __asm__ volatile("cpuid" : "+a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx));
    return (edx & (1u << 29)) != 0u;
}

static void on_driver_found(BIOS_FAT32 *fs, const char *name, FAT32_DIR_ENTRY *entry) {
    if (entry->Attr & 0x10u) return;
    int len = 0; while (name[len]) len++;
    if (len < 4) return;
    if (!(name[len-4] == '.' && (name[len-3] == 'E' || name[len-3] == 'e') &&
          (name[len-2] == 'L' || name[len-2] == 'l') && (name[len-1] == 'F' || name[len-1] == 'f'))) {
        return;
    }

    if (g_boot_info.LoadedFileCount >= MAX_LOADED_FILES) return;
    
    uint32_t size = entry->FileSize;
    void *buffer = bios_malloc(size);
    if (!buffer) return;
    
    if (fat32_read_entry_to(fs, entry, buffer) == 0) {
        UINTN idx = g_boot_info.LoadedFileCount++;
        int p = 0;
        for (; name[p] && p < LOADED_FILE_NAME_MAX - 1; p++) {
            g_boot_info.LoadedFiles[idx].Name[p] = name[p];
        }
        g_boot_info.LoadedFiles[idx].Name[p] = 0;
        g_boot_info.LoadedFiles[idx].PhysAddr = (EFI_PHYSICAL_ADDRESS)(uintptr_t)buffer;
        g_boot_info.LoadedFiles[idx].Size = size;
    }
}

#pragma pack(push, 1)
typedef struct {
    uint16_t bfType;
    uint32_t bfSize;
    uint16_t bfReserved1;
    uint16_t bfReserved2;
    uint32_t bfOffBits;
} BMP_FILE_HEADER;

typedef struct {
    uint32_t biSize;
    int32_t  biWidth;
    int32_t  biHeight;
    uint16_t biPlanes;
    uint16_t biBitCount;
    uint32_t biCompression;
    uint32_t biSizeImage;
    int32_t  biXPelsPerMeter;
    int32_t  biYPelsPerMeter;
    uint32_t biClrUsed;
    uint32_t biClrImportant;
} BMP_INFO_HEADER;
#pragma pack(pop)

static void FillScreen(uint32_t Color) {
    if (!g_boot_info.FrameBufferBase) return;
    uint32_t *FrameBuffer = (uint32_t *)(uintptr_t)g_boot_info.FrameBufferBase;
    uint32_t Width = g_boot_info.HorizontalResolution;
    uint32_t Height = g_boot_info.VerticalResolution;
    uint32_t Pitch = g_boot_info.PixelsPerScanLine;
    for (uint32_t y = 0; y < Height; y++)
        for (uint32_t x = 0; x < Width; x++)
            FrameBuffer[y * Pitch + x] = Color;
}

static void DrawBMPBuffer(const void *Buffer, uint32_t Size, uint32_t Background) {
    if (!g_boot_info.FrameBufferBase || !Buffer) return;
    if (Size < sizeof(BMP_FILE_HEADER) + sizeof(BMP_INFO_HEADER)) return;

    const BMP_FILE_HEADER *FileHdr = (const BMP_FILE_HEADER *)Buffer;
    const BMP_INFO_HEADER *InfoHdr =
        (const BMP_INFO_HEADER *)((const uint8_t *)Buffer + sizeof(BMP_FILE_HEADER));
    if (FileHdr->bfType != 0x4D42) return;

    int32_t  heightSigned = InfoHdr->biHeight;
    uint32_t bpp          = InfoHdr->biBitCount;
    if (InfoHdr->biWidth <= 0 || heightSigned == 0) return;
    if (bpp != 24 && bpp != 32) return;

    uint32_t width   = (uint32_t)InfoHdr->biWidth;
    uint32_t height  = (heightSigned > 0) ? (uint32_t)heightSigned : (uint32_t)(-(int64_t)heightSigned);
    int      TopDown = (heightSigned < 0);
    uint32_t Bpp     = bpp / 8;
    uint64_t RowSize = ((uint64_t)width * Bpp + 3) & ~(uint64_t)3;

    if (FileHdr->bfOffBits > Size ||
        RowSize * height > (uint64_t)(Size - FileHdr->bfOffBits))
        return;
    const uint8_t *PixelData = (const uint8_t *)Buffer + FileHdr->bfOffBits;

    uint32_t ScreenWidth  = g_boot_info.HorizontalResolution;
    uint32_t ScreenHeight = g_boot_info.VerticalResolution;
    uint32_t DrawW = (width  < ScreenWidth)  ? width  : ScreenWidth;
    uint32_t DrawH = (height < ScreenHeight) ? height : ScreenHeight;
    uint32_t DstX  = (ScreenWidth  - DrawW) / 2;
    uint32_t DstY  = (ScreenHeight - DrawH) / 2;
    uint32_t SrcX  = (width  - DrawW) / 2;
    uint32_t SrcY  = (height - DrawH) / 2;

    uint32_t *FrameBuffer = (uint32_t *)(uintptr_t)g_boot_info.FrameBufferBase;
    uint32_t  Pitch       = g_boot_info.PixelsPerScanLine;

    const uint32_t bgR = (Background >> 16) & 0xFF;
    const uint32_t bgG = (Background >> 8)  & 0xFF;
    const uint32_t bgB =  Background        & 0xFF;

    for (uint32_t r = 0; r < DrawH; r++) {
        uint32_t y    = SrcY + r;
        uint32_t srcY = TopDown ? y : (height - 1 - y);
        const uint8_t *Src = PixelData + (uintptr_t)(srcY * RowSize) + (uintptr_t)SrcX * Bpp;
        uint32_t *Dst = FrameBuffer + (uintptr_t)(DstY + r) * Pitch + DstX;

        if (Bpp == 3) {
            for (uint32_t x = 0; x < DrawW; x++, Src += 3)
                Dst[x] = 0xFF000000u | ((uint32_t)Src[2] << 16) | ((uint32_t)Src[1] << 8) | Src[0];
        } else {
            for (uint32_t x = 0; x < DrawW; x++, Src += 4) {
                uint32_t a = Src[3];
                if (a == 0) continue;
                uint32_t cr = Src[2], cg = Src[1], cb = Src[0];
                if (a != 0xFF) {
                    uint32_t ia = 255 - a;
                    cr = (cr * a + bgR * ia) / 255;
                    cg = (cg * a + bgG * ia) / 255;
                    cb = (cb * a + bgB * ia) / 255;
                }
                Dst[x] = 0xFF000000u | (cr << 16) | (cg << 8) | cb;
            }
        }
    }
}

typedef struct {
    char     signature[8];
    uint8_t  checksum;
    char     oem_id[6];
    uint8_t  revision;
    uint32_t rsdt_address;
} __attribute__((packed)) BIOS_RSDP_V1;

typedef struct {
    BIOS_RSDP_V1 v1;
    uint32_t     length;
    uint64_t     xsdt_address;
    uint8_t      extended_checksum;
    uint8_t      reserved[3];
} __attribute__((packed)) BIOS_RSDP_V2;

static int bios_phys_fits(uint64_t addr, uint64_t size) {
    uint64_t end = addr + size;
    if (addr == 0 || end < addr) {
        return 0;
    }
    return end <= 0x100000000ULL;
}

static int bios_get_rsdp_info(uint32_t addr, uint8_t *rev_out, uint32_t *len_out) {
    if (!bios_phys_fits(addr, sizeof(BIOS_RSDP_V1))) {
        return 0;
    }

    const BIOS_RSDP_V1 *v1 = (const BIOS_RSDP_V1 *)(uintptr_t)addr;
    if (memcmp(v1->signature, "RSD PTR ", 8) != 0) {
        return 0;
    }
    if (bgrt_checksum8(v1, (uint32_t)sizeof(*v1)) != 0) {
        return 0;
    }

    uint8_t  rev = v1->revision;
    uint32_t len = (uint32_t)sizeof(*v1);
    if (rev >= 2 && bios_phys_fits(addr, sizeof(BIOS_RSDP_V2))) {
        const BIOS_RSDP_V2 *v2 = (const BIOS_RSDP_V2 *)(uintptr_t)addr;
        if (v2->length >= sizeof(*v2) && v2->length <= 64u &&
            bios_phys_fits(addr, v2->length) &&
            bgrt_checksum8(v2, v2->length) == 0) {
            len = v2->length;
        }
    }

    if (rev_out != NULL) *rev_out = rev;
    if (len_out != NULL) *len_out = len;
    return 1;
}

static uint32_t bios_scan_rsdp_range(uint32_t start, uint32_t length) {
    for (uint32_t off = 0; off + (uint32_t)sizeof(BIOS_RSDP_V1) <= length; off += 16u) {
        uint32_t addr = start + off;
        if (bios_get_rsdp_info(addr, NULL, NULL)) {
            return addr;
        }
    }
    return 0;
}

static uint32_t bios_scan_rsdp(void) {
    uint16_t ebda_seg = *(const volatile uint16_t *)(uintptr_t)0x40Eu;
    uint32_t ebda = (uint32_t)ebda_seg << 4;
    if (ebda >= 0x80000u && ebda < 0xA0000u) {
        uint32_t found = bios_scan_rsdp_range(ebda, 1024u);
        if (found != 0) {
            return found;
        }
    }
    return bios_scan_rsdp_range(0xE0000u, 0x20000u);
}

static const BGRT_TABLE *bios_find_bgrt_table(uint32_t rsdp_addr) {
    uint8_t  rev = 0;
    uint32_t len = 0;
    if (!bios_get_rsdp_info(rsdp_addr, &rev, &len)) {
        return NULL;
    }
    (void)len;

    const BIOS_RSDP_V1 *v1 = (const BIOS_RSDP_V1 *)(uintptr_t)rsdp_addr;
    int      use_xsdt = 0;
    uint64_t root_addr = (uint64_t)v1->rsdt_address;

    if (rev >= 2 && bios_phys_fits(rsdp_addr, sizeof(BIOS_RSDP_V2))) {
        const BIOS_RSDP_V2 *v2 = (const BIOS_RSDP_V2 *)(uintptr_t)rsdp_addr;
        if (v2->length >= sizeof(*v2) && v2->length <= 64u &&
            bios_phys_fits(rsdp_addr, v2->length) &&
            bgrt_checksum8(v2, v2->length) == 0 &&
            v2->xsdt_address != 0) {
            root_addr = v2->xsdt_address;
            use_xsdt = 1;
        }
    }

    if (!bios_phys_fits(root_addr, sizeof(BGRT_SDT_HEADER))) {
        return NULL;
    }
    const BGRT_SDT_HEADER *root = (const BGRT_SDT_HEADER *)(uintptr_t)root_addr;
    if (root->Signature[0] != (use_xsdt ? 'X' : 'R') ||
        root->Signature[1] != 'S' ||
        root->Signature[2] != 'D' ||
        root->Signature[3] != 'T') {
        return NULL;
    }
    if (root->Length < sizeof(BGRT_SDT_HEADER) ||
        root->Length > 0x01000000u ||
        !bios_phys_fits(root_addr, root->Length) ||
        bgrt_checksum8(root, root->Length) != 0) {
        return NULL;
    }

    uint32_t entry_bytes = root->Length - (uint32_t)sizeof(BGRT_SDT_HEADER);
    uint32_t entry_size = use_xsdt ? 8u : 4u;
    uint32_t entry_count = entry_bytes / entry_size;
    const uint8_t *entries = (const uint8_t *)root + sizeof(BGRT_SDT_HEADER);
    for (uint32_t i = 0; i < entry_count; ++i) {
        const uint8_t *entry = entries + (uintptr_t)i * entry_size;
        uint64_t table_addr = use_xsdt ? bgrt_le64(entry)
                                       : (uint64_t)bgrt_le32(entry);
        if (!bios_phys_fits(table_addr, sizeof(BGRT_TABLE))) {
            continue;
        }
        const BGRT_TABLE *table = (const BGRT_TABLE *)(uintptr_t)table_addr;
        uint32_t tlen = bgrt_le32((const uint8_t *)table + 4);
        if (tlen < sizeof(BGRT_TABLE) || tlen > 4096u ||
            !bios_phys_fits(table_addr, tlen)) {
            continue;
        }
        if (!bgrt_table_is_valid(table)) {
            continue;
        }
        return table;
    }
    return NULL;
}

static int DrawBgrtImage(const BGRT_TABLE *table, uint32_t Background) {
    (void)Background;
    if (!g_boot_info.FrameBufferBase || table == NULL) {
        return 0;
    }
    if (!bgrt_table_is_valid(table)) {
        return 0;
    }
    const uint8_t *table_raw = (const uint8_t *)table;
    if (table_raw[39] != BGRT_IMAGE_TYPE_BITMAP) {
        return 0;
    }

    uint64_t image_addr = bgrt_table_image_address(table);
    if (!bios_phys_fits(image_addr, sizeof(BGRT_BITMAP_HEADER))) {
        return 0;
    }
    bgrt_bitmap_info_t info;
    if (!bgrt_parse_bitmap_header((const void *)(uintptr_t)image_addr, &info)) {
        return 0;
    }
    if (!bios_phys_fits(image_addr, info.total_size)) {
        return 0;
    }
    if (!bgrt_parse_bitmap((const void *)(uintptr_t)image_addr,
                           info.total_size, &info)) {
        return 0;
    }

    uint32_t screen_w = g_boot_info.HorizontalResolution;
    uint32_t screen_h = g_boot_info.VerticalResolution;
    if (screen_w == 0u || screen_h == 0u) {
        return 0;
    }
    uint32_t offset_x = bgrt_table_image_offset_x(table);
    uint32_t offset_y = bgrt_table_image_offset_y(table);
    if (offset_x >= screen_w || offset_y >= screen_h) {
        return 1;
    }

    uint32_t draw_w = (info.width < screen_w - offset_x) ? info.width
                                                         : (screen_w - offset_x);
    uint32_t draw_h = (info.height < screen_h - offset_y) ? info.height
                                                          : (screen_h - offset_y);
    if (draw_w == 0u || draw_h == 0u) {
        return 1;
    }

    uint32_t *frame_buffer = (uint32_t *)(uintptr_t)g_boot_info.FrameBufferBase;
    uint32_t pitch = g_boot_info.PixelsPerScanLine;
    uint32_t bpp = info.bytes_per_pixel;

    for (uint32_t r = 0; r < draw_h; ++r) {
        uint32_t src_y = info.top_down ? r : (info.height - 1u - r);
        const uint8_t *src = info.pixels + (uintptr_t)((uint64_t)src_y * info.row_size);
        uint32_t *dst = frame_buffer +
            (uintptr_t)((uint64_t)(offset_y + r) * pitch + offset_x);
        if (bpp == 3u) {
            for (uint32_t x = 0; x < draw_w; ++x, src += 3) {
                dst[x] = 0xFF000000u |
                         ((uint32_t)src[2] << 16) |
                         ((uint32_t)src[1] << 8) |
                         (uint32_t)src[0];
            }
        } else {
            for (uint32_t x = 0; x < draw_w; ++x, src += 4) {
                dst[x] = 0xFF000000u |
                         ((uint32_t)src[2] << 16) |
                         ((uint32_t)src[1] << 8) |
                         (uint32_t)src[0];
            }
        }
    }
    return 1;
}

#define BOOT_TEXT_GREY 160u

typedef struct {
    uint8_t *Bitmap;
    int      X0, Y0, W, H;
    int      Ready;
} BOOT_GLYPH_CACHE;

static void DrawTextGraySmallCenterBottom(const char *Text, void *FontBuffer, uint32_t FontSize,
                                          uint32_t Background) {
    if (!FontBuffer || FontSize == 0 || !Text || !Text[0] || !g_boot_info.FrameBufferBase) return;

    stbtt_fontinfo font;
    if (!stbtt_InitFont(&font, (unsigned char *)FontBuffer, stbtt_GetFontOffsetForIndex((unsigned char *)FontBuffer, 0))) {
        return;
    }

    float scale = stbtt_ScaleForPixelHeight(&font, 26.0f);

    enum { MAX_CHARS = 256 };
    int Glyph[MAX_CHARS];
    int PenX[MAX_CHARS];
    int Count = 0;
    int Pen = 0;
    int MinX = 0x7FFFFFFF, MinY = 0x7FFFFFFF, MaxX = -0x7FFFFFFF, MaxY = -0x7FFFFFFF;

    for (int i = 0; Text[i] && Count < MAX_CHARS; i++, Count++) {
        int g = stbtt_FindGlyphIndex(&font, (unsigned char)Text[i]);
        int advance, lsb, x0, y0, x1, y1;
        stbtt_GetGlyphHMetrics(&font, g, &advance, &lsb);
        stbtt_GetGlyphBitmapBox(&font, g, scale, scale, &x0, &y0, &x1, &y1);
        Glyph[Count] = g;
        PenX[Count]  = Pen;
        if (x1 > x0 && y1 > y0) {
            if (Pen + x0 < MinX) MinX = Pen + x0;
            if (Pen + x1 > MaxX) MaxX = Pen + x1;
            if (y0 < MinY) MinY = y0;
            if (y1 > MaxY) MaxY = y1;
        }
        Pen += (int)(advance * scale);
        if (Text[i + 1]) {
            int g2 = stbtt_FindGlyphIndex(&font, (unsigned char)Text[i + 1]);
            Pen += (int)(stbtt_GetGlyphKernAdvance(&font, g, g2) * scale);
        }
    }
    if (MaxX <= MinX || MaxY <= MinY) return;

    int BoxW = MaxX - MinX;
    int BoxH = MaxY - MinY;

    uint32_t ScreenWidth  = g_boot_info.HorizontalResolution;
    uint32_t ScreenHeight = g_boot_info.VerticalResolution;
    uint32_t Pitch        = g_boot_info.PixelsPerScanLine;
    uint32_t *FrameBuffer = (uint32_t *)(uintptr_t)g_boot_info.FrameBufferBase;

    int BaseX = ((int)ScreenWidth - Pen) / 2;
    int BaseY = (int)ScreenHeight - 40;

    int ScrX0 = BaseX + MinX, ScrY0 = BaseY + MinY;
    int ScrX1 = ScrX0 + BoxW, ScrY1 = ScrY0 + BoxH;
    int ClipX0 = ScrX0 < 0 ? 0 : ScrX0;
    int ClipY0 = ScrY0 < 0 ? 0 : ScrY0;
    int ClipX1 = ScrX1 > (int)ScreenWidth  ? (int)ScreenWidth  : ScrX1;
    int ClipY1 = ScrY1 > (int)ScreenHeight ? (int)ScreenHeight : ScrY1;
    if (ClipX1 <= ClipX0 || ClipY1 <= ClipY0) return;

    size_t CovBytes = (size_t)BoxW * (size_t)BoxH;
    uint8_t *Cov = bios_malloc(CovBytes);
    if (!Cov) return;
    for (size_t k = 0; k < CovBytes; k++) Cov[k] = 0;

    BOOT_GLYPH_CACHE Cache[128];
    for (int c = 0; c < 128; c++) { Cache[c].Bitmap = NULL; Cache[c].Ready = 0; }

    for (int i = 0; i < Count; i++) {
        unsigned char ch = (unsigned char)Text[i];
        BOOT_GLYPH_CACHE  Tmp = {0};
        BOOT_GLYPH_CACHE *G   = (ch < 128) ? &Cache[ch] : &Tmp;

        if (!G->Ready) {
            int x0, y0, x1, y1;
            stbtt_GetGlyphBitmapBox(&font, Glyph[i], scale, scale, &x0, &y0, &x1, &y1);
            G->X0 = x0; G->Y0 = y0; G->W = x1 - x0; G->H = y1 - y0;
            G->Ready = 1;
            G->Bitmap = (G->W > 0 && G->H > 0) ? bios_malloc((size_t)(G->W * G->H)) : NULL;
            if (G->Bitmap)
                stbtt_MakeGlyphBitmap(&font, G->Bitmap, G->W, G->H, G->W, scale, scale, Glyph[i]);
        }
        if (G->Bitmap) {
            int ox = PenX[i] + G->X0 - MinX;
            int oy = G->Y0 - MinY;
            for (int yy = 0; yy < G->H; yy++) {
                const uint8_t *Src = G->Bitmap + yy * G->W;
                uint8_t       *Dst = Cov + (oy + yy) * BoxW + ox;
                for (int xx = 0; xx < G->W; xx++)
                    if (Src[xx] > Dst[xx]) Dst[xx] = Src[xx];
            }
        }
        if (G == &Tmp) bios_free(Tmp.Bitmap);
    }
    for (int c = 0; c < 128; c++) bios_free(Cache[c].Bitmap);

    uint32_t Lut[256];
    {
        uint32_t bgR = (Background >> 16) & 0xFF;
        uint32_t bgG = (Background >> 8)  & 0xFF;
        uint32_t bgB =  Background        & 0xFF;
        for (uint32_t a = 0; a < 256; a++) {
            uint32_t ia = 255 - a;
            uint32_t r = (BOOT_TEXT_GREY * a + bgR * ia) / 255;
            uint32_t g = (BOOT_TEXT_GREY * a + bgG * ia) / 255;
            uint32_t b = (BOOT_TEXT_GREY * a + bgB * ia) / 255;
            Lut[a] = 0xFF000000u | (r << 16) | (g << 8) | b;
        }
    }

    for (int y = ClipY0; y < ClipY1; y++) {
        const uint8_t *Row = Cov + (y - ScrY0) * BoxW + (ClipX0 - ScrX0);
        uint32_t      *Dst = FrameBuffer + (uintptr_t)y * Pitch + (uint32_t)ClipX0;
        for (int x = ClipX0; x < ClipX1; x++)
            *Dst++ = Lut[*Row++];
    }
    bios_free(Cov);
}

typedef void (*iso_dir_callback)(BIOS_ISO9660 *fs, const char *name, uint32_t lba, uint32_t size, int is_dir);

static int iso_iterate_directory(BIOS_ISO9660 *fs, uint32_t dir_lba, uint32_t dir_size, iso_dir_callback cb) {
    uint32_t sectors = (dir_size + ISO_SECTOR_SIZE - 1) / ISO_SECTOR_SIZE;
    for (uint32_t s = 0; s < sectors; ++s) {
        for (int b = 0; b < 4; ++b) {
            if (read_absolute(fs->iso.boot_drive, (uint64_t)dir_lba * 4 + s * 4 + b, g_sector + b * 512) != 0) return -1;
        }
        
        uint8_t *ptr = g_sector;
        while (ptr < g_sector + ISO_SECTOR_SIZE && *ptr != 0) {
            ISO9660_DIR_RECORD *rec = (ISO9660_DIR_RECORD *)ptr;
            if (rec->length == 0 || ptr + rec->length > g_sector + ISO_SECTOR_SIZE) break;
            if (rec->name_length > 0 && rec->name[0] != 0 && rec->name[0] != 1) {
                char entry_name[256];
                iso_get_record_name(rec, ptr + rec->length, entry_name, sizeof(entry_name));

                cb(fs, entry_name, rec->extent_lba_le, rec->data_length_le, (rec->flags & 2) != 0);
            }
            ptr += rec->length;
        }
    }
    return 0;
}

static void on_driver_found_iso(BIOS_ISO9660 *fs, const char *name, uint32_t lba, uint32_t size, int is_dir) {
    if (is_dir) return;
    int len = 0; while (name[len]) len++;
    if (len < 4) return;
    if (!(name[len-4] == '.' && (name[len-3] == 'E' || name[len-3] == 'e') &&
          (name[len-2] == 'L' || name[len-2] == 'l') && (name[len-1] == 'F' || name[len-1] == 'f'))) {
        return;
    }

    if (g_boot_info.LoadedFileCount >= MAX_LOADED_FILES) return;
    
    void *buffer = bios_malloc(size);
    if (!buffer) return;
    
    uint8_t *dst = (uint8_t *)buffer;
    uint32_t remaining = size;
    uint32_t cur_lba = lba;
    
    while (remaining > 0) {
        uint8_t temp[ISO_SECTOR_SIZE];
        for (int b = 0; b < 4; ++b) {
            if (read_absolute(fs->iso.boot_drive, (uint64_t)cur_lba * 4 + b, temp + b * 512) != 0) return;
        }
        uint32_t copy = (remaining < ISO_SECTOR_SIZE) ? remaining : ISO_SECTOR_SIZE;
        memcpy(dst, temp, copy);
        dst += copy;
        remaining -= copy;
        cur_lba++;
    }

    UINTN idx = g_boot_info.LoadedFileCount++;
    int p = 0;
    for (; name[p] && p < LOADED_FILE_NAME_MAX - 1; p++) {
        g_boot_info.LoadedFiles[idx].Name[p] = name[p];
    }
    g_boot_info.LoadedFiles[idx].Name[p] = 0;
    g_boot_info.LoadedFiles[idx].PhysAddr = (EFI_PHYSICAL_ADDRESS)(uintptr_t)buffer;
    g_boot_info.LoadedFiles[idx].Size = size;
}


static BIOS_FAT32 g_fat32;
static BIOS_ISO9660 g_iso;
static int g_is_iso;

/* Read a whole file of the boot volume into new memory. */
static void *load_file(const char *path, uint32_t *size_out) {
    void *buffer = NULL;
    if (g_is_iso) {
        uint32_t lba, size;
        if (iso_find_path(&g_iso, path, &lba, &size) != 0) return NULL;
        buffer = bios_malloc(size);
        if (!buffer || iso_read_file_to(&g_iso, path, buffer, size_out) != 0) return NULL;
    } else {
        FAT32_DIR_ENTRY entry;
        if (fat32_find_path(&g_fat32, path, &entry) != 0 || (entry.Attr & 0x10u)) return NULL;
        buffer = bios_malloc(entry.FileSize);
        if (!buffer || fat32_read_entry_to(&g_fat32, &entry, buffer) != 0) return NULL;
        *size_out = entry.FileSize;
    }
    return buffer;
}

static void load_drivers(void) {
    if (g_is_iso) {
        uint32_t lba, size;
        if (iso_find_path(&g_iso, "/Kernel/Driver", &lba, &size) == 0)
            iso_iterate_directory(&g_iso, lba, size, on_driver_found_iso);
    } else {
        FAT32_DIR_ENTRY dir;
        if (fat32_find_path(&g_fat32, "/Kernel/Driver", &dir) == 0 && (dir.Attr & 0x10u))
            fat32_iterate_directory(&g_fat32, entry_cluster(&dir), on_driver_found);
    }
}

void bootmanager_bios_main(BIOS_BOOT_PARAMS *params) {
    if (!params || params->signature != BIOS_BOOT_PARAMS_SIGNATURE) {
        bios_fail("bad boot parameters");
    }
    if (!cpu_has_long_mode()) {
        bios_fail("this CPU has no 64-bit mode");
    }

    g_bios_read_sectors = (bios_read_sectors_fn)params->read_sectors_ptr;
    g_e820 = (const E820_ENTRY *)(uintptr_t)(uint32_t)params->e820_map;
    g_e820_count = params->e820_count;
    init_heap();
    if (g_heap_top == 0) {
        bios_fail("the BIOS reports no usable memory");
    }

    if (fat32_init(&g_fat32, params) != 0) {
        if (iso_init(&g_iso, params->boot_drive) != 0) {
            bios_fail("no FAT32 boot partition");
        }
        g_is_iso = 1;
    }

    uint32_t kernel_size = 0;
    void *kernel = load_file("/Kernel/Kernel_Main.ELF", &kernel_size);
    if (!kernel) {
        bios_fail("cannot read /Kernel/Kernel_Main.ELF");
    }

    g_boot_info.KaslrEnabled = 1;
    g_boot_info.FrameBufferBase = params->framebuffer_base;
    g_boot_info.FrameBufferSize = params->framebuffer_size;
    g_boot_info.HorizontalResolution = params->horizontal_resolution;
    g_boot_info.VerticalResolution = params->vertical_resolution;
    g_boot_info.PixelsPerScanLine = params->pixels_per_scan_line;
    g_boot_info.PartitionStartLBA = g_is_iso ? 0 : g_fat32.partition_lba;

    uint32_t rsdp_addr = bios_scan_rsdp();
    uint8_t  rsdp_rev = 0;
    uint32_t rsdp_len = 0;
    if (rsdp_addr != 0) {
        (void)bios_get_rsdp_info(rsdp_addr, &rsdp_rev, &rsdp_len);
    }
    g_boot_info.AcpiRsdpAddress = rsdp_addr;
    g_boot_info.AcpiRsdpSize = rsdp_len;
    g_boot_info.AcpiRsdpRevision = rsdp_rev;

    /* int 13h does not say which kind of controller the disk is on, so the
       kernel looks for the volume on all of them. */
    g_boot_info.BootDriveType = BOOT_DRIVE_TYPE_UNKNOWN;

    const uint32_t BootBackground = 0x000000;
    FillScreen(BootBackground);

    const BGRT_TABLE *bgrt_table =
        (rsdp_addr != 0) ? bios_find_bgrt_table(rsdp_addr) : NULL;
    if (!DrawBgrtImage(bgrt_table, BootBackground)) {
        uint32_t size = 0;
        void *logo = load_file("/BootManager/Resource/Images/BootLogo.bmp", &size);
        DrawBMPBuffer(logo, size, BootBackground);
    }

    uint32_t font_size = 0;
    void *font = load_file("/BootManager/Resource/Fonts/NotoSansJP-Regular.ttf", &font_size);
    if (font) {
        g_boot_info.FontDataAddress = (uint32_t)(uintptr_t)font;
        g_boot_info.FontDataSize = font_size;
        DrawTextGraySmallCenterBottom("CPU: Unknown | Maker: Unknown | Model: Unknown",
                                      font, font_size, BootBackground);
    }

    load_drivers();

    /* The last allocation: the memory map and the place of the kernel image
       depend on what the heap covers. */
    const uint32_t pml4 = build_page_tables();
    if (pml4 == 0) {
        bios_fail("not enough memory");
    }
    build_memory_map(&g_boot_info);

    uint64_t entry = 0;
    if (load_kernel_elf(kernel, kernel_size, &entry, &g_boot_info.KernelPhysBase,
                        &g_boot_info.KernelVirtBase, &g_boot_info.KernelSlide) != 0) {
        bios_fail("cannot load the kernel image");
    }

    ((bios_enter_kernel_fn)params->enter_kernel_ptr)(
        entry, (uint32_t)(uintptr_t)&g_boot_info, pml4);
}
