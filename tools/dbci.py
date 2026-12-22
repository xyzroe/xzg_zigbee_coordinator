#!/usr/bin/env python3
"""dbci.py - CI build of the xzg_zigbee_coordinator device library "ddb" (docs/ZIGBEE_LIBRARY.md, "CI and publishing").

  dbci.py --upstream <homed-service-zigbee clone> [--common <homed-common clone>] [--custom custom/] --out <db dir> [--prev <db dir>]

Runs dbgen.py on the pinned upstream checkout (+ the custom/ descriptions of this repository), compares with the
previous build (default: what is already in --out), and writes into --out (replacing it):
  index.json, m/, d/  - manufacturer chain (root -> manufacturer -> description), served as <libUrl>/index.json ...
  b1/                 - the descriptions of d/ in binary form (tools/xzd.py)
  meta.json           - schema, upstream sha, model count, generated (upstream commit time), sizes
  report.md           - new/changed/removed models, unknown handler names, unconvertible models,
                        firmware handler coverage (check_handlers.py), size statistics
  coverage.json       - machine readable check_handlers.py result
Same input = same bytes (no wall clock anywhere).  Exit 1 on a schema regression (see --help).
"""
import argparse, glob, json, os, shutil, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import check_handlers  # noqa: E402
import xzd  # noqa: E402

SCHEMA = 2
BLOB = 1                 # "b" of the root: binary descriptions in b1/
MAX_DESC = 32 * 1024     # zb_lib.h ZB_LIB_MAX_DESC
MAX_BLOB = 16 * 1024     # zb_lib.h ZB_LIB_MAX_BLOB  (b1/<hash>.xzd)
MAX_ROOT = 8 * 1024      # zb_lib.h ZB_LIB_MAX_ROOT  (index.json)
MAX_MANUF = 12 * 1024    # zb_lib.h ZB_LIB_MAX_MANUF (m/<hash>.json)
OUT_ITEMS = ("index.json", "m", "d", "b1", "meta.json", "report.md", "coverage.json",
             "v1", "v2")  # v1/v2: layout of the old zigbee-db branch, removed on the first build


def base_of(d):
    """library dir of a build; a previous build of the old zigbee-db layout keeps it in v2/ (diff once)"""
    d = d or ""
    return d if os.path.exists(os.path.join(d, "index.json")) or not os.path.exists(os.path.join(d, "v2", "index.json")) else os.path.join(d, "v2")


def load_db(d):
    """-> (root or None, {"manufacturer / model": content hash})"""
    base = base_of(d)
    try:
        root = json.load(open(os.path.join(base, "index.json"), encoding="utf-8"))
    except (OSError, ValueError):
        return None, {}
    models = {}
    for f in glob.glob(os.path.join(base, "m", "*.json")):
        try:
            g = json.load(open(f, encoding="utf-8"))
            models.update(("%s / %s" % (g["n"] or "*", model or "*"), ch) for model, ch in g["l"].items())
        except (ValueError, KeyError, AttributeError):
            continue
    return root, models


def check(stage, proot, max_drop):
    """-> (errors, stats) of a build (manufacturer chain) against itself and the previous root"""
    err = []
    try:
        root = json.load(open(os.path.join(stage, "index.json"), encoding="utf-8"))
    except (OSError, ValueError):
        return ["index.json missing or invalid"], {}
    if root.get("s") != SCHEMA:
        err.append("root schema %r != %d" % (root.get("s"), SCHEMA))
    if proot and proot.get("s") != root.get("s"):
        err.append("schema changed %r -> %r (client compatibility)" % (proot.get("s"), root.get("s")))
    rsize = os.path.getsize(os.path.join(stage, "index.json"))
    if rsize > MAX_ROOT:
        err.append("index.json over %d bytes" % MAX_ROOT)
    m = root.get("m", "")
    pre = [m[i:i + 6] for i in range(0, len(m), 6)]
    mfiles = sorted(glob.glob(os.path.join(stage, "m", "*.json")))
    dfiles = set(os.path.basename(f)[:-5] for f in glob.glob(os.path.join(stage, "d", "*.json")))
    if pre != sorted(set(pre)) or set(pre) != set(os.path.basename(f)[:6] for f in mfiles) or root.get("n") != len(mfiles):
        err.append("root does not match m/*.json")
    used, msizes, models = set(), [], 0
    for f in mfiles:
        msizes.append(os.path.getsize(f))
        if msizes[-1] > MAX_MANUF:
            err.append("%s over %d bytes" % (os.path.basename(f), MAX_MANUF))
        g = json.load(open(f, encoding="utf-8"))
        if set(g) != {"n", "l"} or not g["l"]:
            err.append("%s: bad manufacturer file" % os.path.basename(f))
            continue
        models += len(g["l"])
        for model, ch in g["l"].items():
            if ch not in dfiles:
                err.append("%s: %s -> %s.json missing" % (os.path.basename(f), model or "*", ch))
            used.add(ch)
    if root.get("c") != models:
        err.append("root count %r != %d models in m/" % (root.get("c"), models))
    if dfiles - used:
        err.append("d/: %d unreferenced files" % len(dfiles - used))
    dsizes = [os.path.getsize(os.path.join(stage, "d", h + ".json")) for h in sorted(dfiles)]
    err += ["d/%s.json over %d bytes" % (h, MAX_DESC) for h, n in zip(sorted(dfiles), dsizes) if n > MAX_DESC]
    for h in sorted(dfiles):
        d = json.load(open(os.path.join(stage, "d", h + ".json"), encoding="utf-8"))
        if set(d) - DESC_KEYS:
            err.append("d/%s.json: unknown keys %s" % (h, sorted(set(d) - DESC_KEYS)))
    bfiles = set(os.path.basename(f)[:-4] for f in glob.glob(os.path.join(stage, "b1", "*.xzd")))
    if root.get("b") != BLOB or bfiles != dfiles or len(os.listdir(os.path.join(stage, "b1"))) != len(bfiles):
        err.append("b1/ does not match d/: %d of %d files" % (len(bfiles & dfiles), len(dfiles)))
    bsizes = []
    for h in sorted(bfiles & dfiles):
        blob = open(os.path.join(stage, "b1", h + ".xzd"), "rb").read()
        bsizes.append(len(blob))
        if len(blob) > MAX_BLOB:
            err.append("b1/%s.xzd over %d bytes" % (h, MAX_BLOB))
        if blob != xzd.encode(open(os.path.join(stage, "d", h + ".json"), "rb").read()):
            err.append("b1/%s.xzd is not the description of d/%s.json" % (h, h))
    if proot and proot.get("c") and models < proot["c"] * (1 - max_drop / 100.0):
        err.append("model count dropped %d -> %d (more than %g %%)" % (proot["c"], models, max_drop))
    st = {"root": rsize, "manufacturers": len(mfiles), "m_avg": sum(msizes) // max(1, len(msizes)), "m_max": max(msizes or [0]),
          "descriptions": len(dfiles), "d_max": max(dsizes or [0]), "b_max": max(bsizes or [0]), "b_total": sum(bsizes),
          "total": rsize + sum(msizes) + sum(dsizes) + sum(bsizes)}
    return err, st


DESC_KEYS = {"d", "v", "e", "p", "a", "b", "r", "q", "o", "multi"}


def lst(items, limit=200):
    items = list(items)
    if not items:
        return "none\n"
    more = "\n- ... and %d more" % (len(items) - limit) if len(items) > limit else ""
    return "\n".join("- " + x for x in items[:limit]) + more + "\n"


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0], formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--upstream", required=True, help="clone of u236/homed-service-zigbee at the pinned sha")
    ap.add_argument("--common", help="clone of u236/homed-common (expose.json); default: <upstream>/../homed-common")
    ap.add_argument("--custom", default=os.path.join(HERE, "..", "custom"), help="own descriptions in HOMEd format (default: custom/ of this repository)")
    ap.add_argument("--out", required=True)
    ap.add_argument("--prev", help="previous build to diff against (default: current content of --out)")
    ap.add_argument("--handlers", default=os.path.join(HERE, "..", "handlers"))
    ap.add_argument("--max-drop", type=float, default=20.0, help="fail if the model count drops by more than this %%")
    a = ap.parse_args()

    up = os.path.abspath(a.upstream)
    common = os.path.abspath(a.common or os.path.join(up, "..", "homed-common"))
    src = os.path.join(up, "deploy", "data", "usr", "share", "homed-zigbee")
    sha = subprocess.run(["git", "rev-parse", "HEAD"], cwd=up, capture_output=True, text=True).stdout.strip() or "unknown"
    # expose.json: repository layout deploy/data/usr/share/homed-common/, or a flat copy
    expose = next((p for p in (os.path.join(common, "deploy", "data", "usr", "share", "homed-common", "expose.json"),
                               os.path.join(common, "expose.json")) if os.path.isfile(p)), os.path.join(common, "expose.json"))
    csha = subprocess.run(["git", "rev-parse", "HEAD"], cwd=common, capture_output=True, text=True).stdout.strip() if os.path.isdir(common) else ""

    tmp = tempfile.mkdtemp(prefix="dbci-")
    try:
        stage = os.path.join(tmp, "db")
        rj = os.path.join(tmp, "dbgen.json")
        r = subprocess.run([sys.executable, os.path.join(HERE, "dbgen.py"), "--src", src, "--homed-src", up,
                            "--expose", expose, "--upstream", sha, "--out", stage,
                            "--report-json", rj, "--quiet"] + (["--custom", a.custom] if os.path.isdir(a.custom) else []), capture_output=True, text=True)
        sys.stderr.write(r.stderr)
        if r.returncode:
            sys.exit("dbgen failed: %s" % r.stdout[-2000:])
        rep = json.load(open(rj, encoding="utf-8"))
        st = rep["stats"]
        root, files = load_db(stage)
        proot, prev = load_db(a.prev if a.prev is not None else a.out)
        err, db = check(stage, proot, a.max_drop)
        cov = check_handlers.check(stage, check_handlers.firmware_names(a.handlers))

        new = sorted("%s (%s)" % x for x in files.items() if x[0] not in prev)
        gone = sorted("%s (%s)" % x for x in prev.items() if x[0] not in files)
        changed = sorted("%s (%s)" % x for x in files.items() if x[0] in prev and prev[x[0]] != x[1])
        meta = {"schema": SCHEMA, "upstream": {"repo": "u236/homed-service-zigbee", "sha": sha},
                "common": {"repo": "u236/homed-common", "sha": csha or "none"},
                "generated": root["g"], "minFw": root["f"], "models": root["c"], "custom": len(st["custom"]),
                "bytes": db, "coverage": {"descriptions": cov["descriptions"], "fully_supported": cov["fully_supported"]}}

        unknown = []
        for kind, names in sorted(st["handlers"].items()):
            unknown += ["%s `%s` (%d uses)" % (kind, n, c) for n, c in sorted(names.items())]
        md = ["# Zigbee device library build", "",
              "| | |", "|---|---|",
              "| upstream | u236/homed-service-zigbee `%s` |" % sha,
              "| homed-common | `%s` |" % (csha or "none"),
              "| generated (upstream commit time) | %s |" % root["g"],
              "| schema | %d |" % SCHEMA,
              "| models | %d (from %d records, %d HOMEd files; %d custom) |" % (root["c"], st["records"], st["files"], len(st["custom"])),
              "| exact / wildcard | %d / %d |" % (st["exact"], sum(st["wildcard"].values())),
              "| sizes | root %d B, %d manufacturer files avg %d B / max %d B, %d unique descriptions max %d B (binary: max %d B, total %d B), total %d B (limits %d / %d / %d) |" % (
                  db.get("root", 0), db.get("manufacturers", 0), db.get("m_avg", 0), db.get("m_max", 0), db.get("descriptions", 0), db.get("d_max", 0), db.get("b_max", 0), db.get("b_total", 0), db.get("total", 0), MAX_ROOT, MAX_MANUF, MAX_DESC),
              "| vs previous build | %d new, %d changed, %d removed%s |" % (len(new), len(changed), len(gone), "" if proot else " (no previous build)"),
              "| schema regressions | %s |" % (len(err) or "none"), ""]
        if err:
            md += ["## Schema regressions (build FAILED)", "", lst(err)]
        md += ["## Custom descriptions (custom/, win over the HOMEd import)", "", lst(st["custom"]), "## New models", "", lst(new), "## Changed models", "", lst(changed), "## Removed models", "", lst(gone),
               "## Handler names unknown to the HOMEd registry", "", lst(unknown),
               "## Models not converted", "", lst(sorted(set("%s / %s: %s" % (s["manufacturer"], s["model"] or "*", s["reason"]) for s in st["skipped"]))),
               check_handlers.markdown(cov), ""]

        if os.path.isdir(a.out):
            for x in OUT_ITEMS:
                p = os.path.join(a.out, x)
                shutil.rmtree(p) if os.path.isdir(p) else (os.remove(p) if os.path.exists(p) else None)
        os.makedirs(a.out, exist_ok=True)
        for x in ("index.json", "m", "d", "b1"):
            (shutil.copytree if x != "index.json" else shutil.copy)(os.path.join(stage, x), os.path.join(a.out, x))
        with open(os.path.join(a.out, "meta.json"), "w", encoding="utf-8") as f:
            json.dump(meta, f, indent=1, sort_keys=True)
            f.write("\n")
        with open(os.path.join(a.out, "coverage.json"), "w", encoding="utf-8") as f:
            json.dump(cov, f, indent=1, sort_keys=True)
            f.write("\n")
        with open(os.path.join(a.out, "report.md"), "w", encoding="utf-8") as f:
            f.write("\n".join(md))
        print("dbci: %d models, %d new / %d changed / %d removed, coverage %d/%d, %d regressions" % (
            root["c"], len(new), len(changed), len(gone), cov["fully_supported"], cov["descriptions"], len(err)))
        for e in err[:20]:
            print("REGRESSION: " + e, file=sys.stderr)
        if len(err) > 20:
            print("REGRESSION: ... %d more, see report.md" % (len(err) - 20), file=sys.stderr)
        return 1 if err else 0
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
