#ifndef SMS_PATCH_H
#define SMS_PATCH_H
#include <stdint.h>

// Keep an SMS game's hands off the SC-3000's keyboard row, in n bytes of its ROM.
// Returns how many writes were taken out.
int sms_patch(uint8_t *p, uint32_t n);

#endif
