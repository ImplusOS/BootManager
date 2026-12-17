#ifndef IMPLUSOS_BOOT_BGRT_H
#define IMPLUSOS_BOOT_BGRT_H

#include <stdint.h>
#include <stddef.h>

/*
 * ACPI BGRT (Boot Graphics Resource Table), ACPI 6.x section 5.2.23.
 *
 * The table describes the bitmap the firmware displayed during POST. The
 * image itself starts with a BITMAPINFOHEADER (a DIB with no 14-byte BMP file
 * header), is uncompressed 24-bpp BGR or 32-bpp BGRX, and its top-left
 * corner is placed at (ImageOffsetX, ImageOffsetY) relative to the screen.
 */

typedef struct {
    uint8_t  Signature[4];
    uint32_t Length;
    uint8_t  Revision;
    uint8_t  Checksum;
    uint8_t  OemId[6];
    uint8_t  OemTableId[8];
    uint32_t OemRevision;
    uint32_t CreatorId;
    uint32_t CreatorRevision;
    uint16_t Version;
    uint8_t  Status;
    uint8_t  ImageType;
    uint64_t ImageAddress;
    uint32_t ImageOffsetX;
    uint32_t ImageOffsetY;
} __attribute__((packed)) BGRT_TABLE;

typedef struct {
    uint8_t  Signature[4];
    uint32_t Length;
    uint8_t  Revision;
    uint8_t  Checksum;
    uint8_t  OemId[6];
    uint8_t  OemTableId[8];
    uint32_t OemRevision;
    uint32_t CreatorId;
    uint32_t CreatorRevision;
} __attribute__((packed)) BGRT_SDT_HEADER;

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
} __attribute__((packed)) BGRT_BITMAP_HEADER;

#define BGRT_STATUS_DISPLAYED   0x01u
#define BGRT_IMAGE_TYPE_BITMAP  0x00u
#define BGRT_BITMAP_BI_RGB      0x00u

/* Reject absurd firmware images before mapping/allocating for them. */
#define BGRT_MAX_IMAGE_BYTES    (64ULL * 1024ULL * 1024ULL)
#define BGRT_MAX_DIMENSION      16384u
#define BGRT_MAX_HEADER_BYTES   1024u

typedef struct {
    uint32_t width;
    uint32_t height;
    uint32_t header_size;
    uint32_t bit_count;
    uint32_t bytes_per_pixel;
    uint64_t row_size;
    uint64_t total_size;
    uint8_t  top_down;
    const uint8_t *pixels;
} bgrt_bitmap_info_t;

static inline uint16_t bgrt_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t bgrt_le32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static inline uint64_t bgrt_le64(const uint8_t *p)
{
    return (uint64_t)bgrt_le32(p) |
           ((uint64_t)bgrt_le32(p + 4) << 32);
}

static inline uint8_t bgrt_checksum8(const void *data, uint32_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t sum = 0;
    if (p == NULL) {
        return 0xFFu;
    }
    for (uint32_t i = 0; i < len; ++i) {
        sum += p[i];
    }
    return (uint8_t)(sum & 0xFFu);
}

static inline int bgrt_table_is_valid(const BGRT_TABLE *table)
{
    if (table == NULL) {
        return 0;
    }
    if (table->Signature[0] != 'B' || table->Signature[1] != 'G' ||
        table->Signature[2] != 'R' || table->Signature[3] != 'T') {
        return 0;
    }
    if (table->Length < sizeof(BGRT_TABLE)) {
        return 0;
    }
    if (table->Length > 4096u) {
        return 0;
    }
    return bgrt_checksum8(table, table->Length) == 0u;
}

/*
 * Parses and validates the fixed part of a BGRT DIB header. Only the first
 * sizeof(BGRT_BITMAP_HEADER) bytes of `image` are read. Computes the full
 * image byte size but does not require the pixel data to be mapped yet.
 */
static inline int bgrt_parse_bitmap_header(const void *image,
                                           bgrt_bitmap_info_t *out)
{
    if (image == NULL || out == NULL) {
        return 0;
    }

    const uint8_t *p = (const uint8_t *)image;
    uint32_t header_size   = bgrt_le32(p + 0);
    int32_t  width_signed  = (int32_t)bgrt_le32(p + 4);
    int32_t  height_signed = (int32_t)bgrt_le32(p + 8);
    uint16_t planes        = bgrt_le16(p + 12);
    uint16_t bit_count     = bgrt_le16(p + 14);
    uint32_t compression   = bgrt_le32(p + 16);

    if (header_size < sizeof(BGRT_BITMAP_HEADER) ||
        header_size > BGRT_MAX_HEADER_BYTES) {
        return 0;
    }
    if (width_signed <= 0 || height_signed == 0) {
        return 0;
    }
    if (planes != 1u || compression != BGRT_BITMAP_BI_RGB) {
        return 0;
    }
    if (bit_count != 24u && bit_count != 32u) {
        return 0;
    }

    uint32_t width = (uint32_t)width_signed;
    int64_t  h64   = (int64_t)height_signed;
    uint32_t height = (uint32_t)(h64 > 0 ? h64 : -h64);
    if (width > BGRT_MAX_DIMENSION || height > BGRT_MAX_DIMENSION) {
        return 0;
    }

    uint32_t bpp = (uint32_t)bit_count / 8u;
    uint64_t row_size = (((uint64_t)width * (uint64_t)bpp) + 3ULL) &
                        ~3ULL;
    uint64_t total_size = (uint64_t)header_size + row_size * (uint64_t)height;
    if (total_size < (uint64_t)header_size ||
        total_size > BGRT_MAX_IMAGE_BYTES) {
        return 0;
    }

    out->width           = width;
    out->height          = height;
    out->header_size     = header_size;
    out->bit_count       = bit_count;
    out->bytes_per_pixel = bpp;
    out->row_size        = row_size;
    out->total_size      = total_size;
    out->top_down        = (uint8_t)(height_signed < 0 ? 1u : 0u);
    out->pixels          = NULL;
    return 1;
}

/*
 * Parses a BGRT DIB and checks that `available_bytes` cover the whole header
 * plus pixel data. On success `out->pixels` points at pixel row 0 (bottom row
 * unless top_down) without padding stripped.
 */
static inline int bgrt_parse_bitmap(const void *image,
                                    uint64_t available_bytes,
                                    bgrt_bitmap_info_t *out)
{
    if (!bgrt_parse_bitmap_header(image, out)) {
        return 0;
    }
    if (available_bytes < out->total_size) {
        return 0;
    }
    out->pixels = (const uint8_t *)image + out->header_size;
    return 1;
}

/* Byte offsets of the BGRT table fields, for unaligned-safe readers. */
#define BGRT_OFF_IMAGE_ADDRESS 40u
#define BGRT_OFF_IMAGE_OFFSET_X 48u
#define BGRT_OFF_IMAGE_OFFSET_Y 52u

static inline uint64_t bgrt_table_image_address(const BGRT_TABLE *table)
{
    return bgrt_le64((const uint8_t *)table + BGRT_OFF_IMAGE_ADDRESS);
}

static inline uint32_t bgrt_table_image_offset_x(const BGRT_TABLE *table)
{
    return bgrt_le32((const uint8_t *)table + BGRT_OFF_IMAGE_OFFSET_X);
}

static inline uint32_t bgrt_table_image_offset_y(const BGRT_TABLE *table)
{
    return bgrt_le32((const uint8_t *)table + BGRT_OFF_IMAGE_OFFSET_Y);
}

#endif
