#!/usr/bin/env python3
"""Checks of the selfos catalog.

cozypkg validates the structure of the repository and the chart references of
the application definitions. This script checks what cozypkg does not look at:
the references inside the HelmReleases that our applications render, the schemas
next to the default values, the names that the charts share with the images and
the programs, and the versions that INSTALL.md tells people to install.

A check of a rule comes with a mutation: the rule is broken in a copy, and the
check has to notice.

    COZYPKG=/path/to/cozypkg check.py
"""
import json
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile
from collections.abc import Callable

import yaml

ROOT = pathlib.Path(__file__).resolve().parent.parent
PACKAGES = pathlib.Path("repos/selfos/packages")
COZYPKG = os.environ.get("COZYPKG") or shutil.which("cozypkg")
FIELDS = {"name", "ociRef", "version", "description", "homepage", "maintainer", "tags", "signing"}
APPS = ["selfos", "selfos-handbook", "selfos-lab", "selfos-workbench"]
SHARD = "sharding.fluxcd.io/key"
HOST = "selfos.example.org"
failures: list[str] = []


def report(ok: bool, text: str) -> None:
    print(f"  {'ok  ' if ok else 'FAIL'} {text}")
    if not ok:
        failures.append(text)


def run(*args: str, cwd: pathlib.Path = ROOT) -> subprocess.CompletedProcess:
    return subprocess.run(args, cwd=cwd, capture_output=True, text=True, check=False)


def render(chart: pathlib.Path, *sets: str) -> list[dict] | None:
    """The objects of a chart, or None when helm refuses the values."""
    flags = [f for s in sets for f in ("--set", s)]
    r = run("helm", "template", "selfos-demo", str(chart), "--namespace", "tenant-demo", *flags)
    if r.returncode != 0:
        return None
    try:
        return [d for d in yaml.safe_load_all(r.stdout) if d]
    except yaml.YAMLError:
        return None


def of_kind(docs: list[dict] | None, kind: str) -> list[dict]:
    return [d for d in docs or [] if d["kind"] == kind]


def artifacts(tree: pathlib.Path) -> set[str]:
    source = yaml.safe_load((tree / "sources/selfos.yaml").read_text(encoding="utf-8"))
    prefix = source["metadata"]["name"].replace(".", "-")
    return {f"{prefix}-{v['name']}-{c['name']}" for v in source["spec"]["variants"] for c in v["components"]}


def mutate(name: str, old: str, new: str, broken: Callable[[pathlib.Path], bool], text: str) -> None:
    """Replaces old by new in a copy of the packages; broken has to say yes."""
    with tempfile.TemporaryDirectory() as tmp:
        tree = pathlib.Path(tmp) / "packages"
        shutil.copytree(ROOT / PACKAGES, tree)
        file = tree / name
        before = file.read_text(encoding="utf-8")
        if old not in before:
            report(False, f"mutation: {name} has no {old!r}")
            return
        file.write_text(before.replace(old, new), encoding="utf-8")
        report(broken(tree), f"mutation: {text}")


def check_index() -> None:
    print("Index entry")
    entry = yaml.safe_load((ROOT / "index/self-modifying-os.yaml").read_text(encoding="utf-8"))
    report(set(entry) == FIELDS, "has the eight fields of the index")
    report(entry["signing"]["identity"].endswith("/publish.yml@refs/heads/master"), "names the identity that publish.yml signs with")
    r = run(COZYPKG, "search", "--index", "index", "self-modifying-os")
    report(r.returncode == 0 and "self-modifying-os" in r.stdout, "cozypkg search finds it")
    with tempfile.TemporaryDirectory() as tmp:
        (pathlib.Path(tmp) / "t.yaml").write_text(yaml.safe_dump({**entry, "kind": "Image"}), encoding="utf-8")
        r = run(COZYPKG, "search", "--index", tmp)
        report(r.returncode != 0 or "unknown field" in r.stdout + r.stderr, "mutation: a ninth field is refused")


def valid(tree: pathlib.Path) -> bool:
    """Without errors and warnings.

    cozypkg skips an application definition that has "{{" in it, and ours name
    their Services with {{ .name }}, so it reads a copy with a name filled in.
    """
    with tempfile.TemporaryDirectory() as tmp:
        copy = pathlib.Path(tmp) / tree.name
        shutil.copytree(tree, copy)
        for file in copy.rglob("cozyrds/*.yaml"):
            file.write_text(file.read_text(encoding="utf-8").replace("{{ .name }}", "demo"), encoding="utf-8")
        r = run(COZYPKG, "validate", str(copy))
    return r.returncode == 0 and "0 error(s), 0 warning(s)" in r.stdout


def check_validate() -> None:
    print("cozypkg validate")
    report(valid(ROOT / "repos/selfos"), "the repository in git")
    with tempfile.TemporaryDirectory() as tmp:
        r = run("tools/stage.sh", tmp)
        staged = pathlib.Path(tmp) / "selfos"
        report(r.returncode == 0 and valid(staged), "the staged tree")
        report(valid(staged / "packages"), "the staged tree in the form of the artifact, without packages/")
        report(not any(p.is_symlink() for p in staged.rglob("*")), "the staged tree has no symlinks")
    mutate(
        "system/selfos-rd/cozyrds/selfos-lab.yaml", "selfos-apps-default-selfos-lab", "nonsense",
        lambda tree: not valid(tree), "a definition with a wrong chart reference is refused",
    )


def dangling(tree: pathlib.Path) -> set[str]:
    refs = {r["spec"]["chartRef"]["name"] for r in of_kind(render(tree / "apps/selfos-workbench"), "HelmRelease")}
    return (refs or {"nothing rendered"}) - artifacts(tree)


def check_references() -> None:
    print("HelmReleases of the workbench")
    tree = ROOT / PACKAGES
    report(not dangling(tree), "every chart they name is a component of this repository")
    mutate(
        "apps/selfos-workbench/templates/releases.yaml", "selfos-apps-default-", "selfos-default-",
        lambda t: bool(dangling(t)), "a wrong prefix is noticed",
    )
    releases = of_kind(render(tree / "apps/selfos-workbench"), "HelmRelease")
    report(len(releases) == 3, "the workbench orders three applications")
    for r in releases:
        app = r["spec"]["chartRef"]["name"].removeprefix("selfos-apps-default-")
        with tempfile.NamedTemporaryFile("w", suffix=".yaml") as f:
            yaml.safe_dump(r["spec"]["values"], f)
            f.flush()
            ok = run("helm", "template", "x", str(tree / "apps" / app), "-f", f.name).returncode == 0
        report(ok, f"the chart {app} accepts the workbench's values")
        report(r["metadata"]["labels"].get(SHARD) == "tenants", f"{app}: its release goes to the controllers of tenants")


def check_schemas() -> None:
    print("Schemas")
    r = run(sys.executable, "tools/gen-appdefs.py", "--check", str(PACKAGES / "system/selfos-rd"))
    report(r.returncode == 0, "the application definitions match the charts")
    for app in APPS:
        chart = ROOT / PACKAGES / "apps" / app
        schema = json.loads((chart / "values.schema.json").read_text(encoding="utf-8"))
        values = yaml.safe_load((chart / "values.yaml").read_text(encoding="utf-8"))
        report(same_shape(schema, values), f"{app}: the schema has the keys and the defaults of values.yaml")
        report(render(chart, "_cluster.solver=http01", "_namespace.host=x") is not None, f"{app}: accepts what the engine adds")
        report(render(chart, "host=https://x/", "hosts.lab=https://x/") is None, f"{app}: refuses a host that is a URL")
    chart = ROOT / PACKAGES / "apps/selfos"
    for wrong in ("scenario=models", "idleMinutes=-1", "resources.memory=lots", "resources.cpu=many"):
        report(render(chart, wrong) is None, f"selfos: refuses {wrong}")


def check_docs() -> None:
    print("Documents")
    version = yaml.safe_load((ROOT / "index/self-modifying-os.yaml").read_text(encoding="utf-8"))["version"]
    text = (ROOT.parent / "INSTALL.md").read_text(encoding="utf-8")
    report(not stale(text, version), f"INSTALL.md installs {version}")
    report(stale(text.replace(version, "v9.9.9"), version), "mutation: another version in INSTALL.md is noticed")


def stale(text: str, version: str) -> bool:
    """Whether a reference to our packages names another version than the index."""
    ours = re.findall(r"ghcr\.io/tym83/self-modifying-os/catalog:(v?\d[\w.-]*)", text)
    ours += ["v" + v for v in re.findall(r"--version (\d[\w.-]*)", text)]
    return not ours or any(v != version for v in ours)


def same_shape(schema: dict, values: dict) -> bool:
    props = schema["properties"]
    if set(props) != set(values):
        return False
    for key, prop in props.items():
        if prop["type"] == "object":
            if not same_shape(prop, values[key]):
                return False
        elif key not in schema.get("required", []) and prop["default"] != values[key]:
            return False
    return True


def scenarios(tree: pathlib.Path) -> bool:
    """Whether both charts offer exactly the runs that the program knows."""
    program = (ROOT / "machine/machine.py").read_text(encoding="utf-8")
    known = re.findall(r'^    "(\w+)": \{$', program[program.index("SCENARIOS = {"):program.index("class History")], re.M)
    offered = [json.loads((tree / f"apps/{a}/values.schema.json").read_text(encoding="utf-8"))["properties"]["scenario"]["enum"]
               for a in ("selfos", "selfos-workbench")]
    return bool(known) and offered == [known, known]


def check_scenarios() -> None:
    print("Runs")
    report(scenarios(ROOT / PACKAGES), "the charts offer the runs that the program knows")
    mutate("apps/selfos/values.schema.json", '"hang"', '"models"', lambda t: not scenarios(t), "a run that the program does not know is noticed")


def restricted(docs: list[dict]) -> bool:
    for d in of_kind(docs, "Deployment"):
        spec = d["spec"]["template"]["spec"]
        if not spec["securityContext"]["runAsNonRoot"] or spec["securityContext"]["seccompProfile"]["type"] != "RuntimeDefault":
            return False
        for c in spec["containers"] + spec.get("initContainers", []):
            s = c["securityContext"]
            if s["allowPrivilegeEscalation"] or s["capabilities"]["drop"] != ["ALL"]:
                return False
    return True


def check_access() -> None:
    print("Access")
    tree = ROOT / PACKAGES
    for app in ("selfos", "selfos-handbook", "selfos-lab"):
        report(restricted(render(tree / "apps" / app) or []), f"{app}: its pods meet the restricted standard")
    for app in ("selfos", "selfos-handbook", "selfos-lab"):
        chart = tree / "apps" / app
        report(not of_kind(render(chart), "Ingress"), f"{app}: no Ingress without a host")
        found = of_kind(render(chart, f"host={HOST}", "_cluster.solver=http01"), "Ingress")
        report(
            len(found) == 1 and found[0]["spec"]["tls"][0]["hosts"] == [HOST]
            and found[0]["metadata"]["annotations"]["nginx.ingress.kubernetes.io/ssl-redirect"] == "true",
            f"{app}: in Cozystack an Ingress is HTTPS only",
        )


def main() -> int:
    if not COZYPKG:
        sys.exit("cozypkg is not in $PATH; set COZYPKG")
    for check in (check_index, check_validate, check_references, check_schemas, check_scenarios, check_access, check_docs):
        check()
    print(f"\n{len(failures)} failed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
