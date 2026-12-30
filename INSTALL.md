# Install the self-modifying OS

[Русская версия](INSTALL.ru.md)

The self-modifying OS is a research operating system in which several kernels share one machine and take turns rebuilding each other. On this page you install it as an application: a pod that holds the whole machine, with a page that shows the consoles of the kernels and every round of rebuilding while it happens. The version described here is a research build of milestones 0 to 1B of [the design](docs/design.md). It is not a system to install on a computer of its own, and the catalog offers no disk image.

## What you will get

| Application | What it does | Cozystack | Any Kubernetes | Your own computer |
| --- | --- | --- | --- | --- |
| Self-modifying OS | Boots the machine in an emulator and shows the kernels at work | yes | yes, with Helm | yes, in kind |
| Self-modifying OS Handbook | The documentation as a site | yes | yes, with Helm | yes, in kind |
| Self-modifying OS Lab | Five exercises in the browser, which run the protocol of the kernels | yes | yes, with Helm | yes, in kind |
| Self-modifying OS Workbench | The three above in one order | yes | no, it uses Flux and the catalog of Cozystack; install the charts | no |

The machine needs a node with an amd64 processor, because it compiles its kernels with the compiler of that processor. It does not need hardware virtualization, privileges or a volume: QEMU emulates the processors, and the pod meets the `restricted` level of the [Pod Security Standards](https://kubernetes.io/docs/concepts/security/pod-security-standards/). The image with the handbook and the lab exists for arm64 as well.

## In Cozystack

[Cozystack](https://cozystack.io) is a platform for building clouds. Its administrator connects catalogs of applications, and its tenants order from them.

### Prerequisites

- Cozystack 1.7.1 or later. Earlier versions cannot connect a catalog this way.
- To connect the catalog, a kubeconfig of the platform's administrator. To order from it, the kubeconfig of a tenant, or the role `super-admin` in it. The role `admin` covers only the applications that come with Cozystack.
- For the machine, 1 CPU and 384 MiB of memory in the tenant's quota of requests, and 3 CPUs and 384 MiB in its quota of limits. The handbook and the lab each request 10m of CPU and 16 MiB.

### Get cozypkg and flux

You need `cozypkg`, the package tool of Cozystack, and the `flux` command line tool, which `cozypkg` runs to download the catalog. Take `cozypkg` from the latest Cozystack release even if your platform is older. These commands put both programs into `~/.local/bin` on Linux. For an ARM machine, set `ARCH=arm64`:

```bash
ARCH=amd64
mkdir -p ~/.local/bin && cd "$(mktemp -d)"
curl -fsSLO https://github.com/cozystack/cozystack/releases/download/v1.8.1/cozypkg-linux-$ARCH.tar.gz
curl -fsSLO https://github.com/cozystack/cozystack/releases/download/v1.8.1/cozypkg-checksums.txt
sha256sum --check --ignore-missing cozypkg-checksums.txt
tar -xzf cozypkg-linux-$ARCH.tar.gz -C ~/.local/bin cozypkg
curl -fsSLO https://github.com/fluxcd/flux2/releases/download/v2.10.2/flux_2.10.2_linux_$ARCH.tar.gz
curl -fsSLO https://github.com/fluxcd/flux2/releases/download/v2.10.2/flux_2.10.2_checksums.txt
sha256sum --check --ignore-missing flux_2.10.2_checksums.txt
tar -xzf flux_2.10.2_linux_$ARCH.tar.gz -C ~/.local/bin flux
cd - && export PATH="$HOME/.local/bin:$PATH"
```

Each check has to print `OK`. Then `cozypkg --version` prints `cozypkg version v1.8.1`, and `flux --version` prints `flux version 2.10.2`. The same releases have archives for macOS, with `darwin` in the place of `linux` in the name; there, `shasum -a 256` replaces `sha256sum`.

### Connect the catalog (administrator)

Do this once for the whole platform, with the kubeconfig of its administrator:

```bash
cozypkg tap oci://ghcr.io/tym83/self-modifying-os/catalog:v0.1.0
```

The platform now knows the catalog, but tenants do not see it yet. A `Package` offers its applications to them:

```bash
kubectl apply -f - <<EOF
apiVersion: cozystack.io/v1alpha1
kind: Package
metadata:
  name: selfos.apps
spec:
  variant: default
EOF
kubectl wait package/selfos.apps --for=condition=Ready --timeout=5m
```

The API server of Cozystack then restarts to learn the new kinds, which takes up to three minutes. Wait until it lists them and the restart is over:

```bash
until kubectl api-resources --api-group=apps.cozystack.io 2>/dev/null | grep -i selfos; do sleep 5; done
kubectl -n cozy-system rollout status deployment/cozystack-api
```

**Do not press Enter through the questions of `cozypkg add`.** The output of `tap` suggests `cozypkg add selfos.apps`, which creates the same `Package`. In v1.8.1 it can first ask for a variant of platform packages that the catalog does not need, such as `cozystack.keycloak`, and Enter installs them. If you see such a question, press Ctrl-C: nothing is created until the last one is answered. Then use the manifest.

The catalog is signed by the workflow that built it. [cosign](https://docs.sigstore.dev/cosign/system_config/installation/) verifies that before you connect it:

```bash
cosign verify ghcr.io/tym83/self-modifying-os/catalog:v0.1.0 \
  --certificate-identity https://github.com/tym83/self-modifying-os/.github/workflows/publish.yml@refs/heads/master \
  --certificate-oidc-issuer https://token.actions.githubusercontent.com
```

### Order the applications (tenant)

In the dashboard, open the marketplace of your tenant. The applications are in the category Operating Systems. The same with manifests, for a tenant called `example`:

```bash
kubectl apply -f - <<EOF
apiVersion: apps.cozystack.io/v1alpha1
kind: Selfos
metadata:
  name: demo
  namespace: tenant-example
spec:
  host: selfos.example.org
---
apiVersion: apps.cozystack.io/v1alpha1
kind: SelfosHandbook
metadata:
  name: demo
  namespace: tenant-example
spec:
  host: selfos-handbook.example.org
---
apiVersion: apps.cozystack.io/v1alpha1
kind: SelfosLab
metadata:
  name: demo
  namespace: tenant-example
spec:
  host: selfos-lab.example.org
EOF
kubectl -n tenant-example get selfoses,selfoshandbooks,selfoslabs
```

The names have to point to the ingress of your tenant; the administrator knows which names do. The pages are then at `https://` and the name. The machine asks for the user `visitor` and a password:

```bash
kubectl -n tenant-example get tenantsecret selfos-demo-credentials \
  -o go-template='{{.data.password | base64decode}}{{"\n"}}'
```

Without `host`, only an administrator of the platform can look at a page, because the roles of a tenant do not include port forwarding:

```bash
kubectl -n tenant-example port-forward service/selfos-demo 8080:80
```

The Services of the other two are `selfos-handbook-demo` and `selfos-lab-demo`.

### Remove

Tenants delete their orders first:

```bash
kubectl -n tenant-example delete selfoses,selfoshandbooks,selfoslabs demo
```

Then the administrator removes the package and disconnects the catalog. `cozypkg del` asks for a confirmation:

```bash
cozypkg del selfos.apps
cozypkg untap selfos.apps
```

If you remove the package while there are orders, they keep running, but nobody can see or delete them through `apps.cozystack.io` any more.

## On any Kubernetes

You need `kubectl`, [Helm](https://helm.sh/docs/intro/install/) 3.8 or later, and a cluster with an amd64 node that has at least 3 processors. Cozystack and Flux are not needed.

### Run the machine

```bash
helm install demo oci://ghcr.io/tym83/self-modifying-os/charts/selfos --version 0.1.0 \
  --namespace selfos --create-namespace --wait
kubectl -n selfos get secret demo-credentials -o go-template='{{.data.password | base64decode}}{{"\n"}}'
kubectl -n selfos port-forward service/demo 8080:80
```

The second command prints the password. Leave the last one running, open <http://localhost:8080/> and log in as `visitor`. [Watching the machine](marketplace/repos/selfos/packages/apps/selfos/README.md) explains what the page shows and how long the rounds take.

With `--set host=selfos.example.org,ingressClassName=nginx` the chart creates an Ingress, which is served over HTTPS when `tlsSecret` names a Secret with the certificate. The password travels with every request, so use an Ingress without a certificate only in a network you trust.

### Install the handbook and the lab

```bash
helm install handbook oci://ghcr.io/tym83/self-modifying-os/charts/selfos-handbook --version 0.1.0 \
  --namespace selfos --create-namespace --wait
helm install lab oci://ghcr.io/tym83/self-modifying-os/charts/selfos-lab --version 0.1.0 \
  --namespace selfos --create-namespace --wait
kubectl -n selfos port-forward service/lab 8081:80
```

Open <http://localhost:8081/>. The handbook is at `service/handbook`.

### Remove

```bash
helm uninstall demo handbook lab --namespace selfos
kubectl delete namespace selfos
```

## On your own computer

[kind](https://kind.sigs.k8s.io/) runs a cluster in Docker. On an amd64 computer with 4 processors this is enough for all three applications:

```bash
kind create cluster --name selfos
```

Then follow [Run the machine](#run-the-machine) and [Install the handbook and the lab](#install-the-handbook-and-the-lab). On a computer with an ARM processor, such as a Mac with an M chip, the pod of the machine stays `Pending`. `kind delete cluster --name selfos` removes everything.

## Troubleshooting

| What you see | What to do |
| --- | --- |
| The pod of the machine stays `Pending` | `kubectl describe pod` names the reason. It needs an amd64 node and 1 CPU; in a tenant, look at the quota as well |
| The lineage says `probation failed: silent` although the run contains no planted fault, or a kernel is found silent | The kernels did not get enough processor time and missed their deadlines. Raise `resources.cpu`, or move the pod to a node that is less busy |
| The page says that the machine is off | It is powered off 30 minutes after its last round. Start a run on the page, or set `idleMinutes` to `0` |
| The page shows a new run that you did not start | The pod was replaced. A run begins anew then, because its disks are kept only as long as the pod |
| The browser refuses the password | An uninstalled and newly installed release has a new one. Read the Secret again |
| `secrets is forbidden` in a tenant | Read `tenantsecret` in the place of `secret` |

Questions and bugs: <https://github.com/tym83/self-modifying-os/issues>.
