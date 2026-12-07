/* Exercise original imports and asynchronous host debt, without rewriting Wasm. */
static int abi_fixture(struct amae_host *h, const char *kernel,
                       void (*report)(const char *, ...))
{
    uint32_t result = 0;
    if (h->call(h->engine, "amae_init", 0, 0, &result)) return -1;
    report("ABI %s init %u\n", kernel, result);
    while (h->debt.request_count) {
        uint32_t request = h->debt.requests[0].id;
        if (amae_poll(h, 1, &result) < 0) return -1;
        report("ABI %s answer %u %u\n", kernel, request, result);
    }
    h->debt.more = 1;
    if (amae_poll(h, 2, &result) < 0) return -1;
    report("ABI %s continue %u\n", kernel, result);
    if (amae_poll(h, 3, &result) < 0) return -1;
    report("ABI %s continue %u\n", kernel, result);
    struct amae_letter *letter = &h->debt.incoming[h->debt.in_count++];
    letter->peer = 7; letter->kind = 1; letter->length = 5;
    memcpy(letter->bytes, "hello", 5);
    if (amae_poll(h, 4, &result) < 0) return -1;
    report("ABI %s letter %u\n", kernel, result);
    report("ABI %s debt %u %lu %u %u\n", kernel, h->debt.timer_count,
           h->debt.timers[0], h->debt.request_count, h->debt.out_count);
    if (h->debt.out_count) {
        letter = &h->debt.outgoing[0];
        report("ABI %s send %u %u %u %02x%02x%02x%02x%02x\n", kernel,
               letter->peer, letter->kind, letter->length, letter->bytes[0],
               letter->bytes[1], letter->bytes[2], letter->bytes[3], letter->bytes[4]);
    }
    uint32_t words[2];
    uint8_t *memory = amae_range(h, 0, sizeof words);
    if (!memory) return -1;
    memcpy(words, memory, sizeof words);
    report("ABI %s state %u %u\n", kernel, words[0], words[1]);
    return (int)result;
}
