#include "../include/ata.h"
#include "../include/io.h"
#include "../include/vga.h"
#include <stdint.h>

#define ATA_PRIMARY_IO       0x1F0u
#define ATA_PRIMARY_CONTROL  0x3F6u
#define ATA_POLL_LIMIT       1000000u
#define ATA_CMD_IDENTIFY     0xECu
#define ATA_CMD_READ_PIO     0x20u
#define ATA_CMD_WRITE_PIO    0x30u
#define ATA_CMD_FLUSH_CACHE  0xE7u

static int ata_wait_status(int require_drq)
{
    for (uint32_t spin = 0; spin < ATA_POLL_LIMIT; ++spin) {
        uint8_t status = inb(STATUS);
        if (status == 0x00u || status == 0xFFu)
            return -1;
        if (status & STATUS_BSY)
            continue;
        if (status & STATUS_ERR)
            return -1;
        if (require_drq && !(status & STATUS_DRQ))
            continue;
        return 0;
    }
    return -1;
}

static void ata_select_master(void)
{
    outb(DRIVE_HEAD, 0xE0u);
    /* Four alternate-status reads provide the traditional 400 ns delay. */
    (void)inb(ATA_PRIMARY_CONTROL);
    (void)inb(ATA_PRIMARY_CONTROL);
    (void)inb(ATA_PRIMARY_CONTROL);
    (void)inb(ATA_PRIMARY_CONTROL);
}

static int ata_validate_request(uint32_t lba, const void *buffer, unsigned count)
{
    if (!buffer || count == 0u || count > 256u)
        return -1;
    if (lba > 0x0FFFFFFFu || (count - 1u) > (0x0FFFFFFFu - lba))
        return -1;
    return 0;
}

int ata_init(void)
{
    uint8_t status;

    ata_select_master();
    if (ata_wait_status(0) != 0)
        return 0;
    outb(COMMAND, ATA_CMD_IDENTIFY);

    status = inb(STATUS);
    if (status == 0x00u || status == 0xFFu)
        return 0;

    for (uint32_t spin = 0; spin < ATA_POLL_LIMIT; ++spin) {
        status = inb(STATUS);
        if (status == 0x00u || status == 0xFFu || (status & STATUS_ERR))
            return 0;
        if (!(status & STATUS_BSY) && (status & STATUS_DRQ)) {
            for (unsigned i = 0; i < 256u; ++i)
                (void)inw(DATA_REGISTER);
            return ata_wait_status(0) == 0;
        }
    }
    return 0;
}

int read_sector(unsigned int target_address, unsigned int LBA, unsigned char sector_count)
{
    unsigned count = sector_count ? sector_count : 256u;
    uint16_t *target = (uint16_t *)(uintptr_t)target_address;

    if (ata_validate_request(LBA, target, count) != 0)
        return -1;
    ata_select_master();
    if (ata_wait_status(0) != 0)
        return -1;
    outb(SECTOR_COUNT, sector_count);
    outb(LBA_LOW, (uint8_t)LBA);
    outb(LBA_MID, (uint8_t)(LBA >> 8));
    outb(LBA_HIGH, (uint8_t)(LBA >> 16));
    outb(DRIVE_HEAD, (uint8_t)(0xE0u | ((LBA >> 24) & 0x0Fu)));
    (void)inb(ATA_PRIMARY_CONTROL);
    (void)inb(ATA_PRIMARY_CONTROL);
    (void)inb(ATA_PRIMARY_CONTROL);
    (void)inb(ATA_PRIMARY_CONTROL);
    outb(COMMAND, ATA_CMD_READ_PIO);

    for (unsigned sector = 0; sector < count; ++sector) {
        if (ata_wait_status(1) != 0)
            return -1;
        for (unsigned word = 0; word < 256u; ++word)
            target[sector * 256u + word] = inw(DATA_REGISTER);
    }
    return ata_wait_status(0);
}

int ata_write_sector(unsigned int LBA, uint8_t *buffer, unsigned char sector_count)
{
    unsigned count = sector_count ? sector_count : 256u;
    uint16_t *source = (uint16_t *)buffer;

    if (ata_validate_request(LBA, buffer, count) != 0)
        return -1;
    ata_select_master();
    if (ata_wait_status(0) != 0)
        return -1;
    outb(SECTOR_COUNT, sector_count);
    outb(LBA_LOW, (uint8_t)LBA);
    outb(LBA_MID, (uint8_t)(LBA >> 8));
    outb(LBA_HIGH, (uint8_t)(LBA >> 16));
    outb(DRIVE_HEAD, (uint8_t)(0xE0u | ((LBA >> 24) & 0x0Fu)));
    (void)inb(ATA_PRIMARY_CONTROL);
    (void)inb(ATA_PRIMARY_CONTROL);
    (void)inb(ATA_PRIMARY_CONTROL);
    (void)inb(ATA_PRIMARY_CONTROL);

    /* WRITE command must precede waiting for DRQ for the first data phase. */
    outb(COMMAND, ATA_CMD_WRITE_PIO);
    for (unsigned sector = 0; sector < count; ++sector) {
        if (ata_wait_status(1) != 0)
            return -1;
        for (unsigned word = 0; word < 256u; ++word)
            outw(DATA_REGISTER, source[sector * 256u + word]);
    }
    return ata_wait_status(0);
}

int ata_flush_cache(void)
{
    ata_select_master();
    if (ata_wait_status(0) != 0)
        return -1;
    outb(COMMAND, ATA_CMD_FLUSH_CACHE);
    return ata_wait_status(0);
}

void ata_identify(uint16_t *buffer)
{
    if (!buffer)
        return;
    ata_select_master();
    if (ata_wait_status(0) != 0)
        return;
    outb(COMMAND, ATA_CMD_IDENTIFY);
    if (ata_wait_status(1) != 0)
        return;
    for (unsigned i = 0; i < 256u; ++i)
        buffer[i] = inw(DATA_REGISTER);
}
