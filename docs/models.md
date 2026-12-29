# Models

The seed carries three small models of three different families, one per kernel, and they run on the CPU through ggml inside the kernels (design 6.11). This document records how they were chosen: what was measured, the results, the choice, the smaller models of the same families that the QEMU stand runs, and what this means for the first machine (design section 16, question 1). The pins are in `tools/models.lock`.

## What was measured

Fourteen instruct and code models of six families were measured natively on the stand host, an 8-core AMD EPYC Genoa virtual machine with AVX-512 and 16 GB of memory. Everything ran on one pinned release of llama.cpp, tag `b13085` (commit `aa16847`), built with `GGML_NATIVE` and without OpenMP. The weights are GGUF files in Q4_K_M or Q8_0 from the families' own Hugging Face organisations. Meta and Google gate their repositories behind a licence form, so the Llama files come from `hugging-quants` and the Gemma file from `ggml-org`, the organisation of llama.cpp itself. `tools/modelbench/fetch.py` downloads every file at a fixed revision and refuses it unless its SHA-256 equals the hash the Hub records for that revision.

For each model `tools/modelbench/bench.sh` measures three things:

- **speed:** `llama-bench` with a 256-token prompt and 64 generated tokens, three repetitions, at 2 and at 4 threads;
- **memory:** the peak resident memory of `llama-server` with a 4096-token context and the weights read into memory rather than mapped, which is how the kernels hold them;
- **code quality:** 20 tasks taken from this repository, of the kinds a round asks for: six C functions of the time kernel, five Lisp functions of the graph kernel, four Amae rituals of the protocol and five unified diffs. Every answer comes from greedy decoding (temperature 0). `tools/modelbench/score.py` applies it to a fresh copy of the tree, builds the kernel or the protocol with the project's own toolchain and runs the task's test: a C driver, the Lisp function under SBCL, the Amae ritual under the pinned Amae runtime, or the build of the diff. The scorer was checked with written reference answers, which pass 20 of 20.

## Results

Prompt (pp) and generation (tg) speeds are in tokens per second. The last column is the time the 20 tasks took at 4 threads.

| Model | Family | Quant, MiB | Peak RSS, MiB | pp t2 / t4 | tg t2 / t4 | applied / built / passed | passed: C, Lisp, Amae, diff | 20 tasks, s |
|---|---|---|---|---|---|---|---|---|
| qwen2.5-coder-0.5b | qwen | Q8_0, 644 | 883 | 293 / 535 | 46.4 / 80.8 | 13 / 6 / 0 | 0, 0, 0, 0 | 75 |
| qwen2.5-coder-1.5b | qwen | Q4_K_M, 1065 | 1426 | 109 / 202 | 35.7 / 59.7 | 15 / 11 / 4 | 0, 1, 1, 2 | 71 |
| **qwen2.5-coder-3b** | qwen | Q4_K_M, 2007 | 2432 | 53 / 101 | 19.1 / 31.8 | 16 / 8 / **5** | 1, 0, 3, 1 | 144 |
| qwen3-1.7b | qwen | Q8_0, 1749 | 2964 | 77 / 147 | 15.4 / 27.2 | 17 / 11 / 2 | 1, 0, 1, 0 | 165 |
| llama-3.2-1b | llama | Q8_0, 1259 | 1771 | 116 / 227 | 20.2 / 35.9 | 14 / 6 / 0 | 0, 0, 0, 0 | 150 |
| llama-3.2-3b | llama | Q4_K_M, 1925 | 3078 | 52 / 101 | 19.6 / 33.2 | 16 / 8 / 1 | 0, 0, 1, 0 | 176 |
| granite-4.0-350m | granite | Q8_0, 360 | 728 | 369 / 705 | 59.4 / 99.8 | 11 / 5 / 0 | 0, 0, 0, 0 | 49 |
| **granite-4.0-1b** | granite | Q4_K_M, 976 | 1713 | 95 / 176 | 34.3 / 53.1 | 15 / 7 / **1** | 1, 0, 0, 0 | 83 |
| granite-4.2-3b | granite | Q4_K_M, 2140 | 2990 | 46 / 87 | 18.5 / 30.5 | 15 / 7 / 1 | 0, 0, 1, 0 | 214 |
| smollm2-360m | smollm | Q8_0, 368 | 1085 | 311 / 569 | 59.1 / 103.4 | 8 / 3 / 0 | 0, 0, 0, 0 | 125 |
| smollm2-1.7b | smollm | Q4_K_M, 1006 | 2728 | 92 / 175 | 33.2 / 53.8 | 13 / 6 / 1 | 0, 0, 1, 0 | 163 |
| **smollm3-3b** | smollm | Q4_K_M, 1826 | 2796 | 52 / 100 | 19.8 / 32.5 | 16 / 11 / **4** | 2, 0, 1, 1 | 241 |
| gemma-3-1b | gemma | Q4_K_M, 768 | 1121 | 140 / 265 | 31.0 / 52.7 | 14 / 8 / 0 | 0, 0, 0, 0 | 106 |
| ministral-3-3b | mistral | Q4_K_M, 2047 | 3199 | 48 / 92 | 19.3 / 30.2 | 16 / 3 / 2 | 0, 0, 2, 0 | 198 |

The speed runs of smollm3-3b, gemma-3-1b and ministral-3-3b overlapped with the single-threaded emulator measurement below, which kept one of the eight cores busy; their speeds may be a few percent low.

No model writes the kernels' Lisp well: only one Lisp task passed in the whole table. The dialect is small and unusual, and the models reach for `loop`, `return` and other forms it does not have. The Amae tasks went better than expected, because the prompt gives the language's rules and one example. Small models write code that applies and often builds, but rarely code that is right, so a round has to expect most candidates to fail its checks; this is why the author writes several.

## The choice

The rule was: rank the families by their best model's passed tasks, then by built answers, and keep a family only if it also has a model small enough for the emulated stand, because the scenarios must run the same families inside the kernels.

| Kernel | Seed model (first machine) | Stand model (QEMU) | Licence |
|---|---|---|---|
| time (C) | SmolLM3 3B, Q4_K_M | SmolLM2 1.7B Instruct, Q4_K_M | Apache-2.0 |
| graph (Lisp) | Qwen2.5-Coder 3B Instruct, Q4_K_M | Qwen2.5-Coder 1.5B Instruct, Q4_K_M | Qwen research licence (3B), Apache-2.0 (1.5B) |
| graph-b, later the relations kernel | Granite 4.0 1B, Q4_K_M | Granite 4.0 1B, Q4_K_M | Apache-2.0 |

Since the stand got KVM, it runs the models of this table (see "Sizes on the stand"); before that it ran the smallest model of each family: SmolLM2 360M, Qwen2.5-Coder 0.5B and Granite 4.0 350M.

Qwen2.5-Coder 3B passed the most tasks (5) and SmolLM3 3B came second (4, with the most C passes, so it writes for the C kernel). The third place was close. Ministral 3B passed two tasks but built only three answers of twenty, and its family has no smaller model for the stand. Llama 3.2 3B and both Granite models passed one task each; Llama built one answer more, but the smallest Llama needs 7.2 seconds per prompt token in the emulator, five times as long as Granite 350M, and its licence is not an open-source one. Granite takes the third kernel. Of the two Granite models with one pass, the 1B model is chosen: it is half the size of the 3B model and finished the tasks in less than half the time. Gemma 3 1B passed nothing.

The three seed models together need at most 2.8 GB at a time, because the author and the witness never hold their models at once (design 6.3).

## Sizes on the stand

At first the stand had no KVM, so its QEMU machine emulated every instruction (TCG). The cost of the in-kernel runner under emulation was measured with `qemu-x86_64 -cpu max` on one thread, with the runner built for x86-64-v2 (SSE4.2), which is faster under TCG than the AVX2 build (149 s and 177 s for the same 20 tokens):

| Model | Prompt, s per token | Generation, s per token |
|---|---|---|
| granite-4.0-350m | 1.5 | 3.0 |
| smollm2-360m | 2.0 | 3.2 |
| qwen2.5-coder-0.5b | 2.4 | 4.4 |
| llama-3.2-1b | 7.2 | not measured |

A candidate of 200 tokens therefore took about ten minutes to write in the emulator, and a round with three candidates and a review took one to two hours, so the stand ran the smallest model of each chosen family: SmolLM2 360M, Qwen2.5-Coder 0.5B and Granite 4.0 350M.

These models did not carry scenario 15 through a single round. In its run on the KVM stand the first round was rejected because the chosen memmove gave wrong results, and the next three rounds were aborted because no candidate could be used: the answers only changed the layout of the code and compiled to the same machine code, called functions that lispc does not have (`min`), assigned to a function call (`setf` of `(self-b)`) or did not define the function at all. After three aborted rounds in a row the protocol paused the rounds.

The stand machine now runs under KVM, and there the runner is built for AVX2 (x86-64-v3; the Makefile picks it when `SELFOS_ACCEL=kvm`, and keeps SSE4.2 for TCG). Under KVM the first candidate of a round, 463 prompt tokens and 136 answer tokens of Qwen2.5-Coder 1.5B, took 797 s with the SSE4.2 build and 64 s with the AVX2 build, with the same answer, because ggml has no fast SSE path for Q4_K weights. With this speed the stand moved to the next size of each family: SmolLM2 1.7B for time, Qwen2.5-Coder 1.5B for graph and Granite 4.0 1B, the seed model itself, for graph-b. All three passed at least one task of the measurement above, where none of the smaller three passed any. The small models stay pinned in `tools/models.lock` as measured models.

The larger models need a larger model slot. SmolLM2 1.7B has no grouped-query attention: every layer keeps keys and values of all 32 heads, so with the 2048-token context of the runner its KV cache takes 768 MiB in single precision, and the compute buffers of one batch need several hundred MiB more, besides 1 GB of weights. A q35 machine keeps at most 2.75 GiB of RAM below its PCI hole, so the slot's region moved above 4 GiB, to 4-7 GiB (`MODEL_BASE` and `MODEL_SIZE` in `shared/spec.md`), and the stand machine has 5.25 GiB. Only the slot's 2 MiB scratch, where the handoff writes the model CPU's first page tables, stack and boot info, stays below 4 GiB, because the handoff's trampoline loads that page table in 32-bit mode.

The kernels on the first machine run the seed set. Both sets are pinned in `tools/models.lock`; `make MODEL_SET=seed` builds kernels with the seed pins.

## The runner inside the kernels

The kernels do not run llama.cpp. `shared/infer/` is a small runner on ggml from the same pinned commit: a GGUF reader, the byte-level BPE tokenizer, the forward pass of the llama, qwen2, qwen3 and granite architectures, and the chat templates of the families. ggml is built freestanding with musl's mathematics (`tools/build-infer.sh`), with one thread and no threads library. It was checked against llama.cpp on the stand host: the tokens of a prompt are identical, and the greedy text is identical to llama.cpp's for Qwen2.5-Coder 0.5B (60 tokens), Qwen2.5-Coder 1.5B and SmolLM2 360M. For Granite 4.0 350M the first 30 tokens are identical and then the two programs pick different tokens at a near tie (the two candidates differ by 0.02 in log-probability), which is a rounding difference, not an error.

## The first machine (design section 16, question 1)

From these measurements, the first machine needs:

- **CPU:** 16 hardware threads with AVX2 (AVX-512 helps): half for the lead kernel and four each for the author and the witness. At four threads the 3B seed models read a prompt at about 100 tokens per second and write about 32 tokens per second on a current server core, so five candidates with a 1,500-token prompt take about a minute, far inside the two-hour limit of step 2.
- **Memory:** 32 GB. The table of design 6.3 gives 8 GB to the lead and 8 GB each to the author and the witness, plus the model memory; the largest seed model needs 2.8 GB with a 4096-token context, and only one model is loaded at a time, so 27 GB are in use at the most.
- **No GPU.** Integrated graphics for the screen, as design 6.3 says.

## Reproducing

On the stand host, with llama.cpp built at the pinned tag:

    python3 tools/modelbench/fetch.py ~/m2/models
    tools/modelbench/bench.sh ~/m2/deps-llama.cpp/build/bin ~/m2/models . ~/m2/results
    python3 tools/modelbench/report.py ~/m2/results ~/m2/models/pins.json
