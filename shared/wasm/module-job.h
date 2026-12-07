/* Migration exercise driver. Scheduling is supplied by each kernel.
   JOB_KERNEL is the kernel ID of the host (a run-time value in graph, which
   also runs as graph-b); JOB_TIME is 1 only in the time kernel. */
struct module_job {
    struct amae_host host;
    uint64_t run, sequence, module_id;
    uint32_t steps, limit, mode;
    int active;
};
static struct module_job job;
static uint32_t job_presence(void)
{
#if JOB_TIME
    return module_hears;
#else
    const volatile struct so_status *status = (const void *)(uintptr_t)(SO_STATUS_BASE + JOB_KERNEL * 4096);
    return status->hears;
#endif
}

static uint64_t snapshot_continue(uint64_t hash, const void *bytes, uint32_t length)
{
    const uint8_t *p = bytes;
    while (length--) hash = (hash ^ *p++) * UINT64_C(1099511628211);
    return hash;
}
static uint64_t snapshot_checksum(const void *bytes, uint32_t length)
{
    return snapshot_continue(UINT64_C(14695981039346656037), bytes, length);
}
/* The migration target: the next running partition after this kernel, in
   kernel-ID order (spec section 7). */
static uint32_t job_next_kernel(void)
{
    const struct so_ptable *table = (const void *)(uintptr_t)SO_PTABLE_ADDR;
    for (uint32_t step = 1; step < SO_KERNEL_COUNT; step++) {
        uint32_t k = (JOB_KERNEL + step) % SO_KERNEL_COUNT;
        if (table->parts[k].state == SO_PART_RUNNING) return k;
    }
    return JOB_KERNEL;
}
static int job_binary(uint64_t id, const uint8_t **bytes, uint32_t *length)
{
    if (id == snapshot_checksum(migration_bytes, sizeof migration_bytes)) {
        *bytes = migration_bytes; *length = sizeof migration_bytes; return 0;
    }
    for (unsigned i = 0; i < WASM_CASE_COUNT; i++) {
        const struct wasm_case *candidate = &wasm_cases[i];
        if (id == snapshot_checksum(candidate->bytes, candidate->size)) {
            *bytes = candidate->bytes; *length = candidate->size; return 0;
        }
    }
    return -1;
}
static struct so_snapshot *snapshot_slot(unsigned writer, unsigned slot)
{
    return (void *)(uintptr_t)(SO_CONTEXT_BASE + (writer * 2 + slot) * SO_SNAPSHOT_SLOT_SIZE);
}
static const struct so_snapshot *snapshot_newest(void)
{
    const struct so_snapshot *best = 0;
    uint64_t sequence = 0;
    for (unsigned k = 0; k < SO_KERNEL_COUNT; k++) for (unsigned i = 0; i < 2; i++) {
        const struct so_snapshot *s = snapshot_slot(k, i);
        uint64_t n = __atomic_load_n(&s->sequence, __ATOMIC_ACQUIRE);
        if (n && n > sequence && s->magic == SO_SNAPSHOT_MAGIC) { best = s; sequence = n; }
    }
    return best;
}
/* Header plausibility only; the checksum is checked over the private copy. */
static int snapshot_header_valid(const struct so_snapshot *s)
{
    return s->magic == SO_SNAPSHOT_MAGIC && s->source < SO_KERNEL_COUNT && s->target < SO_KERNEL_COUNT &&
        s->memory_bytes && !(s->memory_bytes & 65535) && s->debt_bytes == sizeof(struct amae_debt) &&
        s->memory_bytes <= SO_SNAPSHOT_SLOT_SIZE - sizeof *s - s->debt_bytes &&
        s->memory_bytes / 65536 <= s->limit;
}
static void job_publish(uint32_t phase, uint32_t target)
{
    if (JOB_REPLAY) return;
    unsigned older = snapshot_slot(JOB_KERNEL, 0)->sequence > snapshot_slot(JOB_KERNEL, 1)->sequence;
    struct so_snapshot *s = snapshot_slot(JOB_KERNEL, older);
    const struct so_snapshot *latest = snapshot_newest();
    uint64_t sequence = latest ? latest->sequence + 1 : 1;
    uint32_t size;
    uint8_t *memory = job.host.memory(job.host.engine, &size);
    if (!memory || size > SO_SNAPSHOT_SLOT_SIZE - sizeof *s - sizeof job.host.debt)
        JOB_FATAL("snapshot capacity");
    __atomic_store_n(&s->sequence, 0, __ATOMIC_RELEASE);
    memcpy(s + 1, &job.host.debt, sizeof job.host.debt);
    memcpy((uint8_t *)(s + 1) + sizeof job.host.debt, memory, size);
    s->magic = SO_SNAPSHOT_MAGIC; s->run = job.run;
    s->source = JOB_KERNEL; s->target = target; s->steps = job.steps;
    s->limit = job.limit; s->memory_bytes = size; s->debt_bytes = sizeof job.host.debt;
    s->phase = phase; s->launch_mode = job.mode; s->module_id = job.module_id;
    s->checksum = snapshot_checksum(s + 1, sizeof job.host.debt + size);
    __atomic_store_n(&s->sequence, sequence, __ATOMIC_RELEASE);
    job.sequence = sequence;
    JOB_REPORT("SNAP kernel=%u run=%lu seq=%lu steps=%u phase=%u target=%u address=%lx bytes=%u timers=%u requests=%u letters=%u\n",
        JOB_KERNEL, job.run, sequence, job.steps, phase, target, (uint64_t)(uintptr_t)s,
        size, job.host.debt.timer_count, job.host.debt.request_count, job.host.debt.in_count);
}
/* Acquire the sequence, copy header, debt and memory into the new instance,
   check the checksum over that private copy and acquire the sequence again;
   a changed sequence or a bad checksum discards the copy (spec section 7). */
static void job_restore(const struct so_snapshot *live)
{
    struct so_snapshot header;
    uint64_t sequence = 0;
    uint8_t *memory = 0;
    uint32_t size = 0;
    int attempt;
    for (attempt = 0; attempt < 3; attempt++) {
        sequence = __atomic_load_n(&live->sequence, __ATOMIC_ACQUIRE);
        memcpy(&header, live, sizeof header);
        if (!sequence || header.sequence != sequence || !snapshot_header_valid(&header)) continue;
        const uint8_t *binary;
        uint32_t binary_size;
        if (job_binary(header.module_id, &binary, &binary_size)) JOB_FATAL("snapshot module not in boot image");
        job_close(&job.host);
        memset(&job, 0, sizeof job);
        job.limit = header.limit;
        if (job_open(&job.host, job.limit, binary, binary_size)) JOB_FATAL("module restore allocation");
        if (job_resize(&job.host, header.memory_bytes)) JOB_FATAL("module restore memory size");
        memory = job.host.memory(job.host.engine, &size);
        if (size != header.memory_bytes) JOB_FATAL("module restore memory mismatch");
        memcpy(&job.host.debt, live + 1, sizeof job.host.debt);
        memcpy(memory, (const uint8_t *)(live + 1) + sizeof job.host.debt, size);
        uint64_t checksum = snapshot_continue(snapshot_checksum(&job.host.debt, sizeof job.host.debt), memory, size);
        if (checksum == header.checksum && __atomic_load_n(&live->sequence, __ATOMIC_ACQUIRE) == sequence) break;
    }
    if (attempt == 3) JOB_FATAL("snapshot unreadable: changed or damaged during three copies");
    const struct so_snapshot *s = &header;
    if (job.host.debt.timer_count > AMAE_QUEUE || job.host.debt.request_count > AMAE_QUEUE ||
        job.host.debt.in_count > AMAE_QUEUE || job.host.debt.out_count > AMAE_QUEUE)
        JOB_FATAL("snapshot queue counts");
    job.run = s->run; job.steps = s->steps; job.mode = s->launch_mode; job.module_id = s->module_id;
    job.sequence = sequence; job.active = 1;
    if (!JOB_REPLAY) {
        JOB_REPORT("MODULE instance kernel=%u run=%lu memory=%lx\n", JOB_KERNEL, job.run, (uint64_t)(uintptr_t)memory);
        JOB_REPORT("RESTORE kernel=%u run=%lu seq=%lu steps=%u\n", JOB_KERNEL, job.run, sequence, job.steps);
    }
    job_publish(SO_SNAPSHOT_CHECKPOINT, JOB_KERNEL);
}
static unsigned job_string(uint8_t *buffer, unsigned offset, const char *text)
{
    uint32_t length = (uint32_t)strlen(text);
    memcpy(buffer + offset, &length, 4);
    memcpy(buffer + offset + 4, text, length);
    return (offset + 4 + length + 3) & ~3u;
}
static void job_begin(unsigned mode, uint64_t now)
{
    uint64_t run = job.run + 1;
    job_close(&job.host);
    memset(&job, 0, sizeof job);
    job.limit = 16; job.mode = mode; job.run = run;
    job.module_id = snapshot_checksum(migration_bytes, sizeof migration_bytes);
    if (job_open(&job.host, job.limit, migration_bytes, sizeof migration_bytes)) JOB_FATAL("module launch");
    uint32_t result;
    if (job.host.call(job.host.engine, "amae_init", 0, 0, &result) || result)
        JOB_FATAL("module init");
    uint8_t event[512];
    memset(event, 0, sizeof event);
    struct so_event header = {SO_EVENT_START, 0, now};
    struct so_event_start_prefix prefix = {SO_AMAE_INTERFACE_VERSION, 1};
    memcpy(event, &header, sizeof header); memcpy(event + 16, &prefix, sizeof prefix);
    unsigned length = job_string(event, 24, "migration");
    struct so_event_start_tail tail = {0, SO_AMAE_DEFAULT_BUDGET, job.limit,
        SO_AMAE_ABSENCE_NS, UINT64_C(0x123456789abcdef0), 0, 3};
    memcpy(event + length, &tail, sizeof tail); length += sizeof tail;
    length = job_string(event, length, "AMAE_CLOCK"); length = job_string(event, length, "monotonic");
    length = job_string(event, length, "AMAE_FATE"); length = job_string(event, length, "test");
    length = job_string(event, length, "AMAE_DETERMINISTIC"); length = job_string(event, length, "1");
    job.host.debt.now = now;
    job.host.debt.presence_mask = job_presence();
    if (amae_deliver(&job.host, event, length, &result) || result > 1) JOB_FATAL("module start event");
    job.active = 1;
    uint32_t memory_size;
    if (!JOB_REPLAY) JOB_REPORT("MODULE instance kernel=%u run=%lu memory=%lx\n", JOB_KERNEL, job.run,
        (uint64_t)(uintptr_t)job.host.memory(job.host.engine, &memory_size));
    job_publish(SO_SNAPSHOT_CHECKPOINT, JOB_KERNEL);
}
/* Operations: 1 one scheduled step, 2 reference launch, 3 migrating launch,
   4 successor claim (only after the source CPUs have been stopped). */
static uint64_t job_work(unsigned operation, uint64_t now)
{
    if (operation == 5) { job_restore((const void *)(uintptr_t)now); return 0; }
    if (operation == 6) {
        if (!job.host.engine) return 0;
        uint32_t size;
        uint8_t *memory = job.host.memory(job.host.engine, &size);
        return snapshot_checksum(memory, size) ^ snapshot_checksum(&job.host.debt, sizeof job.host.debt)
            ^ job.run ^ job.module_id ^ ((uint64_t)job.steps << 32) ^ ((uint64_t)job.active << 63);
    }
    if (operation == 7) {
        const struct so_snapshot *owner = (const void *)(uintptr_t)now;
        if (owner->run == job.run && owner->source != JOB_KERNEL && owner->sequence > job.sequence) {
            job.active = 0; job.sequence = owner->sequence;
        }
        return 0;
    }
    if (operation == 2 || operation == 3 || operation == 8) {
        if (job.active) return 1;
        job_begin(operation == 8 ? 2 : operation == 3, now);
        return 0;
    }
#if !JOB_TIME
    const struct so_snapshot *latest = snapshot_newest();
    if (latest && latest->sequence > job.sequence && latest->phase != SO_SNAPSHOT_DONE) {
        int transfer = latest->phase == SO_SNAPSHOT_TRANSFER && latest->target == JOB_KERNEL;
        int takeover = operation == 4 && latest->phase == SO_SNAPSHOT_CHECKPOINT && latest->source != JOB_KERNEL;
        if (transfer || takeover) job_restore(latest);
    }
#endif
    if (operation == 4 || !job.active) return 0;
    if (now < job.host.debt.now) now = job.host.debt.now;
    uint32_t result = 0;
    int ran;
    uint32_t changed = (job.host.debt.presence_mask ^ job_presence()) & 7;
    if (changed) {
        unsigned peer = 0;
        while (!(changed & (1u << peer))) peer++;
        struct { struct so_event header; struct so_event_presence body; } event = {
            {SO_EVENT_PRESENCE, 0, now}, {peer, (job_presence() >> peer) & 1}
        };
        ran = amae_deliver(&job.host, &event, sizeof event, &result) ? -1 : 1;
        if (ran > 0) job.host.debt.presence_mask ^= 1u << peer;
    } else ran = amae_poll(&job.host, now, &result);
    if (ran < 0 || (result > 1 && result < SO_AMAE_EXIT_BASE)) {
        JOB_REPORT("MODULE error kernel=%u run=%lu code=%u\n", JOB_KERNEL, job.run, result);
        job.active = 0;
        return 0;
    }
    if (!ran) return 0;
    uint8_t *memory = amae_range(&job.host, 0, 4);
    uint32_t previous = job.steps;
    memcpy(&job.steps, memory, 4);
    if (job.steps == 1000 && previous != 1000) {
        struct amae_letter *letter = &job.host.debt.incoming[job.host.debt.in_count++];
        letter->peer = 7; letter->kind = 1; letter->length = 4;
        memcpy(letter->bytes, "debt", 4);
    }
    if (result >= SO_AMAE_EXIT_BASE) {
        job_publish(SO_SNAPSHOT_DONE, JOB_KERNEL);
        job.active = 0;
        return 0;
    }
    if (job.mode && previous != job.steps &&
        ((JOB_KERNEL == 0 && job.mode == 1 && job.steps == 1000) || (JOB_KERNEL == 1 && job.steps == 2000))) {
        job_publish(SO_SNAPSHOT_TRANSFER, job_next_kernel());
        job.active = 0;
    } else if (previous != job.steps && job.steps % 100 == 0) {
        job_publish(SO_SNAPSHOT_CHECKPOINT, JOB_KERNEL);
    }
    return 0;
}
