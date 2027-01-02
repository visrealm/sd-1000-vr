#ifndef SMS_PATCH_H
#define SMS_PATCH_H
#include <stdint.h>

// Keep an SMS game's hands off the SC-3000's keyboard row, in n bytes of its ROM.
// Returns how many writes were taken out.
int sms_patch(uint8_t *p, uint32_t n);

// How much n bytes of an SMS ROM look like code: under SMS_CODE, they are probably data.
#define SMS_CODE    11
int sms_code(const uint8_t *p, uint32_t n);

#endif
