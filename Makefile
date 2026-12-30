# Builds the handoff blob, the kernels and the boot ISO.
# Run on the stand VM, not on a workstation (see README.md).
#
# Pinned tools: gcc/binutils of Ubuntu 24.04, SBCL 2:2.2.9-1ubuntu2 (runs the
# Lisp compiler of the graph kernel), Limine 11.4.1 (binary release), QEMU 8.2.2.

B := build
LIMINE_DIR ?= $(HOME)/tools/limine-11.4.1
SBCL_VERSION := 2.2.9.debian
SPEC_H := shared/gen/selfos.h

# Reproducible builds (tools/repro-check.sh): a fixed timestamp for every tool
# that records one, no build path in any output, inputs in sorted order.
SOURCE_DATE_EPOCH ?= 1700000000
export SOURCE_DATE_EPOCH
export LC_ALL := C
export TZ := UTC
REPRO := -ffile-prefix-map=$(CURDIR)=.
# the files a kernel's source tree hash covers (tools/tree-hash.py); tests
# live outside it (invariant 5)
SOURCE_TREE := Makefile boot kernels shared tools

HO_CFLAGS := -O2 -std=gnu11 -ffreestanding -nostdlib -fno-stack-protector -fpie -fvisibility=hidden \
	-mno-red-zone -mgeneral-regs-only -fno-asynchronous-unwind-tables -fno-jump-tables \
	-fno-tree-loop-distribute-patterns -fno-builtin -Wall -Wextra -Werror $(REPRO)
TIME_CFLAGS := -O2 -std=gnu11 -ffreestanding -nostdlib -fno-stack-protector -fno-pie -mcmodel=small \
	-mno-red-zone -mgeneral-regs-only -fno-asynchronous-unwind-tables -fno-builtin -Wall -Wextra -Werror $(REPRO)
LDFLAGS := -nostdlib -static -z max-page-size=0x1000 --no-dynamic-linker

.PHONY: all check clean m1a-images m1b-images host-check FORCE
all: $(B)/selfos.iso

check: all
	tools/check-shared.sh
	tools/check-inv2.sh $(B)/time.elf $(B)/graph-g1.elf $(B)/graph-g2.elf

# ---- handoff blob: linked at two bases; identical bytes prove position independence
HO_SRC := shared/handoff/handoff.c shared/handoff/handoff_head.S shared/handoff/handoff.ld $(SPEC_H)
$(B)/handoff.bin: $(HO_SRC) shared/handoff/ACCEPTED
	mkdir -p $(B)/handoff
	gcc $(HO_CFLAGS) -c shared/handoff/handoff.c -o $(B)/handoff/handoff.o
	gcc $(HO_CFLAGS) -c shared/handoff/handoff_head.S -o $(B)/handoff/head.o
	ld $(LDFLAGS) -T shared/handoff/handoff.ld --defsym=BASE=0 -o $(B)/handoff/h0.elf $(B)/handoff/head.o $(B)/handoff/handoff.o
	ld $(LDFLAGS) -T shared/handoff/handoff.ld --defsym=BASE=0x200000 -o $(B)/handoff/h1.elf $(B)/handoff/head.o $(B)/handoff/handoff.o
	objcopy -O binary -j .blob $(B)/handoff/h0.elf $(B)/handoff/h0.bin
	objcopy -O binary -j .blob $(B)/handoff/h1.elf $(B)/handoff/h1.bin
	cmp $(B)/handoff/h0.bin $(B)/handoff/h1.bin || { echo "handoff blob depends on its load address"; exit 1; }
	cp $(B)/handoff/h0.bin $@
	@got=$$(sha256sum $@ | cut -d' ' -f1); want=$$(cut -d' ' -f1 shared/handoff/ACCEPTED); \
	if [ "$$got" != "$$want" ]; then \
		if [ -n "$$ACCEPT_HANDOFF" ]; then echo "$$got  handoff.bin" > shared/handoff/ACCEPTED; echo "accepted handoff $$got"; \
		else echo "handoff blob $$got is not the accepted version $$want (shared/handoff/ACCEPTED)"; rm -f $@; exit 1; fi; fi

# ---- the models inside the kernels (docs/models.md): ggml and the runner,
# built freestanding for each kernel from the pinned llama.cpp release; the
# pins of MODEL_SET (tools/models.lock) and the prompts are compiled in.
# Under KVM the stand runs the seed set, the models of the first machine
# (Q4_K weights at AVX2 speed leave time for 3B models); under TCG it keeps
# the 1-1.7B stand set (docs/models.md, "Sizes on the stand")
MODEL_SET ?= $(if $(filter kvm,$(SELFOS_ACCEL)),seed,stand)
# the runner's instruction set: AVX2 when the stand runs the guests under KVM
# (Q4_K weights are several times faster with it), SSE4.2 under TCG, which
# emulates SSE4.2 faster than AVX2 (docs/models.md); the stamp rebuilds the
# runner when the set or the model set changes
INFER_MARCH ?= $(if $(filter kvm,$(SELFOS_ACCEL)),x86-64-v3,x86-64-v2)
INFER_SRC := $(wildcard shared/infer/*.c shared/infer/*.h shared/infer/*.cpp) tools/build-infer.sh tools/models.lock \
	tools/modelslock.py $(B)/infer-flags.stamp
$(B)/infer-flags.stamp: FORCE
	@mkdir -p $(B); echo '$(INFER_MARCH) $(MODEL_SET)' | cmp -s - $@ || echo '$(INFER_MARCH) $(MODEL_SET)' > $@
FORCE:
$(B)/infer-time/libinfer.a: $(INFER_SRC) $(SPEC_H)
	INFER_MODELS=$(MODEL_SET) INFER_MARCH=$(INFER_MARCH) nice sh tools/build-infer.sh time
$(B)/infer-graph/libinfer.a: $(INFER_SRC) $(SPEC_H)
	INFER_MODELS=$(MODEL_SET) INFER_MARCH=$(INFER_MARCH) nice sh tools/build-infer.sh graph
# the stamp: a change of MODEL_SET rewrites the pins the kernels compile in
$(B)/models-lock.h: tools/models.lock tools/modelslock.py $(B)/infer-flags.stamp
	python3 tools/modelslock.py header $(MODEL_SET) $@
$(B)/prompts.h: tools/gen-prompts.py tools/lispc/compiler.lisp shared/protected.txt $(sort $(wildcard shared/prompts/*.txt shared/prompts/corpus/*.txt))
	python3 tools/gen-prompts.py $@
LIBGCC := $(shell gcc -print-libgcc-file-name)
# the runner as a Linux process (tools/infer-host.c), to compare its tokens
# and greedy text with llama.cpp's on the stand host (docs/models.md); its
# own memset and memcpy must stay loops, not calls to themselves
$(B)/infer-host-run: tools/infer-host.c $(INFER_SRC) $(SPEC_H)
	INFER_MARCH=$(INFER_MARCH) nice sh tools/build-infer.sh host
	gcc -O2 -march=$(INFER_MARCH) -static -nostdlib -ffreestanding -fno-builtin -fno-tree-loop-distribute-patterns \
		-fno-stack-protector -fno-pie -no-pie -ffunction-sections -Wl,--gc-sections -Ideps/llama.cpp/ggml/include \
		-Wall -Werror tools/infer-host.c $(B)/infer-host/libinfer.a $(LIBGCC) -o $@

# ---- time (C)
TIME_C := $(sort $(wildcard kernels/time/*.c))
TIME_OBJ := $(patsubst kernels/time/%.c,$(B)/time/%.o,$(TIME_C)) $(B)/time/boot_s.o
$(B)/time/wasm.o: TIME_CFLAGS += -Ideps/wasm3/source -Ibuild -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=0
$(B)/time/wasm.o: Makefile kernels/time/wasm-config.h
$(B)/time/wasm.o: $(B)/wasm_cases.h kernels/time/module-host.h shared/wasm/abi-fixture.h shared/wasm/module-job.h
$(B)/wasm_cases.h: tools/pack-wasm.py shared/wasm/runner.py shared/wasm/expected.json $(wildcard shared/wasm/modules/*.wat) shared/wasm/migration.wat
	WAT2WASM=$(CURDIR)/deps/wabt-1.0.36/bin/wat2wasm WASM_VALIDATE=$(CURDIR)/deps/wabt-1.0.36/bin/wasm-validate python3 tools/pack-wasm.py
$(B)/time/wasm_lib.o: TIME_CFLAGS := $(filter-out -mgeneral-regs-only,$(TIME_CFLAGS))
$(B)/time/machine.o: TIME_CFLAGS += -I$(B)
MACH_H := shared/machine/machinery.h shared/machine/models.h shared/machine/observe.h shared/machine/protect.h \
	shared/machine/secrets.h shared/machine/review.h shared/infer/worker.h
$(B)/time/machine.o: $(B)/models-lock.h $(B)/prompts.h $(MACH_H)
$(B)/time-wasm3/libm3.a: tools/build-wasm-freestanding.sh tools/restrict-wasm.py kernels/time/wasm-config.h
	nice sh tools/build-wasm-freestanding.sh
$(B)/wasm-probe.wasm: shared/wasm/modules/bulk-init-drop.wat
	deps/wabt-1.0.36/bin/wat2wasm $< -o $@
$(B)/time/%.o: kernels/time/%.c kernels/time/kernel.h $(SPEC_H)
	mkdir -p $(B)/time
	gcc $(TIME_CFLAGS) -c $< -o $@
$(B)/time/boot_s.o: kernels/time/boot.S $(B)/handoff.bin $(B)/wasm-probe.wasm
	mkdir -p $(B)/time
	gcc $(TIME_CFLAGS) -DHANDOFF_BIN='"$(B)/handoff.bin"' -c $< -o $@
$(B)/time.elf: $(TIME_OBJ) kernels/time/linker.ld tools/link-clean.py $(B)/time-wasm3/libm3.a $(B)/infer-time/libinfer.a
	python3 tools/link-clean.py $@ ld $(LDFLAGS) --gc-sections -T kernels/time/linker.ld -o $@ $(TIME_OBJ) \
		--start-group $(B)/time-wasm3/libm3.a $(B)/infer-time/libinfer.a $(LIBGCC) --end-group

# the same time kernel with a small journal (kernels/time/journal.c,
# JOURNAL_SMALL): tests wrap its journal many times within minutes
$(B)/time-jsmall/journal.o: kernels/time/journal.c kernels/time/kernel.h $(SPEC_H)
	mkdir -p $(B)/time-jsmall
	gcc $(TIME_CFLAGS) -DJOURNAL_SMALL -c $< -o $@
TIME_JSMALL_OBJ := $(filter-out $(B)/time/journal.o,$(TIME_OBJ)) $(B)/time-jsmall/journal.o
$(B)/time-jsmall.elf: $(TIME_JSMALL_OBJ) kernels/time/linker.ld tools/link-clean.py $(B)/time-wasm3/libm3.a $(B)/infer-time/libinfer.a
	python3 tools/link-clean.py $@ ld $(LDFLAGS) --gc-sections -T kernels/time/linker.ld -o $@ $(TIME_JSMALL_OBJ) \
		--start-group $(B)/time-wasm3/libm3.a $(B)/infer-time/libinfer.a $(LIBGCC) --end-group

# ---- graph (Lisp), compiled to x86-64 by tools/lispc, built twice with
# different generation numbers
LISPC := $(sort $(wildcard tools/lispc/*.lisp))
GRAPH_SRC := kernels/graph/runtime.lisp kernels/graph/letters.lisp kernels/graph/net.lisp \
	kernels/graph/stubs.lisp kernels/graph/kernel.lisp kernels/graph/pages.lisp kernels/graph/wasm.lisp
$(B)/graph-wamr/libwamr.a: $(wildcard kernels/graph/wamr/*) $(B)/wasm_cases.h tools/restrict-wasm.py shared/wasm/abi-fixture.h shared/wasm/module-job.h $(SPEC_H) \
		$(B)/models-lock.h $(B)/prompts.h $(MACH_H)
	nice cmake -S kernels/graph/wamr -B $(B)/graph-wamr
	+nice $(MAKE) -C $(B)/graph-wamr
$(B)/graph-handoff.o: $(B)/handoff.bin
	objcopy -I binary -O elf64-x86-64 -B i386:x86-64 --rename-section .data=.handoff,alloc,load,readonly,code,contents $< $@
$(B)/graph-probe.o: kernels/graph/wamr/probe.S $(B)/wasm-probe.wasm
	gcc -c $< -o $@
$(B)/graph-g%.elf: $(LISPC) $(GRAPH_SRC) shared/gen/selfos.lisp $(B)/handoff.bin $(B)/graph-wamr/libwamr.a $(B)/graph-handoff.o $(B)/graph-probe.o tools/link-graph.py $(B)/infer-graph/libinfer.a
	@v=$$(sbcl --version); [ "$$v" = "SBCL $(SBCL_VERSION)" ] || { echo "need SBCL $(SBCL_VERSION), have $$v"; exit 1; }
	nice sbcl --script tools/lispc/main.lisp $(B)/graph-g$*.lisp.elf 10100000 $(B)/handoff.bin $* 1 shared/gen/selfos.lisp $(GRAPH_SRC)
	python3 tools/link-graph.py $@ 10000000
# the interim third kernel graph-b: the same sources as kernel 2 in partition 3
# (shared/spec.md section 13)
$(B)/graphb-g%.elf: $(LISPC) $(GRAPH_SRC) shared/gen/selfos.lisp $(B)/handoff.bin $(B)/graph-wamr/libwamr.a $(B)/graph-handoff.o $(B)/graph-probe.o tools/link-graph.py $(B)/infer-graph/libinfer.a
	@v=$$(sbcl --version); [ "$$v" = "SBCL $(SBCL_VERSION)" ] || { echo "need SBCL $(SBCL_VERSION), have $$v"; exit 1; }
	nice sbcl --script tools/lispc/main.lisp $(B)/graphb-g$*.lisp.elf 30100000 $(B)/handoff.bin $* 2 shared/gen/selfos.lisp $(GRAPH_SRC)
	python3 tools/link-graph.py $@ 30000000

# ---- boot ISO (BIOS, Limine)
$(B)/selfos.iso: $(B)/time.elf $(B)/graph-g1.elf $(B)/graph-g2.elf boot/limine.conf
	mkdir -p $(B)/iso/boot/limine
	cp $(B)/time.elf $(B)/graph-g1.elf $(B)/graph-g2.elf $(B)/iso/boot/
	cp boot/limine.conf $(LIMINE_DIR)/limine-bios.sys $(LIMINE_DIR)/limine-bios-cd.bin $(B)/iso/boot/limine/
	touch -h -d @$(SOURCE_DATE_EPOCH) $(B)/iso $(B)/iso/boot $(B)/iso/boot/* $(B)/iso/boot/limine/*
	xorriso -as mkisofs --modification-date=$$(date -u -d @$(SOURCE_DATE_EPOCH) +%Y%m%d%H%M%S00) -R -r -J -b boot/limine/limine-bios-cd.bin -no-emul-boot -boot-load-size 4 \
		-boot-info-table -o $@ $(B)/iso 2>/dev/null
	$(LIMINE_DIR)/limine bios-install $@ 2>/dev/null

# ---- milestone 1: the UEFI loader and the two disks (shared/spec.md 8, 9)
# Pinned: clang and lld 18.1.3 of Ubuntu 24.04 (deterministic PE with /Brepro).
EFI_CC := clang-18 --target=x86_64-unknown-windows -ffreestanding -fshort-wchar -mno-red-zone \
	-fno-stack-protector -fno-builtin -O2 -Wall -Wextra -Werror $(REPRO)
$(B)/m1a/loader.efi: boot/loader/loader.c boot/loader/efi.h shared/machine/sha256.h $(SPEC_H)
	mkdir -p $(B)/m1a
	$(EFI_CC) -c boot/loader/loader.c -o $(B)/m1a/loader.o
	clang-18 --target=x86_64-unknown-windows -fuse-ld=lld -nostdlib -Wl,-entry:efi_main \
		-Wl,-subsystem:efi_application -Wl,-Brepro -o $@ $(B)/m1a/loader.o
$(B)/m1a/boot.img: $(B)/m1a/loader.efi tools/mkdisk.py
	python3 tools/mkdisk.py boot $@ --loader $<
# the seed lineage disk: generation 1 of every kernel in slot 0, the GENESIS
# records carry the source hash of the seed tree
$(B)/m1a/lineage.img: $(B)/time.elf $(B)/graph-g1.elf $(B)/graphb-g1.elf tools/mkdisk.py tools/lineage.py
	python3 tools/mkdisk.py lineage $@ --image time=$(B)/time.elf --image graph=$(B)/graph-g1.elf \
		--image graphb=$(B)/graphb-g1.elf \
		--source-hash $$(python3 tools/tree-hash.py . $(SOURCE_TREE))
# regression checks of both kernels' Amae hosts (event order, space debt)
host-check: $(SPEC_H)
	mkdir -p $(B)/host-check
	gcc -std=c11 -O1 -Wall -Wextra -Werror -DHOST='"../../kernels/time/module-host.h"' \
		-o $(B)/host-check/time tests/amae-host/host-order.c && $(B)/host-check/time
	gcc -std=c11 -O1 -Wall -Wextra -Werror -DHOST='"../../kernels/graph/wamr/module-host.h"' \
		-o $(B)/host-check/graph tests/amae-host/host-order.c && $(B)/host-check/graph
	gcc -std=c11 -O1 -Wall -Wextra -Werror -o $(B)/host-check/review tests/amae-host/review-parse.c && $(B)/host-check/review
	python3 tests/codemod_test.py
	python3 tests/libsem_test.py
	python3 tests/lispsem_test.py
	python3 tests/refusal_test.py
	python3 tests/s15_tasks_test.py

# the round fixtures of tests/rounds/ (test-only WebAssembly modules, MVP)
ROUNDS := accept reject rollback reset lead rules substitute powercut idle maskspin
$(B)/rounds/%.wasm: tests/rounds/rounds.c $(SPEC_H)
	mkdir -p $(B)/rounds
	clang-18 --target=wasm32 -mcpu=mvp -O2 -nostdlib -ffreestanding -fno-builtin -Wall -Wextra -Werror \
		$(REPRO) -DSCENARIO=S_$$(echo $* | tr a-z A-Z) -Wl,--no-entry -Wl,-z,stack-size=16384 \
		-Wl,--initial-memory=131072 -Wl,--max-memory=2097152 -o $@ $<
m1a-images: $(patsubst %,$(B)/rounds/%.wasm,$(ROUNDS)) $(B)/m1a/boot.img $(B)/m1a/lineage.img $(B)/graphb-g2.elf

# the kernel protocol in Amae (protocol/, design section 6.18): one module that
# every kernel runs, built with the Amae toolchain pinned in tools/amae.lock
$(B)/protocol.wasm: protocol/protocol.amae protocol/platform.c tools/build-protocol.sh tools/amae.lock \
		tools/check-protocol-wasm.py $(SPEC_H)
	sh tools/build-protocol.sh $@
m1b-images: m1a-images $(B)/protocol.wasm $(B)/time-jsmall.elf

clean:
	rm -rf build
