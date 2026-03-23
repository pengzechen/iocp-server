#ifndef LIB_ALLOCATOR_H
#define LIB_ALLOCATOR_H

/*
 * allocator.h  —  portable memory allocation macros
 *
 * Override by defining these macros before including any lib header:
 *   LIB_MALLOC, LIB_REALLOC, LIB_FREE, LIB_ABORT_OOM, LIB_ABORT
 */

#include <stdlib.h>
#include <stdio.h>

#ifndef LIB_MALLOC
#  define LIB_MALLOC(sz)         malloc(sz)
#endif

#ifndef LIB_REALLOC
#  define LIB_REALLOC(ptr, sz)   realloc((ptr), (sz))
#endif

#ifndef LIB_FREE
#  define LIB_FREE(ptr)          free(ptr)
#endif

#ifndef LIB_ABORT_OOM
#  define LIB_ABORT_OOM(msg) \
     do { fprintf(stderr, "[lib] out of memory: %s\n", (msg)); abort(); } while (0)
#endif

#ifndef LIB_ABORT
#  define LIB_ABORT(msg) \
     do { fprintf(stderr, "[lib] fatal: %s\n", (msg)); abort(); } while (0)
#endif

#endif /* LIB_ALLOCATOR_H */
