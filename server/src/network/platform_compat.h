#ifndef PLATFORM_COMPAT_H
#define PLATFORM_COMPAT_H

#include <sys/types.h>

#ifdef __APPLE__
ssize_t getrandom(void *buffer, size_t length, unsigned int flags);
#endif

#endif
