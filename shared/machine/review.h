/* Reading the witness's review answer (design 6.12). Plain C with no
   dependency on the machine, so a host test can include it. A review answer
   names a verdict and an archive cell; a small model often answers with one
   word, so the reading is tolerant and deterministic:
   - REJECT anywhere rejects, labelled or not (the reading never makes a
     candidate pass that the old reading rejected); otherwise ACCEPT accepts;
     an answer with neither word has no verdict (-1);
   - the cell is the first archive cell named after "CELL:", else the first
     one named anywhere; an answer that names none has no cell (-1). */
#ifndef SELFOS_REVIEW_H
#define SELFOS_REVIEW_H
#include <stddef.h>

static int rv_alpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static char rv_low(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }

/* the first whole-word, case-insensitive match of w (a prefix of a longer
   word counts when stem is set: "rejected"); 0 if none */
static const char *rv_word(const char *h, const char *w, int stem)
{
    size_t l = 0;
    while (w[l]) l++;
    for (size_t i = 0; h[i]; i++) {
        if (i && (rv_alpha(h[i - 1]) || h[i - 1] == '-')) continue;
        size_t k = 0;
        while (k < l && h[i + k] && rv_low(h[i + k]) == w[k]) k++;
        if (k != l) continue;
        char n = h[i + l];
        if (stem ? 1 : !(rv_alpha(n) || n == '-')) return h + i;
    }
    return 0;
}

/* 1 accept, 0 reject, -1 no verdict */
static int rv_verdict(const char *ans)
{
    if (rv_word(ans, "reject", 1)) return 0;
    if (rv_word(ans, "accept", 1)) return 1;
    return -1;
}

/* the index of the cell the answer names, or -1; cells are lower case */
static int rv_cell(const char *ans, const char *const *cells, unsigned n)
{
    const char *from = rv_word(ans, "cell", 0);
    for (int pass = 0; pass < 2; pass++) {
        const char *s = pass == 0 ? from : ans;
        if (!s) continue;
        const char *best = 0;
        int bi = -1;
        for (unsigned i = 0; i < n; i++) {
            const char *f = rv_word(s, cells[i], 0);
            if (f && (!best || f < best)) { best = f; bi = (int)i; }
        }
        if (bi >= 0) return bi;
    }
    return -1;
}
#endif
