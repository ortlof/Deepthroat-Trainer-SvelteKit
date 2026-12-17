#ifndef FlashSafety_h
#define FlashSafety_h
#include <stddef.h>
#include <stdint.h>

inline bool isErasedFlash(const uint8_t *bytes, size_t size)
{
    for (size_t i = 0; i < size; ++i)
        if (bytes[i] != 0xff) return false;
    return true;
}
#endif
