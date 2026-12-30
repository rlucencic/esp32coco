/*
 * The cartridge slot: a ROM cartridge (up to 32 KB at $C000-$FEFF; on the
 * CoCo 3 a 32 KB one also fills $8000-$BFFF in its external ROM mode), or
 * else the disk controller with Disk BASIC (fdc.c), or nothing.
 *
 * Bigger images are banked Program Paks (Tandy's Super Program Paks; the
 * Games Master Cartridge's banking too, without its sound chip): 16 KB
 * banks in the slot's window, the bank a byte written to $FF40 (the first
 * SCS address), modulo the image, bank 0 at reset (as MAME's
 * coco_pak_banked). Up to 512 KB, in 16 KB steps.
 *
 * A ROM cartridge's CART line is tied to the CPU's Q clock: edges on PIA1
 * CB1 all the time, so the ROM's FIRQ (once it enables it) jumps into the
 * cartridge; on the CoCo 3 the same line is the GIME's EI0.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "coco_internal.h"

#define CART_PLAIN_MAX  (32 * 1024)
#define CART_MAX        (512 * 1024)
#define CART_BANK       0x4000

const uint8_t *cart_rom;
uint32_t cart_size;
bool cart_banked;
static uint8_t s_bank;
static uint8_t s_mpi = 0x33;            /* MPI $FF7F: bits 0-1 CTS, bits 4-5 SCS (3 = disk, 2 = cart) */
static uint8_t *s_buffer;
static char s_path[256];
static bool s_level;
static char s_error[96];

void cart_reset(void)
{
    s_level = false;
    bool remap = false;
    if (s_mpi != 0x33) {
        s_mpi = 0x33;
        remap = true;
    }
    if (cart_banked && s_bank) {
        s_bank = 0;
        remap = true;
    }
    if (remap) {
        memory_map();
    }
}

uint8_t mpi_read(void)
{
    return s_mpi & 0x33;
}

void mpi_write(uint8_t v)
{
    v &= 0x33;
    if (v != s_mpi) {
        s_mpi = v;
        memory_map();
    }
}

bool mpi_cts_cart(void)
{
    return cart_rom != NULL && (!coco.cfg.mpi || (s_mpi & 3) == 2);
}

bool mpi_cts_disk(void)
{
    return coco.cfg.disk_rom != NULL && (coco.cfg.mpi ? (s_mpi & 3) == 3 : cart_rom == NULL);
}

bool mpi_scs_cart(void)
{
    return cart_rom != NULL && (!coco.cfg.mpi || ((s_mpi >> 4) & 3) == 2);
}

bool mpi_scs_disk(void)
{
    return coco.cfg.disk_rom != NULL && (coco.cfg.mpi ? ((s_mpi >> 4) & 3) == 3 : cart_rom == NULL);
}

/* The slot's ROM at offset (from $C000; the CoCo 3's 32 KB mode from $8000) */
const uint8_t *cart_window(uint32_t offset)
{
    if (cart_banked) {
        return cart_rom + ((uint32_t)s_bank * CART_BANK) % cart_size + (offset & (CART_BANK - 1));
    }
    return cart_rom + offset % cart_size;
}

/* A write to $FF40-$FF5F with a ROM cartridge in (no disk controller) */
void cart_scs_write(uint16_t a, uint8_t v)
{
    if (cart_banked && (a & 0x1F) == 0 && v != s_bank) {
        s_bank = v;
        memory_map();
    }
}

const char *coco_cart_type(void)
{
    return !cart_rom ? NULL : cart_banked ? "Banked Program Pak (16 KB banks, $FF40)" : "Program Pak";
}

const char *coco_cart_error(void)
{
    return s_error;
}

void cart_line(void)
{
    if (!mpi_cts_cart()) {
        return;
    }
    s_level = !s_level;
    pia_set_c1(1, 1, s_level);
    if (coco.coco3) {
        gime_set_line(GIME_EI0, s_level);
    }
}

bool coco_cart_insert(const char *path)
{
    s_error[0] = 0;
    FILE *f = fopen(path, "rb");
    if (!f) {
        snprintf(s_error, sizeof(s_error), "Can't open the cartridge");
        return false;
    }
    long len = -1;
    if (fseek(f, 0, SEEK_END) == 0) {
        len = ftell(f);
        fseek(f, 0, SEEK_SET);
    }
    bool banked = len > CART_PLAIN_MAX;
    if (len <= 0 || len > CART_MAX || (banked && len % CART_BANK)) {
        fclose(f);
        snprintf(s_error, sizeof(s_error), len > CART_PLAIN_MAX
                 ? "A %ld KB image: banked Program Paks are 16 KB banks, at most 512 KB" : "An empty file",
                 len / 1024);
        COCO_LOG("%s: %s", s_error, path);
        return false;
    }
    /* repeat a small image through 16 KB (as its address lines leave it);
     * a banked one's banks modulo the image, a power of two */
    uint32_t size = 1;
    while (size < (uint32_t)len) {
        size <<= 1;
    }
    uint8_t *buffer = coco_malloc(size);
    if (!buffer || fread(buffer, 1, (size_t)len, f) != (size_t)len) {
        fclose(f);
        free(buffer);
        snprintf(s_error, sizeof(s_error), "Can't read the cartridge");
        return false;
    }
    fclose(f);
    for (uint32_t i = (uint32_t)len; i < size; i++) {
        buffer[i] = 0xFF;
    }
    free(s_buffer);
    s_buffer = buffer;
    cart_rom = s_buffer;
    cart_size = size;
    cart_banked = banked;
    s_bank = 0;
    snprintf(s_path, sizeof(s_path), "%s", path);
    memory_map();
    COCO_LOG("cartridge %s, %ld bytes: %s", path, len, coco_cart_type());
    return true;
}

void coco_cart_eject(void)
{
    cart_rom = NULL;
    cart_size = 0;
    cart_banked = false;
    s_path[0] = 0;
    memory_map();
}

const char *coco_cart_path(void)
{
    return cart_rom ? s_path : NULL;
}

bool coco_disk_controller(void)
{
    return coco.cfg.disk_rom && (coco.cfg.mpi || !cart_rom);
}
