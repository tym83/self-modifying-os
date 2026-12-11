/* Host test of the review answer reading (shared/machine/review.h). */
#include <stdio.h>
#include <string.h>
#include "../../shared/machine/review.h"

static const char *const cells[] = {"pages", "segments", "single-address-space", "capabilities", "queues", "market",
                                    "timetable", "dataflow", "log", "tables", "recursion", "unix"};
#define N (sizeof cells / sizeof *cells)
static int bad;

static void expect(const char *ans, int verdict, const char *cell)
{
    int v = rv_verdict(ans), c = rv_cell(ans, cells, N);
    const char *got = c < 0 ? "none" : cells[c];
    if (v != verdict || strcmp(got, cell)) {
        printf("FAIL %-60.60s verdict %d (want %d) cell %s (want %s)\n", ans, v, verdict, got, cell);
        bad++;
    }
}

int main(void)
{
    expect("VERDICT: ACCEPT\nCELL: tables", 1, "tables");
    expect("VERDICT: REJECT\nCELL: unix", 0, "unix");
    expect("verdict: accept\ncell: single-address-space", 1, "single-address-space");
    expect("**VERDICT:** ACCEPT\n**CELL:** log", 1, "log");
    expect("reject", 0, "none");                     /* the 2-token answer of the stand: no cell, not "unix" */
    expect("Reject.", 0, "none");
    expect("The candidate is rejected: it is unix-like.", 0, "none");
    expect("VERDICT: ACCEPT", 1, "none");
    expect("accept, queues", 1, "queues");
    expect("VERDICT: ACCEPT\nThe loop is a plain log of steps.\nCELL: recursion", 1, "recursion");
    expect("I accept this. It is unacceptable otherwise.", 1, "none");
    expect("VERDICT: ACCEPT but I reject the second candidate", 0, "none");
    expect("", -1, "none");
    expect("Looks fine to me.", -1, "none");
    expect("CELL: dataflow", -1, "dataflow");
    expect("catalog of tables", -1, "tables");
    expect("blogging", -1, "none");                   /* "log" inside a word is not a cell */
    if (bad) return 1;
    puts("review-parse ok");
    return 0;
}
