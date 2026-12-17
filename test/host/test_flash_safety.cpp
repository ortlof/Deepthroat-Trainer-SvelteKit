#include "../../src/FlashSafety.h"
#include <cassert>

int main()
{
    const uint8_t blank[] = {0xff, 0xff, 0xff};
    const uint8_t used[] = {0xff, 0x00, 0xff};
    assert(isErasedFlash(blank, sizeof blank));
    assert(!isErasedFlash(used, sizeof used));
}
