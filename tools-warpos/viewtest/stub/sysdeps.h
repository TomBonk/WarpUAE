/* The little of sysdeps.h which ami-view.c needs, for host tests only */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

typedef uint8_t  uae_u8;
typedef uint16_t uae_u16;
typedef uint32_t uae_u32;

#define STATIC_INLINE static inline
