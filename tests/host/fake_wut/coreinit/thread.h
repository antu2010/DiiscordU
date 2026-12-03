#pragma once
#include <stdint.h>

typedef int32_t BOOL;
typedef struct OSThread { int unused; } OSThread;
#define OS_THREAD_ATTRIB_AFFINITY_ANY 0

#ifdef __cplusplus
extern "C" {
#endif
BOOL OSCreateThread(OSThread*, int (*)(int, const char**), int, char*, void*, uint32_t, int, int);
void OSResumeThread(OSThread*);
BOOL OSJoinThread(OSThread*, int*);
#ifdef __cplusplus
}
#endif
