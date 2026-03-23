#ifndef LIB_MEM_H
#define LIB_MEM_H

/*
 * mem.h  —  portable memory / string operation macros
 *
 * Override by defining these macros before including any lib header.
 */

#include <string.h>

#ifndef LIB_MEMCPY
#  define LIB_MEMCPY(dst, src, n)    memcpy((dst), (src), (n))
#endif

#ifndef LIB_MEMMOVE
#  define LIB_MEMMOVE(dst, src, n)   memmove((dst), (src), (n))
#endif

#ifndef LIB_MEMSET
#  define LIB_MEMSET(ptr, val, n)    memset((ptr), (val), (n))
#endif

#ifndef LIB_MEMCMP
#  define LIB_MEMCMP(a, b, n)        memcmp((a), (b), (n))
#endif

#ifndef LIB_STRLEN
#  define LIB_STRLEN(s)              strlen(s)
#endif

#endif /* LIB_MEM_H */
