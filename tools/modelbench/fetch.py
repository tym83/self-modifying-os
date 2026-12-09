#!/usr/bin/env python3
"""Download the candidate models from their Hugging Face repos and pin them.

  fetch.py CANDIDATES.json DIR

For every candidate the expected SHA-256 is the LFS object id that the Hub
reports for the file at the repo's current revision; the download is hashed
again and refused on a mismatch. Writes DIR/pins.json (repo, revision, file,
size, sha256, licence, architecture).
"""
import hashlib
import json
import os
import sys
import urllib.request

HUB = "https://huggingface.co"


def get_json(url):
    with urllib.request.urlopen(url, timeout=60) as r:
        return json.load(r)


def main():
    cands = json.load(open(sys.argv[1]))
    out = sys.argv[2]
    os.makedirs(out, exist_ok=True)
    pins_path = os.path.join(out, "pins.json")
    pins = json.load(open(pins_path)) if os.path.exists(pins_path) else {}
    for c in cands:
        if c["id"] in pins and os.path.exists(os.path.join(out, c["file"])):
            continue
        info = get_json(f"{HUB}/api/models/{c['repo']}?blobs=true&expand[]=gguf&expand[]=cardData"
                        f"&expand[]=siblings&expand[]=sha")
        rev = info["sha"]
        sib = [s for s in info["siblings"] if s["rfilename"] == c["file"]][0]
        want = sib["lfs"]["sha256"]
        dst = os.path.join(out, c["file"])
        url = f"{HUB}/{c['repo']}/resolve/{rev}/{c['file']}"
        print(f"fetch {c['id']} {url}", flush=True)
        h = hashlib.sha256()
        with urllib.request.urlopen(url, timeout=120) as r, open(dst + ".part", "wb") as f:
            while True:
                b = r.read(1 << 20)
                if not b:
                    break
                h.update(b)
                f.write(b)
        got = h.hexdigest()
        if got != want:
            os.unlink(dst + ".part")
            sys.exit(f"{c['file']}: sha256 {got} != hub {want}")
        os.rename(dst + ".part", dst)
        pins[c["id"]] = dict(c, revision=rev, size=sib["lfs"]["size"], sha256=got,
                             licence=(info.get("cardData") or {}).get("license"),
                             architecture=(info.get("gguf") or {}).get("architecture"))
        json.dump(pins, open(pins_path, "w"), indent=1, sort_keys=True)
        print(f"ok {c['id']} {got}", flush=True)


if __name__ == "__main__":
    main()
