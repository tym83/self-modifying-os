/* Host test drivers of the model measurement: the kernel's types and the
 * few kernel helpers a task's function may call. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t i32;
typedef int64_t i64;
typedef size_t usize;
static int lock_depth, lock_taken;
static inline void spin_lock(volatile u32 *l) { (void)l; lock_depth++; lock_taken++; }
static inline void spin_unlock(volatile u32 *l) { (void)l; lock_depth--; }
static inline void panic(const char *m) { fprintf(stderr, "panic: %s\n", m); exit(2); }
static inline void kprintf(const char *f, ...) { (void)f; }
static inline void cpu_relax(void) {}
#define FAIL(...) do { fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); exit(1); } while (0)
