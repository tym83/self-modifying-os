/* WAMR classic interpreter platform for the Lisp graph kernel. */
#ifndef SELFOS_WAMR_PLATFORM_H
#define SELFOS_WAMR_PLATFORM_H
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdarg.h>
#include <limits.h>
#include <assert.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <math.h>
#include <inttypes.h>
#define BH_PLATFORM_SELFOS 1
#define BH_HAS_SQRT 1
#define BH_HAS_SQRTF 1
#define BH_APPLET_PRESERVED_STACK_SIZE 8192
#define BH_THREAD_DEFAULT_PRIORITY 0
#define BH_HAS_DLFCN 0
#define BH_HAS_SIGNBIT 1
#define os_thread_local_attribute

typedef uint64_t korp_tid;
typedef volatile uint32_t korp_mutex;
typedef volatile uint32_t korp_cond;
typedef volatile uint32_t korp_sem;
typedef volatile uint32_t korp_rwlock;
typedef int os_file_handle;
typedef int os_raw_file_handle;
typedef void *os_dir_stream;
static inline os_file_handle os_get_invalid_handle(void) { return -1; }
static inline int os_getpagesize(void) { return 4096; }

struct graph_services {
    void *(*pages)(uint64_t);
    int64_t (*release)(void *);
    void (*write)(const char *, uint64_t);
    uint64_t (*cpu)(void);
    uint64_t (*clock_ns)(void);
    uintptr_t stack_bottom[2];
    uint64_t kernel; /* 1: graph, 2: the interim graph-b (spec section 13) */
    int64_t (*handoff)(uint64_t function, void *request); /* the handoff code, through Lisp */
    uint64_t entry;  /* the image's ELF entry, where the model CPU starts */
};
extern struct graph_services *graph_host;
#define KNAME (graph_host->kernel == 1 ? "graph" : "graph-b")
#endif
