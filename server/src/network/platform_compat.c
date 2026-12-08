#include "platform_compat.h"

#ifdef __APPLE__
#include <stdlib.h>

ssize_t getrandom(void *buffer, size_t length, unsigned int flags)
{
    (void)flags;
    arc4random_buf(buffer, length);
    return (ssize_t)length;
}
#endif
