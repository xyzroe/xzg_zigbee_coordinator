#!/usr/bin/env python3
"""dbgen.py - convert the HOMEd ZigBee device library into the xzg_zigbee_coordinator library format.

Input:  HOMEd ZigBee "database" (deploy/data/usr/share/homed-zigbee/*.json):
        { "<manufacturerName>": [ {"modelNames": [...], "description": ..., "properties": [...],
          "actions": [...], "bindings": [...], "reportings": [...], "polls": [...] (-> "q"), "exposes": [...],
          "options": {...}, "endpointId": 1 | [1, 2]} ] }
Output: <out>/index.json, <out>/m/, <out>/d/ - manufacturer chain (root -> manufacturer -> description), see write_db()
        report on stdout (markdown; --report-json for the machine readable form)
Custom descriptions (--custom DIR, repository custom/): the same HOMEd JSON, applied after the HOMEd import;
a custom model replaces the imported description of the same identity (exact manufacturer + model).
--check FILE...: validate HOMEd-format files (custom devices / device external converters), exit 1 on errors.
--c-tables FILE: write the binding/reporting/expose tables the firmware needs to convert external HOMEd files.

Hash = FNV-1a 32 over lower(manufacturer) + 0x1f + model (D4).  An empty part is a wildcard:
HOMEd renames some manufacturers before the lookup (DeviceList::identityHandler), so the real
name is not always known:
  * key "TUYA" + Tuya-like modelNames (HOMEd swaps the fields there)  -> m = model, n = ""
  * key "TUYA" + plain modelNames (fallback by the original model id) -> m = "", n = model
  * LUMI / IKEA of Sweden / ORVIBO / EFEKTA (aliases for several names) -> m = "", n = model
The client tries exact, then m-wildcard, then n-wildcard (zb_fmt_candidates()).

Host only, no dependencies beyond the Python standard library.
"""
import argparse
import datetime
import glob
import json
import os
import re
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import xzd  # noqa: E402

SCHEMA = 2                      # manufacturer chain, see write_db() (1 was the dropped per-model index layout)
BLOB = 1                        # binary descriptions: directory b<BLOB>/
ROOT_HEX = 6                    # root: 24-bit manufacturer hash prefixes (a filter; false positive = one 404)
MANUF_MAX = MODEL_MAX = 32      # zb_types.h manuf[33]/model[33]
NAME_MAX = 30                   # ZB_LIB_NAME_MAX
DESC_MAX = 16 * 1024            # ZB_LIB_MAX_DESC
META_KEYS = ("type", "unit", "class", "enum", "round", "state")   # of homed expose.json (icon is dropped)
SPECIAL = {"switch": "rw", "lock": "rw", "light": "rw", "media": "rw", "cover": "rw", "thermostat": "rw",
           "thermostatProgram": "rw"}                               # ExposeObject::special() + zigbee addition
ALIAS_WILDCARD = ("LUMI", "IKEA of Sweden", "ORVIBO", "EFEKTA")
TUYA_MANUF = re.compile(r"^_(TZ[23E][0-9]{3}|TYZB01)_\S+$")
TS_MODEL = re.compile(r"^TS[0-9]{3}[0-9EF][AB]?$")
KINDS = (("properties", "Property", "prop"), ("actions", "Action", "act"), ("bindings", "Binding", "bind"),
         ("reportings", "Reporting", "rep"), ("polls", "Poll", "poll"))


def fnv(text):
    h = 2166136261
    for b in text.encode("utf-8"):
        h = ((h ^ b) * 16777619) & 0xFFFFFFFF
    return h


def lib_hash(manuf, model):
    return fnv("%s\x1f%s" % (manuf.lower(), model))


def manuf_hash(manuf):
    return fnv(manuf.lower())


def write_db(base, entries, head):
    """three small levels (docs/ZIGBEE_LIBRARY.md "Format"):
    index.json           {"s":2,"b":1,"u":upstream,"g":generated,"f":minFw,"c":<descriptions>,"n":<manufacturers>,
                          "m":"<hex6><hex6>..."}  sorted 24-bit prefixes of fnv(lower(manufacturer)); "" = wildcard group
    m/<hex8>.json        {"n":"<manufacturer>","l":{"<model>":"<content hash>",...}}  "" model = any model of it;
                         the wildcard group (manufacturer "") lists models valid for any manufacturer
    d/<hex8>.json        description without s/m/n (identity comes from the chain), named by fnv(text):
                         content-addressed, shared by every model with the same description, never changes
    b1/<hex8>.xzd        the same description in the binary form of tools/xzd.py ("b":1 in the root announces the directory;
                         firmware without it ignores both). An incompatible change of the form needs b2/ next to b1/."""
    out = base
    for sub in ("m", "d", "b1"):
        os.makedirs(os.path.join(out, sub), exist_ok=True)
        for old in glob.glob(os.path.join(out, sub, "*.*")):
            os.remove(old)
    groups, texts, names = {}, {}, {}
    for h in sorted(entries):
        (manuf, model, _), desc = entries[h][0], entries[h][1]
        body = {k: v for k, v in desc.items() if k not in ("s", "m", "n")}
        text = json.dumps(body, ensure_ascii=False, separators=(",", ":"), sort_keys=True)
        ch = fnv(text)
        if texts.setdefault(ch, text) != text:
            sys.exit("content hash collision %08x" % ch)
        mh = manuf_hash(manuf or "")
        if names.setdefault(mh, (manuf or "").lower()) != (manuf or "").lower():
            sys.exit("manufacturer hash collision %08x %s / %s" % (mh, names[mh], manuf))
        g = groups.setdefault(mh, {"n": manuf or "", "l": {}})
        g["l"][model or ""] = "%08x" % ch
    sizes = {"m": [], "d": [], "b": []}
    for ch, text in texts.items():
        raw = text.encode("utf-8")
        sizes["d"].append(len(raw))
        with open(os.path.join(out, "d", "%08x.json" % ch), "wb") as f:
            f.write(raw)
        try:
            blob = xzd.encode(raw)
        except (ValueError, struct.error) as e:
            sys.exit("%08x: does not fit the binary format: %s" % (ch, e))
        sizes["b"].append(len(blob))
        with open(os.path.join(out, "b1", "%08x.xzd" % ch), "wb") as f:
            f.write(blob)
    for mh, g in groups.items():
        raw = json.dumps({"n": g["n"], "l": dict(sorted(g["l"].items()))}, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
        sizes["m"].append(len(raw))
        with open(os.path.join(out, "m", "%08x.json" % mh), "wb") as f:
            f.write(raw)
    pre = sorted(set(("%08x" % mh)[:ROOT_HEX] for mh in groups))
    root = {"s": SCHEMA, "b": BLOB, "u": head["upstream"], "g": head["generated"], "f": head["minFw"], "c": len(entries),
            "n": len(groups), "m": "".join(pre)}
    rtext = json.dumps(root, separators=(",", ":"))
    with open(os.path.join(out, "index.json"), "w", encoding="utf-8") as f:
        f.write(rtext)
    return {"root": len(rtext), "manufacturers": len(groups), "m_max": max(sizes["m"]), "m_avg": sum(sizes["m"]) // len(sizes["m"]),
            "m_total": sum(sizes["m"]), "d_files": len(texts), "d_max": max(sizes["d"]), "d_total": sum(sizes["d"]),
            "b_max": max(sizes["b"]), "b_total": sum(sizes["b"]),
            "total": len(rtext) + sum(sizes["m"]) + sum(sizes["d"]) + sum(sizes["b"])}


def identity(key, model):
    """-> (manuf or None, model or None, reason)"""
    if key == "TUYA":
        if TUYA_MANUF.match(model) or model.startswith("TUYA"):
            return model, None, "tuya: model is the real manufacturer name"
        return None, model, "tuya: fallback by model id, any manufacturer"
    if key in ALIAS_WILDCARD:
        return None, model, "alias %s: any manufacturer" % key
    return key, model, "exact"


class Homed:
    """Handler registry and binding/reporting tables, parsed from the HOMEd ZigBee sources."""

    REG = r'qRegisterMetaType\s*<\s*(\w+(?:::\w+)*)\s*>\s*\(\s*"(\w+)(Property|Action|Binding|Reporting|Poll)"\s*\)'
    DEF = r"^#define\s+(CLUSTER_\w+|DATA_TYPE_\w+)\s+(0x[0-9A-Fa-f]+|\d+)"
    NUM = r"^(0x[0-9A-Fa-f]+|\d+)$"

    def __init__(self, root):
        self.registry = {k: set() for _, _, k in KINDS}
        self.bind = {}
        self.rep = {}
        self.poll = {}
        self.const = {}
        self.ok = bool(root)
        if not root:
            return
        cls_of = {}
        paths = glob.glob(os.path.join(root, "**", "*.cpp"), recursive=True) + glob.glob(os.path.join(root, "**", "*.h"), recursive=True)
        texts = {}
        for path in paths:
            try:
                text = open(path, encoding="utf-8", errors="replace").read()
            except OSError:
                continue
            texts[path] = text
            for full, name, kind in re.findall(self.REG, text):
                cls_of[(name, kind)] = full.split("::")[-1]
                for _, k, short in KINDS:
                    if k == kind:
                        self.registry[short].add(name)
        for text in texts.values():
            self.const.update(dict((n, int(v, 0)) for n, v in re.findall(self.DEF, text, re.M)))

        def classes(base):
            found = []
            for text in texts.values():
                flat = re.sub(r"\s+", " ", text)
                for name, args in re.findall(r"class\s+(\w+)\s*:\s*public\s+%s\s*{\s*public:\s*\w+\(void\)\s*:\s*%s\(([^)]*)\)" % (base, base), flat):
                    args = re.sub(r"\{([^{}]*)\}", lambda m: "{" + m.group(1).replace(",", "") + "}", args)   # {a, b} lists stay one token
                    found.append((name, [x.strip() for x in args.split(",")]))
            return found

        def val(token):
            return self.const[token] if token in self.const else (int(token, 0) if re.match(self.NUM, token) else -1)

        bind, rep, poll = {}, {}, {}
        for name, args in classes("BindingObject"):
            bind[name] = val(args[1])
        for name, args in classes("ReportingObject"):
            rep[name] = dict(c=val(args[1]), a=[int(x, 0) for x in re.findall(r"0x[0-9A-Fa-f]+|\d+", args[2])], t=val(args[3]),
                             min=int(args[4], 0), max=int(args[5], 0), ch=int(args[6], 0) if len(args) > 6 else 1)
        for name, args in classes("PollObject"):                      # poll.h: PollObject("status", cluster, attribute)
            poll[name] = dict(c=val(args[1]), a=val(args[2]))
        # DB names are registry names ("statusReporting"), the tables are keyed by class name
        self.bind = {n: bind[c] for (n, k), c in cls_of.items() if k == "Binding" and c in bind}
        self.rep = {n: rep[c] for (n, k), c in cls_of.items() if k == "Reporting" and c in rep}
        self.poll = {n: poll[c] for (n, k), c in cls_of.items() if k == "Poll" and c in poll}


def endpoints_of(rec):
    ep = rec.get("endpointId", 1)
    if isinstance(ep, list):
        return [e for e in ep if isinstance(e, int) and 1 <= e <= 254], True
    return [ep if isinstance(ep, int) and 1 <= ep <= 254 else 1], False


def refs(eps, names, key):
    names = [n for n in names if isinstance(n, str) and 0 < len(n) <= NAME_MAX]
    return [{"ep": e, key: names} for e in eps] if names else []


def convert(rec, key, manuf, model, vendor, eps, multi, expose_meta, homed, warn):
    """-> (description dict or None, notes)"""
    out = {}
    if manuf is not None:
        out["m"] = manuf
    if model is not None:
        out["n"] = model
    if isinstance(rec.get("description"), str) and rec["description"]:
        out["d"] = rec["description"][:63]
    if vendor:
        out["v"] = vendor[:NAME_MAX]
    if multi:
        out["multi"] = 1

    props = [p for p in rec.get("properties", []) if isinstance(p, str)]
    acts = [a for a in rec.get("actions", []) if isinstance(a, str)]
    exps = [e for e in rec.get("exposes", []) if isinstance(e, str)]
    for name in exps:
        if len(name) > NAME_MAX:
            warn("expose name longer than %d dropped" % NAME_MAX, name)
    out["e"] = refs(eps, exps, "x")
    out["p"] = refs(eps, props, "n")
    out["a"] = refs(eps, acts, "n")

    binds, reps = [], []
    for b in rec.get("bindings", []):
        if isinstance(b, int) and 0 <= b <= 0xFFFF:
            binds += [{"ep": e, "c": [b]} for e in eps]
        elif isinstance(b, str):
            c = homed.bind.get(b)
            if c is None or c < 0:
                warn("binding without cluster table", b)
            else:
                binds += [{"ep": e, "c": [c]} for e in eps]
    for r in rec.get("reportings", []):
        if not isinstance(r, str):
            continue
        t = homed.rep.get(r)
        if not t or t["c"] < 0 or t["t"] < 0 or not t["a"]:
            warn("reporting without table", r)
            continue
        for e in eps:
            reps += [{"ep": e, "c": t["c"], "a": a, "t": t["t"], "min": t["min"], "max": t["max"], "ch": t["ch"]} for a in t["a"]]
    polls = []
    for q in rec.get("polls", []):                                  # homed DeviceList::setupEndpoint: "<name>Poll"
        t = homed.poll.get(q) if isinstance(q, str) else None
        if not t or t["c"] < 0 or t["a"] < 0:
            warn("poll without table", q)
            continue
        polls += [{"ep": e, "c": t["c"], "a": t["a"]} for e in eps]
    if polls:
        out["q"] = polls
    if binds:
        out["b"] = binds
    if reps:
        out["r"] = reps

    # options: verbatim (keys get the "_<ep>" suffix for endpoint arrays, as HOMEd does) + expose metadata
    opts = rec.get("options") if isinstance(rec.get("options"), dict) else {}
    options = {}
    for k, v in opts.items():
        for e in (eps if multi else [None]):
            options[k if e is None else "%s_%d" % (k, e)] = v
    for e in eps:
        for name in exps:
            if len(name) > NAME_MAX:
                continue
            base = name.split("_")[0]
            okey = name if not multi else "%s_%d" % (base, e)
            meta = {k: v for k, v in expose_meta.get(base, {}).items() if k in META_KEYS} if base not in SPECIAL else {"type": base}
            own = options.get(okey)
            if isinstance(own, dict):
                meta.update(own)
            access = SPECIAL.get(base)
            if access is None:
                in_p, in_a = base in props, base in acts
                if in_p and in_a:
                    access = "rw"
                elif in_p:
                    access = "r"
                elif in_a:
                    access = "w"
            if not meta and access is None:
                if base not in expose_meta:
                    warn("expose not in expose.json", base)
                continue
            if access:
                meta["access"] = access
            options[okey] = meta
    for e in eps:
        # customAttributes: reportings declared in the options
        for ck in ["customAttributes"] + ["customAttributes_%d" % x for x in eps]:
            items = opts.get(ck) if isinstance(opts.get(ck), dict) else {}
            for aname, a in items.items():
                if not isinstance(a, dict) or not isinstance(a.get("reporting"), dict):
                    continue
                try:
                    c, aid, t = int(a["clusterId"]), int(a["attributeId"]), int(a["dataType"])
                except (KeyError, TypeError, ValueError):
                    continue
                rr = a["reporting"]
                reps.append({"ep": e, "c": c, "a": aid, "t": t, "min": int(rr.get("minInterval", 0)), "max": int(rr.get("maxInterval", 3600)),
                             "ch": int(rr.get("valueChange", 1))})
    if reps and "r" not in out:
        out["r"] = reps
    if options:
        out["o"] = options
    return out


REC_KEYS = ("modelNames", "description", "properties", "actions", "bindings", "reportings", "polls", "exposes", "options",
            "endpointId", "note")


def validate(data, homed):
    """-> list of errors of one HOMEd-format library file (custom/ or a device external converter)"""
    err = []
    if not isinstance(data, dict) or not data:
        return ["top level must be a non-empty object {\"<manufacturerName>\": [records]}"]
    for key, recs in data.items():
        if not key or len(key) > MANUF_MAX:
            err.append("manufacturer %r: empty or longer than %d" % (key, MANUF_MAX))
        if not isinstance(recs, list) or not recs:
            err.append("%s: value must be a non-empty list of records" % key)
            continue
        for i, rec in enumerate(recs):
            where = "%s[%d]" % (key, i)
            if not isinstance(rec, dict):
                err.append("%s: record must be an object" % where)
                continue
            err += ["%s: unknown key %r (HOMEd keys: %s)" % (where, k, ", ".join(REC_KEYS)) for k in rec if k not in REC_KEYS]
            models = rec.get("modelNames")
            if not isinstance(models, list) or not models or not all(isinstance(m, str) and 0 < len(m) <= MODEL_MAX for m in models):
                err.append("%s: modelNames must be a non-empty list of strings (max %d chars)" % (where, MODEL_MAX))
            ep = rec.get("endpointId", 1)
            eps = ep if isinstance(ep, list) else [ep]
            if not eps or not all(isinstance(e, int) and not isinstance(e, bool) and 1 <= e <= 254 for e in eps):
                err.append("%s: endpointId must be 1..254 or a list of them" % where)
            if "description" in rec and not isinstance(rec["description"], str):
                err.append("%s: description must be a string" % where)
            if "options" in rec and not isinstance(rec["options"], dict):
                err.append("%s: options must be an object" % where)
            for list_name, _, short in KINDS + (("exposes", "Expose", "exp"),):
                items = rec.get(list_name, [])
                if not isinstance(items, list):
                    err.append("%s: %s must be a list" % (where, list_name))
                    continue
                for n in items:
                    if short == "bind" and isinstance(n, int) and 0 <= n <= 0xFFFF:
                        continue
                    if not isinstance(n, str) or not 0 < len(n) <= NAME_MAX:
                        err.append("%s: %s item %r must be a name of max %d chars" % (where, list_name, n, NAME_MAX))
                    elif short != "exp" and homed.ok and n not in homed.registry[short]:
                        err.append("%s: %s %r is not a HOMEd handler name" % (where, list_name, n))
                    elif short == "bind" and homed.ok and n not in homed.bind:
                        err.append("%s: binding %r has no cluster table" % (where, n))
                    elif short == "rep" and homed.ok and n not in homed.rep:
                        err.append("%s: reporting %r has no table" % (where, n))
                    elif short == "poll" and homed.ok and n not in homed.poll:
                        err.append("%s: poll %r has no table" % (where, n))
    return err


def c_tables(path, homed, expose_meta):
    """library/zb_homed_tab.c: what the firmware needs to convert a HOMEd file itself (external converter):
    named bindings -> cluster, named reportings / polls -> table, expose name -> type/unit/class (generated, do not edit)."""
    q = lambda v: json.dumps(v, ensure_ascii=False, separators=(",", ":"))
    lines = ["// Generated by tools/dbgen.py --c-tables from HOMEd (u236/homed-service-zigbee + homed-common/expose.json). Do not edit.",
             '#include "zb_homed_tab.h"', "", "const zb_homed_bind_t zb_homed_bind[] = {"]
    lines += ['    {"%s", 0x%04x},' % (n, homed.bind[n]) for n in sorted(homed.bind) if homed.bind[n] >= 0]
    lines += ["};", "const unsigned zb_homed_bind_n = sizeof(zb_homed_bind) / sizeof(zb_homed_bind[0]);", "",
              "const zb_homed_rep_t zb_homed_rep[] = {"]
    for n in sorted(homed.rep):
        t = homed.rep[n]
        if t["c"] < 0 or t["t"] < 0:
            continue
        for x in t["a"]:
            lines.append('    {"%s", 0x%04x, 0x%04x, 0x%02x, %d, %d, %d},' % (n, t["c"], x, t["t"], t["min"], t["max"], t["ch"]))
    lines += ["};", "const unsigned zb_homed_rep_n = sizeof(zb_homed_rep) / sizeof(zb_homed_rep[0]);", "",
              "const zb_homed_poll_t zb_homed_poll[] = {"]
    lines += ['    {"%s", 0x%04x, 0x%04x},' % (n, homed.poll[n]["c"], homed.poll[n]["a"]) for n in sorted(homed.poll) if homed.poll[n]["c"] >= 0 and homed.poll[n]["a"] >= 0]
    lines += ["};", "const unsigned zb_homed_poll_n = sizeof(zb_homed_poll) / sizeof(zb_homed_poll[0]);", "",
              "// expose name -> JSON of its type/unit/class/enum/round/state (expose.json), sorted by name", "const zb_homed_expose_t zb_homed_expose[] = {"]
    for n in sorted(expose_meta):
        meta = {k: v for k, v in expose_meta[n].items() if k in META_KEYS} if isinstance(expose_meta[n], dict) else {}
        if meta and n not in SPECIAL:
            lines.append("    {%s, %s}," % (q(n), q(q(meta))))
    lines += ["};", "const unsigned zb_homed_expose_n = sizeof(zb_homed_expose) / sizeof(zb_homed_expose[0]);", ""]
    with open(path, "w", encoding="utf-8") as f:
        f.write("\n".join(lines))


def merge(parts):
    """HOMEd applies every record of one model that matches, each on its own endpoints: same here."""
    out = {}
    for d in parts:
        for k, v in d.items():
            if k in ("m", "n", "multi"):
                out[k] = v if k not in out or k == "multi" else out[k]
            elif k in ("v", "d"):
                out.setdefault(k, v)
            elif k == "o":
                out.setdefault("o", {}).update(v)
            else:
                out.setdefault(k, []).extend(v)
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0], formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--src", default=os.path.expanduser("~/scratch/homed-zigbee-src/deploy/data/usr/share/homed-zigbee"), help="directory with the HOMEd ZigBee *.json")
    ap.add_argument("--out", help="output directory (index.json, m/, d/ are written below it)")
    ap.add_argument("--custom", help="directory with own descriptions in HOMEd format (repository custom/): added after the import, custom wins")
    ap.add_argument("--check", nargs="+", metavar="FILE", help="only validate HOMEd-format files (custom/ or device external converters); exit 1 on errors")
    ap.add_argument("--c-tables", metavar="FILE", help="write the firmware conversion tables (library/zb_homed_tab.c) and exit")
    ap.add_argument("--homed-src", help="HOMEd ZigBee sources (registry of handlers, binding/reporting tables); default: search upwards from --src")
    ap.add_argument("--expose", default=os.path.expanduser("~/scratch/homed-common/expose.json"), help="homed-common expose.json (type/unit/class/enum of exposes)")
    ap.add_argument("--upstream", help="library version string for index.json (default: git HEAD of --homed-src)")
    ap.add_argument("--implemented", help="file with handler names our firmware implements (one per line): reports the names the DB needs but the firmware lacks")
    ap.add_argument("--report-json", help="also write the report to this file")
    ap.add_argument("--generated", help="timestamp for index.json (default: commit time of --homed-src HEAD, else SOURCE_DATE_EPOCH, else now) - keeps the output byte-identical for the same input")
    ap.add_argument("--min-fw", help="minFw for index.json, YYYYMMDD (default: date of --generated)")
    ap.add_argument("--quiet", action="store_true", help="print only the summary")
    a = ap.parse_args()

    homed_root = a.homed_src
    if not homed_root:
        p = a.src
        while p and not os.path.exists(os.path.join(p, "reporting.h")) and p != os.path.dirname(p):
            p = os.path.dirname(p)
        homed_root = p if os.path.exists(os.path.join(p, "reporting.h")) else None
    homed = Homed(homed_root)
    try:
        expose_meta = json.load(open(a.expose, encoding="utf-8"))
    except (OSError, ValueError):
        expose_meta = {}
        print("warning: expose.json not readable (%s), exposes get no type/unit/class" % a.expose, file=sys.stderr)
    if a.check:
        bad = 0
        for path in a.check:
            try:
                errs = validate(json.load(open(path, encoding="utf-8")), homed)
            except (OSError, ValueError) as e:
                errs = [str(e)]
            if not homed.ok:
                print("%s: warning: HOMEd sources not found, handler names not checked" % path, file=sys.stderr)
            for e in errs:
                print("%s: %s" % (path, e))
            print("%s: %s" % (path, "ok" if not errs else "%d errors" % len(errs)))
            bad += bool(errs)
        return 1 if bad else 0
    if a.c_tables:
        if not homed.ok or not expose_meta:
            sys.exit("--c-tables needs the HOMEd sources and expose.json")
        c_tables(a.c_tables, homed, expose_meta)
        return 0
    if not a.out:
        sys.exit("--out is required")
    implemented = set()
    if a.implemented:
        implemented = set(x.strip() for x in open(a.implemented) if x.strip() and not x.startswith("#"))

    files = sorted(glob.glob(os.path.join(a.src, "*.json")))
    if not files:
        sys.exit("no *.json in %s" % a.src)
    custom = sorted(glob.glob(os.path.join(a.custom, "*.json"))) if a.custom else []

    st = dict(files=len(files), records=0, models=0, merged_models=0, descriptions=0, wildcard={}, exact=0, skipped=[],
              handlers={k: {} for _, _, k in KINDS}, exposes={}, no_props=0, polls=0, size_max=0, size_total=0, oversize=[],
              longest_name=[0, 0, 0], custom=[], custom_errors=[])
    entries = {}       # hash -> [identity, description]
    reasons = {}
    custom_seen = set()

    def note(what, key, model):
        st["skipped"].append({"reason": what, "manufacturer": key, "model": model})

    for path in files + custom:
        is_custom = path in custom
        vendor = os.path.splitext(os.path.basename(path))[0]
        try:
            data = json.load(open(path, encoding="utf-8"))
        except (OSError, ValueError) as e:
            if not is_custom:
                raise
            st["custom_errors"].append("%s: %s" % (path, e))
            continue
        if is_custom:
            st["custom_errors"] += ["%s: %s" % (os.path.basename(path), e) for e in validate(data, homed)]
        for key, recs in data.items():
            for rec in recs if isinstance(recs, list) else []:
                if not isinstance(rec, dict):
                    continue
                st["records"] += 1
                models = rec.get("modelNames")
                if not isinstance(models, list) or not models:
                    note("record without modelNames", key, None)
                    continue
                eps, multi = endpoints_of(rec)
                warns = []

                def warn_add(kind, name, warns=warns):
                    warns.append((kind, name))

                for m in models:
                    if not isinstance(m, str) or not m:
                        continue
                    st["models"] += 1
                    st["longest_name"] = [max(st["longest_name"][0], len(key)), max(st["longest_name"][1], len(m)),
                                          max(st["longest_name"][2], max([len(x) for k in ("properties", "actions", "exposes") for x in rec.get(k, []) or [] if isinstance(x, str)] + [0]))]
                    if key == "GLEDOPTO" and m in ("GL-C-007-1ID", "GL-C-007-2ID"):
                        note("model id is synthesized by HOMEd from the endpoint layout, the device reports GL-C-007", key, m)
                        continue
                    manuf, model, why = identity(key, m)
                    if (manuf is not None and len(manuf) > MANUF_MAX) or (model is not None and len(model) > MODEL_MAX):
                        note("name longer than %d characters" % MANUF_MAX, manuf, model)
                        continue
                    h = lib_hash(manuf or "", model or "")
                    desc = convert(rec, key, manuf, model, vendor, eps, multi, expose_meta, homed, warn_add)
                    if is_custom and h not in custom_seen:
                        # custom wins over the HOMEd import: drop the imported description of this identity
                        custom_seen.add(h)
                        st["custom"].append("%s/%s%s" % (manuf or "*", model or "*", " (replaces import)" if h in entries else ""))
                        entries.pop(h, None)
                    reasons[h] = "custom" if is_custom else why
                    if h in entries:
                        st["merged_models"] += 1
                        entries[h][1] = merge([entries[h][1], desc])
                        continue
                    entries[h] = [(manuf, model, why), desc]
                if not rec.get("properties") and not rec.get("exposes"):
                    st["no_props"] += 1
                for list_name, _, short in KINDS:
                    for n in rec.get(list_name, []) if isinstance(rec.get(list_name), list) else []:
                        if isinstance(n, str) and n not in homed.registry[short]:
                            st["handlers"][short][n] = st["handlers"][short].get(n, 0) + 1
                for kind, name in warns:
                    st["exposes"]["%s: %s" % (kind, name)] = st["exposes"].get("%s: %s" % (kind, name), 0) + 1
                st["polls"] += len(rec.get("polls", []) or [])
    if st["custom_errors"]:
        for e in st["custom_errors"]:
            print("custom: %s" % e, file=sys.stderr)
        sys.exit("dbgen: %d errors in custom descriptions (%s)" % (len(st["custom_errors"]), a.custom))

    missing = {k: {} for k in ("prop", "act")}
    for h in sorted(entries):
        d = entries[h][1]
        raw = json.dumps(d, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
        st["descriptions"] += 1
        why = reasons[h]
        if why == "exact":
            st["exact"] += 1
        else:
            st["wildcard"][why] = st["wildcard"].get(why, 0) + 1
        st["size_max"], st["size_total"] = max(st["size_max"], len(raw)), st["size_total"] + len(raw)
        if len(raw) > DESC_MAX:
            st["oversize"].append("%s/%s" % (d.get("m", "*"), d.get("n", "*")))
        if implemented:
            for short, k in (("prop", "p"), ("act", "a")):
                for item in d.get(k, []):
                    for n in item["n"]:
                        if n not in implemented:
                            missing[short][n] = missing[short].get(n, 0) + 1

    upstream = a.upstream
    if not upstream and homed_root and os.path.isdir(os.path.join(homed_root, ".git")):
        import subprocess
        upstream = subprocess.run(["git", "rev-parse", "HEAD"], cwd=homed_root, capture_output=True, text=True).stdout.strip()
    gen = a.generated
    if not gen and homed_root and os.path.isdir(os.path.join(homed_root, ".git")):
        import subprocess
        ct = subprocess.run(["git", "log", "-1", "--format=%ct"], cwd=homed_root, capture_output=True, text=True).stdout.strip()
        if ct.isdigit():
            gen = datetime.datetime.fromtimestamp(int(ct), datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    if not gen and os.environ.get("SOURCE_DATE_EPOCH", "").isdigit():
        gen = datetime.datetime.fromtimestamp(int(os.environ["SOURCE_DATE_EPOCH"]), datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    if not gen:
        gen = datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    head = {"upstream": upstream or "unknown", "generated": gen, "minFw": a.min_fw or gen[:10].replace("-", "")}
    db = write_db(a.out, entries, head)

    report = {"homed_src": homed_root, "handlers_known": homed.ok, "tables": {"bindings": sorted(homed.bind), "reportings": sorted(homed.rep)},
              "expose_meta": len(expose_meta), "head": head, "db": db, "stats": st, "missing_in_firmware": missing}
    if a.report_json:
        with open(a.report_json, "w", encoding="utf-8") as f:
            json.dump(report, f, indent=1, ensure_ascii=False)
    if a.quiet:
        print("dbgen: %d descriptions (%d custom) from %d records in %d files; root %d B, %d manufacturer files (avg %d B, max %d B), %d unique descriptions (max %d B), total %d B" % (st["descriptions"], len(st["custom"]), st["records"], st["files"], db["root"], db["manufacturers"], db["m_avg"], db["m_max"], db["d_files"], db["d_max"], db["total"]))
        return 0
    print("# dbgen report\n")
    print("| | |\n|---|---|")
    print("| HOMEd library files | %d |" % st["files"])
    print("| records / model names | %d / %d |" % (st["records"], st["models"]))
    print("| descriptions written | %d (%d model names were extra records of the same model, merged) |" % (st["descriptions"], st["merged_models"]))
    print("| exact (manufacturer + model) | %d |" % st["exact"])
    for why, n in sorted(st["wildcard"].items(), key=lambda x: -x[1]):
        print("| wildcard: %s | %d |" % (why, n))
    print("| skipped model names | %d |" % len(st["skipped"]))
    for item in sorted(set("%s/%s (%s)" % (s["manufacturer"], s["model"] or "*", s["reason"]) for s in st["skipped"])):
        print("|   %s | |" % item)
    print("| custom descriptions (custom/, win over the import) | %d |" % len(st["custom"]))
    for item in st["custom"]:
        print("|   %s | |" % item)
    print("| root index.json | %d bytes, %d manufacturers |" % (db["root"], db["manufacturers"]))
    print("| m/*.json | avg %d bytes, max %d bytes, %d total |" % (db["m_avg"], db["m_max"], db["m_total"]))
    print("| d/*.json (content-addressed) | %d files, max %d bytes, %d total; total %d bytes |" % (db["d_files"], db["d_max"], db["d_total"], db["total"]))
    print("| b1/*.xzd (binary form) | max %d bytes, %d total |" % (db["b_max"], db["b_total"]))
    print("| descriptions with identity (before dedup) | %d bytes total, %d bytes max, %d over %d KB |" % (st["size_total"], st["size_max"], len(st["oversize"]), DESC_MAX // 1024))
    for item in st["oversize"]:
        print("|   oversized %s | |" % item)
    print("| longest manufacturer / model / handler name | %d / %d / %d (limits %d / %d / %d) |" % (st["longest_name"][0], st["longest_name"][1], st["longest_name"][2], MANUF_MAX, MODEL_MAX, NAME_MAX))
    print("| handler tables from HOMEd sources | %d bindings, %d reportings, %d polls |" % (len(homed.bind), len(homed.rep), len(homed.poll)))
    print("| records without properties/exposes | %d |" % st["no_props"])
    for short, title in (("prop", "properties"), ("act", "actions"), ("bind", "bindings"), ("rep", "reportings"), ("poll", "polls")):
        u = st["handlers"][short]
        print("| %s names not in the HOMEd registry | %d names, %d uses |" % (title, len(u), sum(u.values())))
        for n, c in sorted(u.items(), key=lambda x: -x[1]):
            print("|   %s | %d |" % (n, c))
    print("| expose warnings | %d kinds |" % len(st["exposes"]))
    for n, c in sorted(st["exposes"].items(), key=lambda x: -x[1])[:30]:
        print("|   %s | %d |" % (n, c))
    print("| polls (key \"q\") | %d |" % st["polls"])
    if implemented:
        for short, title in (("prop", "properties"), ("act", "actions")):
            print("| %s names used in descriptions but not in --implemented | %d names, %d descriptions |" % (title, len(missing[short]), sum(missing[short].values())))
            for n, c in sorted(missing[short].items(), key=lambda x: -x[1])[:40]:
                print("|   %s | %d |" % (n, c))
    return 0


if __name__ == "__main__":
    sys.exit(main())
