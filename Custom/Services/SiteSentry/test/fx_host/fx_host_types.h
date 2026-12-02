/*
 * SiteSentry fork: host-side tests only. FileX built for the computer with the camera's types:
 * on the Cortex-M55 ULONG and LONG are 32 bits, on a 64-bit computer "unsigned long" is 64, so
 * the types are given here before fx_port.h (it keeps any already defined). ALIGN_TYPE must hold
 * a pointer.
 */
#ifndef FX_HOST_TYPES_H
#define FX_HOST_TYPES_H
#include <stdint.h>
#define VOID void
typedef char CHAR;
typedef char BOOL;
typedef unsigned char UCHAR;
typedef int INT;
typedef unsigned int UINT;
typedef int LONG;
typedef unsigned int ULONG;
typedef short SHORT;
typedef unsigned short USHORT;
#define ALIGN_TYPE_DEFINED
#define ALIGN_TYPE uintptr_t
#endif
