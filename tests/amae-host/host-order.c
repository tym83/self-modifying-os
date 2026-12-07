/* Regression checks of a kernel's Amae host (spec section 6), built once per
 * kernel against that kernel's module-host.h (-DHOST=...). The module is
 * played by C code behind the host's call hook, so the checks see exactly
 * the events the host delivers and the imports it accepts.
 *
 *   order  pending answer, letter, space, presence, two due timers and
 *          continue arrive in the normative order, timers by deadline
 *   space  a module whose send is refused again inside its space step
 *          receives a second space event once the queue drains
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include HOST

static uint8_t memory[65536];
static uint32_t kinds[64], nkinds;
static int resend; /* the module's behaviour on a space event */
static struct amae_host host;

static uint8_t *engine_memory(void *engine, uint32_t *size)
{
    (void)engine;
    *size = sizeof memory;
    return memory;
}

static int engine_call(void *engine, const char *name, unsigned argc, const uint32_t *argv, uint32_t *result)
{
    (void)engine;
    (void)argc;
    if (!strcmp(name, "amae_alloc")) {
        *result = 1024;
        return 0;
    }
    if (strcmp(name, "amae_step")) return -1;
    struct so_event header;
    memcpy(&header, memory + argv[0], sizeof header);
    kinds[nkinds++] = header.kind;
    if (header.kind == SO_EVENT_TIMER) {
        uint64_t deadline;
        memcpy(&deadline, memory + argv[0] + sizeof header, 8);
        kinds[nkinds - 1] |= (uint32_t)deadline << 8;
    }
    if (header.kind == SO_EVENT_SPACE && resend) {
        /* fill the queue again, then one more send that is refused */
        memcpy(memory, "x", 1);
        while (amae_import(&host, 0, 1, 1, 0, 1) == 1)
            ;
    }
    *result = 0;
    return 0;
}

static void console(uint32_t stream, const uint8_t *bytes, uint32_t length)
{
    (void)stream; (void)bytes; (void)length;
}

static void reset(void)
{
    memset(&host, 0, sizeof host);
    host.memory = engine_memory;
    host.call = engine_call;
    host.console = console;
    host.service = 1;
    nkinds = 0;
}

static int check_order(void)
{
    reset();
    struct amae_debt *d = &host.debt;
    /* two due timers armed out of deadline order, and one not yet due */
    amae_import(&host, 1, 50, 0, 0, 0);
    amae_import(&host, 1, 20, 0, 0, 0);
    amae_import(&host, 1, 900, 0, 0, 0);
    amae_import(&host, 2, 7, 0, 0, 0);
    d->requests[0].state = REQUEST_ANSWERED;
    d->requests[0].length = 4;
    d->incoming[0].peer = 2; d->incoming[0].kind = 1; d->incoming[0].length = 1;
    d->in_count = 1;
    /* a refused send leaves a space event owed */
    memcpy(memory, "x", 1);
    while (amae_import(&host, 0, 2, 1, 0, 1) == 1)
        ;
    d->out_count--;
    host.hears = 2;
    d->more = 1;
    uint32_t result;
    for (int i = 0; i < 16; i++) {
        int r = amae_poll(&host, 100, &result);
        if (r < 0) return 1;
        if (!r) break;
        d->more = 1; /* continue stays pending, so it must come last */
        if ((kinds[nkinds - 1] & 0xff) == SO_EVENT_CONTINUE) break;
    }
    static const uint32_t want[] = {SO_EVENT_ANSWER, SO_EVENT_LETTER, SO_EVENT_SPACE, SO_EVENT_PRESENCE,
                                    SO_EVENT_TIMER | 20 << 8, SO_EVENT_TIMER | 50 << 8, SO_EVENT_CONTINUE};
    int ok = nkinds == sizeof want / sizeof want[0];
    for (unsigned i = 0; ok && i < nkinds; i++) ok = kinds[i] == want[i];
    printf("order:");
    for (unsigned i = 0; i < nkinds; i++) {
        static const char *n[] = {"?", "start", "letter", "space", "timer", "answer", "presence", "continue"};
        printf(" %s", n[(kinds[i] & 0xff) < 8 ? kinds[i] & 0xff : 0]);
        if ((kinds[i] & 0xff) == SO_EVENT_TIMER) printf("@%u", kinds[i] >> 8);
    }
    printf(" -> %s\n", ok ? "ok" : "WRONG");
    return !ok;
}

static int check_space(void)
{
    reset();
    struct amae_debt *d = &host.debt;
    memcpy(memory, "x", 1);
    while (amae_import(&host, 0, 1, 1, 0, 1) == 1)
        ;
    resend = 1;
    uint32_t result;
    unsigned spaces = 0;
    for (int round = 0; round < 3; round++) {
        d->out_count = 0; /* the kernel drained the queue */
        int r = amae_poll(&host, 1, &result);
        if (r < 0) return 1;
        if (r && kinds[nkinds - 1] == SO_EVENT_SPACE) spaces++;
    }
    resend = 0;
    int ok = spaces == 3 && d->blocked;
    printf("space: %u space events while the module stays refused, blocked=%u -> %s\n", spaces, d->blocked,
           ok ? "ok" : "WRONG");
    return !ok;
}

int main(void)
{
    int bad = check_order() + check_space();
    printf("%s %s\n", bad ? "FAIL" : "PASS", HOST);
    return bad;
}
