// The C++ runtime ggml's CPU operators need inside a kernel: allocation
// through rt.c, and the error paths of the standard library templates,
// which end the inference (there are no exceptions in a kernel).
#include <stddef.h>
extern "C" {
void *infer_malloc(size_t);
void infer_free(void *);
[[noreturn]] void infer_abort(const char *why);
}
void *operator new(size_t n) { void *p = infer_malloc(n); if (!p) infer_abort("out of memory"); return p; }
void *operator new[](size_t n) { return operator new(n); }
void operator delete(void *p) noexcept { infer_free(p); }
void operator delete[](void *p) noexcept { infer_free(p); }
void operator delete(void *p, size_t) noexcept { infer_free(p); }
void operator delete[](void *p, size_t) noexcept { infer_free(p); }
extern "C" void __cxa_pure_virtual() { infer_abort("pure virtual call"); }
// static objects of ggml have no destructors that matter in a kernel
extern "C" int __cxa_atexit(void (*)(void *), void *, void *) { return 0; }
void *__dso_handle = nullptr;
namespace std {
[[noreturn]] void __throw_length_error(const char *w) { infer_abort(w); }
[[noreturn]] void __throw_bad_alloc() { infer_abort("bad_alloc"); }
[[noreturn]] void __throw_bad_array_new_length() { infer_abort("bad_array_new_length"); }
[[noreturn]] void __throw_out_of_range_fmt(const char *w, ...) { infer_abort(w); }
[[noreturn]] void __throw_out_of_range(const char *w) { infer_abort(w); }
[[noreturn]] void __throw_logic_error(const char *w) { infer_abort(w); }
[[noreturn]] void __throw_invalid_argument(const char *w) { infer_abort(w); }
[[noreturn]] void terminate() noexcept { infer_abort("terminate"); }
}
