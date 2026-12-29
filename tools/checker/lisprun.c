/* Runs functions of a graph kernel image on the host, for the behaviour
 * tests of tools/checker/lispsem.py.
 *
 *   lisprun IMAGE.elf PART_BASE PART_SIZE CPU VSTACK TIMEOUT_S
 *
 * IMAGE.elf is the output of tools/lispc/main.lisp (one PT_LOAD of x86-64
 * code at a fixed address inside the partition). The runner maps the whole
 * partition at PART_BASE, readable, writable and executable, copies the code
 * to its address, and reads commands from standard input, one per line,
 * numbers in hexadecimal:
 *
 *   s ADDR HEXBYTES   store bytes
 *   q ADDR WORD       store a 64-bit word
 *   f ADDR N BYTE     fill N bytes
 *   r ADDR N          print "r HEXBYTES"
 *   c FN N ARG...     call the function at FN with N tagged arguments and
 *                     print "= OBJECT", the result printed as a Lisp object
 *
 * A call runs as the kernel runs it: R14 is the per-CPU block CPU, R15 the
 * value stack VSTACK, the arguments are pushed on the value stack and the
 * callee pops them. A call that does not return within TIMEOUT_S seconds
 * prints "! timeout"; a fault prints "! signal N"; both end the runner.
 */
#define _GNU_SOURCE
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif

uint64_t lisp_call(uint64_t fn, const uint64_t *args, uint64_t n, uint64_t cpu, uint64_t vstack);
__asm__(".text\n.globl lisp_call\nlisp_call:\n"
        "  push %rbp\n  push %rbx\n  push %r12\n  push %r13\n  push %r14\n  push %r15\n"
        "  mov %rcx, %r14\n  mov %r8, %r15\n"
        "1: test %rdx, %rdx\n  jz 2f\n"
        "  mov (%rsi), %rax\n  mov %rax, (%r15)\n  add $8, %r15\n  add $8, %rsi\n  dec %rdx\n  jmp 1b\n"
        "2: cld\n  call *%rdi\n"
        "  pop %r15\n  pop %r14\n  pop %r13\n  pop %r12\n  pop %rbx\n  pop %rbp\n  ret\n");

static uint64_t base, size;
static long budget;

static void say(const char *s) { ssize_t r = write(1, s, strlen(s)); (void)r; }

static void on_signal(int sig)
{
    char b[32];
    if (sig == SIGALRM) {
        say("! timeout\n");
        _exit(3);
    }
    snprintf(b, sizeof b, "! signal %d\n", sig);
    say(b);
    _exit(4);
}

static int inside(uint64_t a, uint64_t n) { return a >= base && a + n <= base + size && a + n >= a; }

static void print_obj(uint64_t w, int depth)
{
    if (--budget < 0) { fputs("...", stdout); return; }
    if ((w & 1) == 0) { printf("%lld", (long long)(int64_t)w >> 1); return; }
    if (w == 0x07) { fputs("NIL", stdout); return; }
    if (w == 0x0F) { fputs("T", stdout); return; }
    if ((w & 7) == 1 && inside(w - 1, 16) && depth < 200) {
        putchar('(');
        int first = 1;
        while ((w & 7) == 1 && inside(w - 1, 16) && budget > 0) {
            if (!first) putchar(' ');
            first = 0;
            print_obj(*(uint64_t *)(w - 1), depth + 1);
            w = *(uint64_t *)(w + 7);
            budget--;
        }
        if (budget <= 0) fputs(" ...", stdout);
        else if (w != 0x07) { fputs(" . ", stdout); print_obj(w, depth + 1); }
        putchar(')');
        return;
    }
    if ((w & 7) == 3 && inside(w - 3, 8)) {
        uint64_t h = *(uint64_t *)(w - 3), n = h >> 8;
        if ((h & 0xFF) == 0x0D && inside(w + 5, n)) {
            const unsigned char *s = (const unsigned char *)(w + 5);
            putchar('"');
            for (uint64_t i = 0; i < n; i++) printf("%02x", s[i]);
            putchar('"');
            return;
        }
        if ((h & 0xFF) == 0x05 && inside(w + 5, 8 * n) && depth < 200) {
            fputs("#(", stdout);
            for (uint64_t i = 0; i < n && budget > 0; i++) {
                if (i) putchar(' ');
                print_obj(((uint64_t *)(w + 5))[i], depth + 1);
            }
            putchar(')');
            return;
        }
    }
    printf("#<%llx>", (unsigned long long)w);
}

static int hexval(int c) { return c <= '9' ? c - '0' : (c | 32) - 'a' + 10; }

int main(int argc, char **argv)
{
    if (argc != 7) {
        fprintf(stderr, "usage: lisprun IMAGE.elf PART_BASE PART_SIZE CPU VSTACK TIMEOUT_S\n");
        return 2;
    }
    base = strtoull(argv[2], 0, 16);
    size = strtoull(argv[3], 0, 16);
    uint64_t cpu = strtoull(argv[4], 0, 16), vstack = strtoull(argv[5], 0, 16);
    unsigned timeout = (unsigned)atoi(argv[6]);
    void *m = mmap((void *)base, size, PROT_READ | PROT_WRITE | PROT_EXEC,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
    if (m != (void *)base) { perror("mmap of the partition"); return 2; }
    FILE *f = fopen(argv[1], "rb");
    if (!f) { perror(argv[1]); return 2; }
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    unsigned char *elf = malloc(len);
    fseek(f, 0, SEEK_SET);
    if (fread(elf, 1, len, f) != (size_t)len) { perror("read"); return 2; }
    fclose(f);
    uint64_t phoff = *(uint64_t *)(elf + 32);
    uint16_t phnum = *(uint16_t *)(elf + 56);
    for (int i = 0; i < phnum; i++) {
        unsigned char *ph = elf + phoff + 56 * i;
        if (*(uint32_t *)ph != 1) continue;
        uint64_t off = *(uint64_t *)(ph + 8), va = *(uint64_t *)(ph + 16), fs = *(uint64_t *)(ph + 32);
        if (!inside(va, fs) || off + fs > (uint64_t)len) { fprintf(stderr, "segment outside the partition\n"); return 2; }
        memcpy((void *)va, elf + off, fs);
    }

    static char altstack[1 << 16];
    stack_t ss = {.ss_sp = altstack, .ss_size = sizeof altstack};
    sigaltstack(&ss, 0);
    struct sigaction sa = {0};
    sa.sa_handler = on_signal;
    sa.sa_flags = SA_ONSTACK;
    int sigs[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGTRAP, SIGALRM};
    for (unsigned i = 0; i < sizeof sigs / sizeof *sigs; i++) sigaction(sigs[i], &sa, 0);

    static char line[1 << 20];
    while (fgets(line, sizeof line, stdin)) {
        char *p = line + 1;
        uint64_t a = strtoull(p, &p, 16);
        if (line[0] == 's') {
            while (*p == ' ') p++;
            uint64_t n = 0;
            for (; p[0] && p[1] && p[0] != '\n'; p += 2) n++;
            if (!inside(a, n)) { say("! address outside the partition\n"); return 2; }
            p -= 2 * n;
            for (uint64_t i = 0; i < n; i++) ((unsigned char *)a)[i] = (unsigned char)(hexval(p[2 * i]) << 4 | hexval(p[2 * i + 1]));
        } else if (line[0] == 'q') {
            uint64_t v = strtoull(p, &p, 16);
            if (!inside(a, 8)) { say("! address outside the partition\n"); return 2; }
            *(uint64_t *)a = v;
        } else if (line[0] == 'f') {
            uint64_t n = strtoull(p, &p, 16), v = strtoull(p, &p, 16);
            if (!inside(a, n)) { say("! address outside the partition\n"); return 2; }
            memset((void *)a, (int)v, n);
        } else if (line[0] == 'r') {
            uint64_t n = strtoull(p, &p, 16);
            if (!inside(a, n)) { say("! address outside the partition\n"); return 2; }
            fputs("r ", stdout);
            for (uint64_t i = 0; i < n; i++) printf("%02x", ((unsigned char *)a)[i]);
            putchar('\n');
        } else if (line[0] == 'c') {
            uint64_t n = strtoull(p, &p, 16), args[16];
            if (n > 16) { say("! too many arguments\n"); return 2; }
            for (uint64_t i = 0; i < n; i++) args[i] = strtoull(p, &p, 16);
            fflush(stdout);
            alarm(timeout);
            uint64_t r = lisp_call(a, args, n, cpu, vstack);
            alarm(0);
            budget = 100000;
            fputs("= ", stdout);
            print_obj(r, 0);
            putchar('\n');
        }
    }
    fflush(stdout);
    return 0;
}
