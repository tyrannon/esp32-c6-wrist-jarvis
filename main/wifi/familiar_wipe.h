#ifndef FAMILIAR_WIPE_H
#define FAMILIAR_WIPE_H

#include <stddef.h>
#include <stdint.h>

/* Clears a copy of a secret. A plain memset on a variable that is about to go out of scope is removed by the optimiser (the stores are dead), so a copy of the pairing secret or the Wi-Fi
 * password would stay on the stack: this writes through a volatile pointer, which the compiler must keep. Every local that has held a secret is wiped with this before its function returns. */
static inline void familiar_wipe(void *memory, size_t length)
{
    volatile uint8_t *bytes = (volatile uint8_t *)memory;
    for (size_t i = 0; i < length; ++i) {
        bytes[i] = 0U;
    }
}

#endif
