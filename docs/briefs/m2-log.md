# Milestone 2: work log

## 2026-12-08 — part 2A, measurement and choice

**llama.cpp.** Tag `b13085` (commit `aa16847`) was cloned on the stand into
`~/m2/deps-llama.cpp` and built natively with `GGML_NATIVE=ON` and without
OpenMP; `llama-bench`, `llama-server`, `llama-completion` and
`llama-tokenize` come from that build. The commit is the first line of
`tools/models.lock`.

**Weights.** `tools/modelbench/fetch.py` downloaded 14 GGUF files at fixed
revisions and checked every SHA-256 against the Hub's LFS record before
keeping it (`~/m2/models/pins.json`). Meta's and Google's repositories are
gated, so the Llama files are `hugging-quants` conversions and the Gemma file
is `ggml-org`'s.

**Scorer.** 20 tasks in `tools/modelbench/tasks.py`, run by
`tools/modelbench/run.py` through `llama-server` at temperature 0 and scored
by `tools/modelbench/score.py` on a fresh copy of the tree with the project's
own build. The reference answers in `tools/modelbench/reference/` pass 20 of
20. Three scorer faults were found on the first model and fixed before the
full run: answers whose code starts on the fence line (```` ```ritual f x ````),
unchanged functions that passed their tests (the C tasks now require the
asked technique, for example 64-bit words), and `--no-mmap`, which this
release spells `--load-mode none`.

**Run.** `bench.sh` over all 14 models, one at a time, took about an hour.
The driver died once in the middle of smollm3-3b: a `pkill -x llama-server`
of a side check also killed the bench's server. The remaining three models
were run again from the beginning of smollm3-3b; their speed runs overlapped
with the single-threaded emulator measurement (`docs/models.md` says so).

**Emulator cost.** `qemu-user` (QEMU 8.2.2, the same as the stand's
`qemu-system`) was installed on the stand to measure the in-kernel runner
under TCG without a whole machine: 1.5 to 2.4 s per prompt token and 3.0 to
4.4 s per generated token for the 350M to 0.5B models, 7.2 s per prompt token
for Llama 3.2 1B. The runner built for x86-64-v2 is faster under TCG than the
AVX2 build (149 s against 177 s for the same 20 tokens), so the kernels build
it for x86-64-v2.

**Choice.** Qwen2.5-Coder 3B (5 passed), SmolLM3 3B (4) and Granite 4.0 1B
(1) for the seed; Qwen2.5-Coder 0.5B, SmolLM2 360M and Granite 4.0 350M on
the stand. The reasons and the table are in `docs/models.md`; the answer to
design question 1 is in section 16 of both design files.
