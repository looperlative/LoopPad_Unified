/*
 * Minimal stand-in for libi2c's <i2c/smbus.h>, so the stage-1 upgrader can be
 * linked fully static with a toolchain that has no libi2c. Only what
 * src/pad_led.c uses, implemented with the kernel's I2C_SMBUS ioctl exactly
 * as libi2c does.
 */
#ifndef LPU_I2C_SMBUS_H
#define LPU_I2C_SMBUS_H

#include <stdint.h>
#include <sys/ioctl.h>
#include <linux/i2c.h>
#include <linux/i2c-dev.h>

static inline int32_t lpu_smbus_access(int file, char read_write, uint8_t command,
                                       int size, union i2c_smbus_data *data)
{
    struct i2c_smbus_ioctl_data args;

    args.read_write = read_write;
    args.command = command;
    args.size = size;
    args.data = data;
    return ioctl(file, I2C_SMBUS, &args);
}

static inline int32_t i2c_smbus_write_byte_data(int file, uint8_t command, uint8_t value)
{
    union i2c_smbus_data data;

    data.byte = value;
    return lpu_smbus_access(file, I2C_SMBUS_WRITE, command, I2C_SMBUS_BYTE_DATA, &data);
}

static inline int32_t i2c_smbus_read_byte_data(int file, uint8_t command)
{
    union i2c_smbus_data data;

    if (lpu_smbus_access(file, I2C_SMBUS_READ, command, I2C_SMBUS_BYTE_DATA, &data))
        return -1;
    return 0x0ff & data.byte;
}

static inline int32_t i2c_smbus_write_word_data(int file, uint8_t command, uint16_t value)
{
    union i2c_smbus_data data;

    data.word = value;
    return lpu_smbus_access(file, I2C_SMBUS_WRITE, command, I2C_SMBUS_WORD_DATA, &data);
}

static inline int32_t i2c_smbus_read_word_data(int file, uint8_t command)
{
    union i2c_smbus_data data;

    if (lpu_smbus_access(file, I2C_SMBUS_READ, command, I2C_SMBUS_WORD_DATA, &data))
        return -1;
    return 0x0ffff & data.word;
}

#endif
