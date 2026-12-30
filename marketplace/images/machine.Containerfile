# The machine of milestone 1B with everything it needs to rebuild its kernels:
# QEMU, the firmware, the kernels, the compilers, and the page that shows it.
#
#   docker build -f marketplace/images/machine.Containerfile -t machine .
#
# For x86-64 only: the kernels are x86-64 programs, and the build service
# compiles them with the native gcc.
#
# The packages come from one day of the Ubuntu archive. The kernels' images
# have to come out the same as on the project's stand: the Makefile refuses a
# handoff blob whose hash is not the accepted one, and another SBCL.
FROM ubuntu:noble-20261120.1@sha256:168a88cc61bdd95c8f871e3903d4e0a525e340c2b28a70dadd6d1503ecc7c391 AS base
ARG SNAPSHOT=20261209T000000Z
ENV DEBIAN_FRONTEND=noninteractive
# The base image has no certificates yet, so the first update can't check whom it
# talks to; apt checks the archive's own signature on everything it takes.
RUN printf 'APT::Snapshot "%s";\n' "${SNAPSHOT}" >/etc/apt/apt.conf.d/50snapshot \
 && apt-get update -qq -o Acquire::https::Verify-Peer=false \
 && apt-get install -qq --no-install-recommends -o Acquire::https::Verify-Peer=false ca-certificates >/dev/null \
 && apt-get update -qq \
 && apt-get install -qq --no-install-recommends \
      gcc libc6-dev binutils make cmake sbcl=2:2.2.9-1ubuntu2 python3 rsync patch git \
      qemu-system-x86 ovmf >/dev/null \
 && rm -rf /var/lib/apt/lists/*
# tools/build-wasm-freestanding.sh asks git for the commit of deps/wasm3, which
# another user owns here.
RUN git config --system --add safe.directory '*'

FROM base AS build
RUN apt-get update -qq \
 && apt-get install -qq --no-install-recommends g++ curl clang-18 lld-18 >/dev/null
WORKDIR /opt/smos
COPY Makefile LICENSE ./
COPY boot boot
COPY kernels kernels
COPY protocol protocol
COPY shared shared
COPY tools tools
COPY tests tests
RUN sh tools/build-wasm-host.sh >/tmp/log 2>&1 || { tail -50 /tmp/log; exit 1; }
# The Amae compiler, at the commits of tools/amae.lock. build-protocol.sh
# compares both copies with the object ids there.
RUN set -eu; \
    commit() { awk -v n="$1" '$1 == n { print $3 }' tools/amae.lock; }; \
    git init -q /tmp/amae; \
    git -C /tmp/amae fetch -q --depth 1 https://github.com/tym83/amae.git "$(commit compiler)" "$(commit bonds)"; \
    mkdir -p deps/amae deps/bonds/lib; \
    git -C /tmp/amae archive "$(commit compiler)" | tar -x -C deps/amae; \
    git -C /tmp/amae show "$(commit bonds):lib/bonds.amae" >deps/bonds/lib/bonds.amae
RUN make -j"$(nproc)" build/time.elf build/graph-g1.elf build/graph-g2.elf build/graphb-g1.elf \
      build/m1a/boot.img build/protocol.wasm >/tmp/log 2>&1 || { tail -50 /tmp/log; exit 1; }
RUN sha256sum build/handoff.bin build/*.elf build/m1a/boot.img build/protocol.wasm | tee build/SHA256SUMS
# What the running machine takes: the sources with their patches, the engines
# the kernels embed, and the first generation.
RUN set -eu; mkdir -p /out/build/m1a /out/deps/wabt-1.0.36/bin /out/tests/rounds /out/licenses; \
    cp -a Makefile LICENSE boot kernels protocol shared tools /out/; \
    cp -a tests/corpus /out/tests/; cp -a tests/rounds/patches /out/tests/rounds/; \
    cp -a deps/wasm3 deps/wamr /out/deps/; \
    cp -a deps/wabt-1.0.36/bin/wat2wasm deps/wabt-1.0.36/bin/wasm-validate /out/deps/wabt-1.0.36/bin/; \
    rm -rf /out/deps/wamr/.git /out/deps/wamr/samples /out/deps/wamr/tests /out/deps/wamr/doc \
      /out/deps/wamr/test-tools /out/deps/wamr/language-bindings /out/deps/wasm3/test /out/deps/wasm3/docs; \
    cp build/time.elf build/graph-g1.elf build/graph-g2.elf build/graphb-g1.elf build/protocol.wasm build/SHA256SUMS /out/build/; \
    cp build/m1a/boot.img /out/build/m1a/; \
    cp deps/wasm3/LICENSE /out/licenses/wasm3; cp deps/wamr/LICENSE /out/licenses/wamr; \
    cp deps/amae/LICENSE /out/licenses/amae; \
    curl -fsSL https://raw.githubusercontent.com/WebAssembly/wabt/1.0.36/LICENSE -o /out/licenses/wabt

FROM base
COPY --from=build /out /opt/smos
COPY marketplace/machine /opt/machine
COPY marketplace/THIRD-PARTY.md /opt/smos/licenses/README.md
ENV PYTHONUNBUFFERED=1 PYTHONDONTWRITEBYTECODE=1 HOME=/data SMOS_ROOT=/opt/smos SMOS_DATA=/data
RUN install -d -o 10001 -g 10001 /data
VOLUME /data
USER 10001:10001
WORKDIR /data
EXPOSE 8080
ENTRYPOINT ["python3", "/opt/machine/machine.py"]
