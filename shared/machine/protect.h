/* Protected areas (design 6.7): a task that comes from a model's output may
   only name the files of shared/protected.txt, and neither its file and
   function nor its text may name a protected area. The lists are compiled
   in from shared/protected.txt (prompts.h); the stand checks the lineage
   with the same file in tests/m2.py.

   task_protected(patch, n) looks at a task's patch, "model kind=K file=F
   fn=N n=C text=T [measure=M]", and returns 0 when the task may be taken, or
   the reason it may not. Header-only and freestanding. */
#ifndef SELFOS_PROTECT_H
#define SELFOS_PROTECT_H
#include <stddef.h>
#include "prompts.h"

static int prot_alnum(int c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static int prot_low(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

/* the value of KEY= in the patch: from after '=' to the next " key=" or the end */
static size_t prot_field(const char *p, size_t n, const char *key, const char **out)
{
    size_t kl = 0;
    while (key[kl]) kl++;
    for (size_t i = 0; i + kl + 1 <= n; i++) {
        if ((i == 0 || p[i - 1] == ' ') && p[i + kl] == '=') {
            size_t k = 0;
            while (k < kl && p[i + k] == key[k]) k++;
            if (k < kl) continue;
            size_t a = i + kl + 1, b = a;
            /* text= and measure= run on; the others end at a blank */
            int rest = key[0] == 't' || key[0] == 'm';
            while (b < n && (rest ? 1 : p[b] != ' ')) {
                if (rest && p[b] == ' ') {
                    size_t c = b + 1;
                    while (c < n && prot_alnum((unsigned char)p[c])) c++;
                    if (c < n && p[c] == '=' && c > b + 1) break;
                }
                b++;
            }
            *out = p + a;
            return b - a;
        }
    }
    *out = 0;
    return 0;
}

/* does a word of s[0..n) start with one of the words of list */
static const char *prot_words(const char *s, size_t n, const char *const *list, unsigned count)
{
    size_t i = 0;
    while (i < n) {
        while (i < n && !prot_alnum((unsigned char)s[i])) i++;
        size_t a = i;
        while (i < n && prot_alnum((unsigned char)s[i])) i++;
        for (unsigned k = 0; k < count && i > a; k++) {
            const char *w = list[k];
            size_t j = 0;
            while (w[j] && a + j < i && prot_low((unsigned char)s[a + j]) == w[j]) j++;
            if (!w[j]) return w;
        }
    }
    return 0;
}

static const char *task_protected(const char *p, size_t n)
{
    const char *f, *fn, *t, *m;
    size_t fl = prot_field(p, n, "file", &f), nl = prot_field(p, n, "fn", &fn);
    size_t tl = prot_field(p, n, "text", &t), ml = prot_field(p, n, "measure", &m);
    if (n < 6 || p[0] != 'm' || p[1] != 'o' || p[2] != 'd' || p[3] != 'e' || p[4] != 'l' || p[5] != ' ')
        return "not a model task";
    if (!fl || !nl || !tl) return "the task names no file, function or text";
    int listed = 0;
    for (unsigned k = 0; k < SO_TASK_FILES_COUNT && !listed; k++) {
        const char *w = so_task_files[k];
        size_t j = 0;
        while (w[j] && j < fl && f[j] == w[j]) j++;
        listed = !w[j] && j == fl;
    }
    if (!listed) return "the file is not one a task may change";
    if (prot_words(f, fl, so_protected_code, SO_PROTECTED_CODE_COUNT) ||
        prot_words(fn, nl, so_protected_code, SO_PROTECTED_CODE_COUNT))
        return "the function belongs to a protected area";
    if (prot_words(t, tl, so_protected_text, SO_PROTECTED_TEXT_COUNT) ||
        (ml && prot_words(m, ml, so_protected_text, SO_PROTECTED_TEXT_COUNT)))
        return "the text names a protected area";
    return 0;
}
#endif
