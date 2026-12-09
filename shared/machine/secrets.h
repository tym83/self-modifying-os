/* The secret filter (design 6.9): a deterministic set of patterns that
   strips passwords, keys and card numbers from text before the text is
   kept. The journal of the user's work, the task texts and the notes the
   models write into lineage records pass through it.

   Header-only and freestanding; secret_filter(s, n, cap) rewrites the
   NUL-terminated string s of length n in its buffer of cap bytes and
   returns the new length. A match is replaced by a marker, "[secret]" or
   "[card]"; when the buffer has no room for the whole marker it is cut
   short, never the text after it. The patterns, each checked by
   tests/m2/secrets.txt on the stand:

     1. a value after a secret-naming key: password, passwd, pwd, pass,
        passphrase, secret, token, api_key/api-key/apikey, access_key,
        private_key, auth, bearer, followed by ':', '=' or a space-separated
        "is"; the value runs to the next blank or quote, and a scheme word
        (Bearer, Basic) before it stays
     2. a PEM block, "-----BEGIN" to the "-----" after "-----END"
     3. tokens by their published prefixes: AKIA + 16 (AWS), ghp_ gho_ ghu_
        ghs_ ghr_ github_pat_ (GitHub), glpat- (GitLab), xoxb- xoxp- xoxa-
        xoxs- (Slack), sk- and sk_live_ / rk_live_ (OpenAI, Stripe), and
        JSON web tokens (eyJ...\.eyJ...)
     4. card numbers: 13 to 19 digits, single spaces or dashes allowed
        between them, that pass the Luhn check
     5. any other run of 32 or more characters of [A-Za-z0-9+/_-] (with up to
        two '=' of padding) that mixes
        upper case, lower case and digits (a base64 key). Lowercase hex,
        which is how the system writes its own hashes, is not matched. */
#ifndef SELFOS_SECRETS_H
#define SELFOS_SECRETS_H
#include <stddef.h>

static int sec_lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static int sec_digit(int c) { return c >= '0' && c <= '9'; }
static int sec_alnum(int c) { return sec_digit(c) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static int sec_b64(int c) { return sec_alnum(c) || c == '+' || c == '/' || c == '_' || c == '-'; }
static int sec_blank(int c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

/* does s[i..] start with w, ignoring case */
static int sec_word(const char *s, size_t n, size_t i, const char *w)
{
    size_t k = 0;
    for (; w[k]; k++)
        if (i + k >= n || sec_lower((unsigned char)s[i + k]) != w[k]) return 0;
    return 1;
}
static size_t sec_len(const char *w) { size_t k = 0; while (w[k]) k++; return k; }

/* replace s[a..b) with the marker within cap bytes; returns the new length */
static size_t sec_cap;
static size_t sec_cut(char *s, size_t n, size_t a, size_t b, const char *marker)
{
    size_t m = sec_len(marker), room = sec_cap - 1 - (n - (b - a));
    if (m > room) m = room;
    if (m > b - a) { /* the text after the match moves right */
        size_t grow = m - (b - a);
        for (size_t k = n + 1; k-- > b;) s[k + grow] = s[k];
    } else {
        size_t d = a + m;
        for (size_t k = b; k <= n; k++) s[d++] = s[k];
    }
    for (size_t k = 0; k < m; k++) s[a + k] = marker[k];
    return n - (b - a) + m;
}

static size_t sec_run(const char *s, size_t n, size_t i, int (*cls)(int))
{
    size_t j = i;
    while (j < n && cls((unsigned char)s[j])) j++;
    return j;
}

static int sec_luhn(const char *s, size_t a, size_t b, size_t *digits)
{
    int sum = 0, dbl = 0;
    size_t nd = 0;
    for (size_t k = b; k-- > a;) {
        int c = (unsigned char)s[k];
        if (!sec_digit(c)) continue;
        int d = c - '0';
        if (dbl) { d *= 2; if (d > 9) d -= 9; }
        sum += d;
        dbl = !dbl;
        nd++;
    }
    *digits = nd;
    return sum % 10 == 0;
}

static const char *const sec_keys[] = {"password", "passwd", "passphrase", "pwd", "pass", "secret", "token",
                                       "api_key", "api-key", "apikey", "access_key", "access-key",
                                       "private_key", "private-key", "auth", "bearer", 0};
static const char *const sec_prefix[] = {"akia", "ghp_", "gho_", "ghu_", "ghs_", "ghr_", "github_pat_",
                                         "glpat-", "xoxb-", "xoxp-", "xoxa-", "xoxs-", "sk_live_",
                                         "rk_live_", "sk-", 0};

static size_t secret_filter(char *s, size_t n, size_t cap)
{
    size_t i = 0;
    sec_cap = cap;
    while (i < n) {
        int c = (unsigned char)s[i];
        int start = i == 0 || !sec_alnum((unsigned char)s[i - 1]);
        /* 2: PEM */
        if (sec_word(s, n, i, "-----begin")) {
            size_t e = i + 10, end = n;
            for (; e + 8 <= n; e++)
                if (sec_word(s, n, e, "-----end")) {
                    size_t f = e + 8;
                    while (f + 5 <= n && !sec_word(s, n, f, "-----")) f++;
                    end = f + 5 <= n ? f + 5 : n;
                    break;
                }
            n = sec_cut(s, n, i, end, "[secret]");
            i += 8;
            continue;
        }
        /* 1: key, separator, value */
        if (start && (c | 32) >= 'a' && (c | 32) <= 'z') {
            size_t hit = 0;
            for (int k = 0; sec_keys[k]; k++)
                if (sec_word(s, n, i, sec_keys[k])) {
                    size_t e = i + sec_len(sec_keys[k]);
                    /* the key may be part of a name: db_password, GITHUB_TOKEN */
                    while (e < n && (sec_alnum((unsigned char)s[e]) || s[e] == '_' || s[e] == '-')) e++;
                    size_t v = e;
                    while (v < n && (s[v] == ' ' || s[v] == '\t' || s[v] == '"' || s[v] == '\'')) v++;
                    if (v < n && (s[v] == ':' || s[v] == '=')) v++;
                    else if (sec_word(s, n, v, "is ")) v += 3;
                    else if (!sec_word(s, n, i, "bearer") || v == e) break;
                    while (v < n && (s[v] == ' ' || s[v] == '\t' || s[v] == '"' || s[v] == '\'')) v++;
                    if (sec_word(s, n, v, "bearer ") || sec_word(s, n, v, "basic ")) {
                        while (v < n && !sec_blank((unsigned char)s[v])) v++;
                        while (v < n && sec_blank((unsigned char)s[v])) v++;
                    }
                    size_t w = v;
                    while (w < n && !sec_blank((unsigned char)s[w]) && s[w] != '"' && s[w] != '\'' && s[w] != ',' &&
                           s[w] != ';')
                        w++;
                    if (w > v) { n = sec_cut(s, n, v, w, "[secret]"); hit = v + 8 < n ? v + 8 : n; }
                    break;
                }
            if (hit) { i = hit; continue; }
        }
        /* 3: tokens by prefix */
        if (start) {
            size_t hit = 0;
            for (int k = 0; sec_prefix[k]; k++)
                if (sec_word(s, n, i, sec_prefix[k])) {
                    size_t e = sec_run(s, n, i + sec_len(sec_prefix[k]), sec_b64);
                    size_t body = e - i - sec_len(sec_prefix[k]);
                    if (body >= 16) { n = sec_cut(s, n, i, e, "[secret]"); hit = i + 8; }
                    break;
                }
            if (!hit && sec_word(s, n, i, "eyj")) {
                size_t e = i;
                int dots = 0;
                while (e < n && (sec_b64((unsigned char)s[e]) || s[e] == '.')) { dots += s[e] == '.'; e++; }
                if (dots >= 1 && e - i >= 24) { n = sec_cut(s, n, i, e, "[secret]"); hit = i + 8; }
            }
            if (hit) { i = hit; continue; }
        }
        /* 4: card numbers */
        if (start && sec_digit(c)) {
            size_t e = i, last = i;
            while (e < n) {
                if (sec_digit((unsigned char)s[e])) { last = ++e; continue; }
                if ((s[e] == ' ' || s[e] == '-') && e + 1 < n && sec_digit((unsigned char)s[e + 1]) &&
                    e > i && sec_digit((unsigned char)s[e - 1])) { e++; continue; }
                break;
            }
            size_t nd;
            if (!(last < n && sec_alnum((unsigned char)s[last])) && sec_luhn(s, i, last, &nd) && nd >= 13 && nd <= 19) {
                n = sec_cut(s, n, i, last, "[card]");
                i += 6;
                continue;
            }
        }
        /* 5: long mixed base64 runs */
        if (sec_b64(c) && (i == 0 || !sec_b64((unsigned char)s[i - 1]))) {
            size_t e = sec_run(s, n, i, sec_b64);
            for (int pad = 0; pad < 2 && e < n && s[e] == '='; pad++) e++;
            if (e - i >= 32) {
                int up = 0, lo = 0, dg = 0;
                for (size_t k = i; k < e; k++) {
                    int d = (unsigned char)s[k];
                    up |= d >= 'A' && d <= 'Z';
                    lo |= d >= 'a' && d <= 'z';
                    dg |= sec_digit(d);
                }
                if (up && lo && dg) { n = sec_cut(s, n, i, e, "[secret]"); i += 8; continue; }
            }
        }
        i++;
    }
    return n;
}
#endif
