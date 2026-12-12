#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * A small region of NOR flash, as operations: read, erase (whole 4 KB sectors, leaves 0xFF), and write (only into erased bytes). The firmware binds one to an esp_partition
 * (familiar_wlink_store.c); the host tests bind one to RAM that behaves like flash (and can lose its power in the middle of an erase or a write). Nothing else about the storage
 * leaks into the code that uses it, so the rules for the Wi-Fi settings are the same code on the device and in the tests.
 */
#define FAMILIAR_FLASH_SECTOR 4096U

typedef struct {
    size_t size;                                                                          /* bytes; a positive multiple of FAMILIAR_FLASH_SECTOR */
    bool (*read)(void *context, size_t offset, uint8_t *out, size_t length);
    bool (*erase)(void *context, size_t offset, size_t length);                           /* offset and length are sector multiples */
    bool (*write)(void *context, size_t offset, const uint8_t *data, size_t length);
    void *context;
} familiar_flash_region_t;
