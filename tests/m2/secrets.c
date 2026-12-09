/* Runs the kernels' secret filter (shared/machine/secrets.h) on the cases of
   tests/m2/secrets.txt; "\n" in a case stands for a newline. Prints one line
   per failed case and exits with the number of failures. */
#include <stdio.h>
#include <string.h>
#include "../../shared/machine/secrets.h"

static void unescape(char *s)
{
    char *d = s;
    for (; *s; s++) {
        if (s[0] == '\\' && s[1] == 'n') { *d++ = '\n'; s++; }
        else *d++ = *s;
    }
    *d = 0;
}

int main(int argc, char **argv)
{
    FILE *f = fopen(argc > 1 ? argv[1] : "tests/m2/secrets.txt", "r");
    if (!f) return 99;
    char line[2048];
    int bad = 0, n = 0;
    while (fgets(line, sizeof line, f)) {
        if (line[0] == '#' || line[0] == '\n') continue;
        line[strcspn(line, "\n")] = 0;
        char *tab = strchr(line, '\t');
        if (!tab) continue;
        *tab = 0;
        char in[2048], want[2048];
        snprintf(in, sizeof in, "%s", line);
        snprintf(want, sizeof want, "%s", tab + 1);
        unescape(in);
        unescape(want);
        size_t len = secret_filter(in, strlen(in), sizeof in);
        n++;
        if (strcmp(in, want) || len != strlen(want)) {
            printf("secrets FAIL in=[%s] got=[%s] want=[%s]\n", line, in, want);
            bad++;
        }
    }
    printf("secrets %d/%d cases\n", n - bad, n);
    return bad;
}
