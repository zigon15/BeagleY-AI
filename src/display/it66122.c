#include "display.h"
#include "ti_drivers_config.h"
#include "ti_drivers_open_close.h"
#include <kernel/dpl/ClockP.h>

/* IT66122 on MAIN_I2C1, 7-bit address 0x4c. The high nibble of register
 * 0x03 is the silicon revision. HDMI uses 24 parallel bits and separate sync. */
enum {
    RESET = 0x04, INT_CTRL = 0x05, STATUS = 0x0e, CLOCK_BANK = 0x0f,
    DRIVER = 0x61, XP = 0x62, IP = 0x64, EC1 = 0x68,
    INPUT = 0x70, CSC = 0x72, MODE = 0xc0, MUTE = 0xc1,
    GENERAL_PACKET = 0xc6, AVI_PACKET = 0xcd, VIDEO_STABLE = 0x10
};

static bool transfer(uint8_t *tx, unsigned size, uint8_t *rx, unsigned count)
{
    I2C_Transaction t;
    I2C_Transaction_init(&t);
    t.targetAddress = 0x4c;
    t.writeBuf = tx;
    t.writeCount = size;
    t.readBuf = rx;
    t.readCount = count;
    t.timeout = ClockP_usecToTicks(50000);
    return I2C_transfer(gI2cHandle[HDMI_I2C], &t) == SystemP_SUCCESS;
}

static bool writeReg(uint8_t reg, uint8_t data)
{
    uint8_t bytes[] = {reg, data};
    return transfer(bytes, 2, NULL, 0);
}

static bool update(uint8_t reg, uint8_t mask, uint8_t value)
{
    uint8_t old;
    return transfer(&reg, 1, &old, 1) && writeReg(reg, (old & ~mask) | (value & mask));
}

static bool aviInfoframe(void)
{
    /* Bank 1 maps DB1..5 at 0x58, checksum at 0x5d, DB6..13 at 0x5e.
     * RGB, 16:9, full range, VIC 16, no pixel repetition. */
    uint8_t avi[15] = {0x58, 0x00, 0x20, 0x08, 16, 0};
    unsigned sum = 0x82 + 2 + 13;
    for (unsigned i = 1; i < sizeof(avi); ++i)
        sum += avi[i];
    avi[6] = (uint8_t)-sum;
    return update(CLOCK_BANK, 1, 1) && transfer(avi, sizeof(avi), NULL, 0) &&
           update(CLOCK_BANK, 1, 0) && writeReg(AVI_PACKET, 3);
}

enum DisplayState bridgeStart(DisplayChannel *channel)
{
    if (!gI2cHandle[HDMI_I2C])
        return I2C_ERROR;
    GPIO_pinWriteLow(HDMI_RESET_BASE_ADDR, HDMI_RESET_PIN);
    ClockP_usleep(20000);
    GPIO_pinWriteHigh(HDMI_RESET_BASE_ADDR, HDMI_RESET_PIN);
    ClockP_usleep(20000);
    uint8_t reg = 0, id[4];
    if (!transfer(&reg, 1, id, sizeof(id)))
        return I2C_ERROR;
    channel->bridgeId = ((uint32_t)id[1] << 24) | (id[0] << 16) | ((id[3] & 15) << 8) | id[2];
    if (channel->bridgeId != 0x49540622)
        return BRIDGE_ERROR;

    /* Power up the reference clock, PLLs and transmitter. Keep audio off. */
    if (!update(CLOCK_BANK, 0x41, 0) || !update(INT_CTRL, 1, 0) ||
        !update(DRIVER, 0x30, 0) || !update(XP, 0x4c, 8) ||
        !update(IP, 0x44, 4) || !update(RESET, 0x20, 0x20))
        return I2C_ERROR;
    ClockP_usleep(50000);
    /* Program the high pixel clock (>80 MHz) analog front end with TX gated. */
    if (!aviInfoframe() || !writeReg(MODE, 1) || !update(CLOCK_BANK, 0x10, 0x10) ||
        !writeReg(INPUT, 0) || !writeReg(CSC, 0) || !writeReg(DRIVER, 0x10) ||
        !update(XP, 0x90, 0x80) || !update(IP, 0x89, 0x80) || !update(EC1, 0x10, 0) ||
        !update(RESET, 0x28, 0) || !writeReg(DRIVER, 0) || !update(CLOCK_BANK, 0x10, 0))
        return I2C_ERROR;
    reg = STATUS;
    for (int i = 0; i < 50; ++i) {
        ClockP_usleep(10000);
        uint8_t status;
        if (!transfer(&reg, 1, &status, 1))
            return I2C_ERROR;
        channel->bridgeStatus = status;
        if (status & VIDEO_STABLE)
            return update(MUTE, 1, 0) && writeReg(GENERAL_PACKET, 3) ? RUNNING : I2C_ERROR;
    }
    return VIDEO_ERROR;
}
