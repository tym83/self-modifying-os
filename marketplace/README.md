# The Cozystack catalog of the self-modifying OS

[Русская версия](README.ru.md)

[Cozystack](https://cozystack.io) is a platform for building clouds, and its tenants order applications from a catalog. This directory adds the self-modifying OS to it. To install, read [INSTALL.md](../INSTALL.md); this page is for working on the catalog.

| Path | What |
|---|---|
| `repos/selfos/packages` | What is published: the charts, the application definitions, and the list of both (`sources/selfos.yaml`) |
| `machine/` | The program in the pod of the machine. It starts QEMU and the build service, reads the serial ports and the lineage disk, and serves the page |
| `images/` | `machine` with the kernels, their compilers and QEMU; `site` with the handbook and the lab |
| `labs/` | The exercises. `engine/wasmtime.py` lets the project's own test host, `tests/protocol/sim.py`, run unchanged in the browser on its WebAssembly engine |
| `site/` | Makes the handbook from the documents of this repository |
| `index/self-modifying-os.yaml` | The entry for the community index |
| `tests/` | Installs the charts in kind and watches the kernels being rebuilt |
| `tools/` | The commands below |
| `THIRD-PARTY.md` | The software of others in the images, and its licences |

`make gen` writes the application definitions from each chart's `values.schema.json` and logo. `make check` renders the charts, runs `cozypkg validate`, compares what is written in two places, and breaks the checked rules on purpose to see the checks fail. It needs Helm, PyYAML and `cozypkg`, which `tools/cozypkg.sh <directory>` downloads.

The images and the tests need Docker on an amd64 computer:

```bash
docker build -f marketplace/images/machine.Containerfile -t ghcr.io/tym83/self-modifying-os/machine:dev .
docker run --rm --entrypoint cat ghcr.io/tym83/self-modifying-os/machine:dev /opt/selfos/build/protocol.wasm >protocol.wasm
marketplace/labs/build.sh protocol.wasm
node marketplace/labs/tests/golden.mjs marketplace/_output/site
marketplace/labs/tests/run.sh
```

`golden.mjs` runs the project's golden tests of the protocol on the engine of the lab, and `run.sh` solves every exercise in a browser, wrongly first. `tools/limits.sh 3 384m` runs the machine with that many processors and that much memory, and says how long the rounds took. The workflow `catalog.yml` does all of this for a pull request, and also installs the charts in a cluster. Started by hand with `measure` it tries several limits.

## Release

1. Set the version in `index/self-modifying-os.yaml`, `INSTALL.md` and `INSTALL.ru.md`; `make check` compares the first two.
2. Merge, and push the tag `catalog-v0.1.0`.
3. Run `gh workflow run publish.yml --ref master -f version=v0.1.0`. It builds and tests everything again, publishes the images, the catalog and the charts, signs them, and checks that they can be downloaded without an account.

GitHub makes a new package private. The last job fails until the packages are made public, which can be done only in their settings on the web; then run that job again.
