#!/usr/bin/env python3
"""Generate lain-website/app/language.generated.json from lain-website/showcase/catalog.json.

Every program the site shows is compiled here, by the compiler built from `git archive REV`
(default HEAD), and what the site prints about it is what the compiler printed: the verdict,
the emitted C of a function, a dump, a certificate and its replay, a program's stdout. A
specimen that does not behave as the catalog says (an accepted program that is refused, a
refused one that is not, or with another code) fails the run, so the site cannot say what the
compiler no longer does. Grammar productions are cut out of spec/grammar.tex, and the text
written for a card is held to its programs (check_prose).

  scripts/website/gen_showcase.py                  build HEAD, regenerate
  scripts/website/gen_showcase.py --lain ./lain    use this binary (std/ is taken from the repo)
  scripts/website/gen_showcase.py --check          regenerate to a temp file, diff with the committed one
  scripts/website/gen_showcase.py --label f0729592 the compiler label the home shows (default: the
                                                   last commit to src/ or std/ in this tree)
"""
import argparse, difflib, json, re, subprocess, sys, tempfile, shutil
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SITE = ROOT / "lain-website"
SHOW = SITE / "showcase"
OUT = SITE / "app" / "language.generated.json"
TIMEOUT = 240
TMP = None  # one temporary root for the build and every specimen, removed at exit


def sh(cmd, cwd, timeout=TIMEOUT):
    try:
        p = subprocess.run(["prlimit", "--as=3500000000"] + cmd, cwd=cwd, capture_output=True,
                           text=True, timeout=timeout)
        return p.returncode, p.stdout, p.stderr
    except subprocess.TimeoutExpired:
        return 124, "", "timed out after %d s" % timeout


def build(rev):
    tmp = Path(tempfile.mkdtemp(prefix="build_", dir=TMP))
    tar = subprocess.run(["git", "archive", rev], cwd=ROOT, capture_output=True, check=True).stdout
    subprocess.run(["tar", "-x", "-C", str(tmp)], input=tar, check=True)
    subprocess.run(["gcc", "-std=c99", "-O2", "-w", "-o", str(tmp / "lain"),
                    "src/frontends/lain/main.c", "-I", "src"], cwd=tmp, check=True)
    return tmp / "lain", tmp / "std"


def grammar_rule(rule, text):
    m = re.search(r"^%s\s+::=.*$" % re.escape(rule), text, re.M)
    if not m:
        raise SystemExit("grammar rule not found in spec/grammar.tex: " + rule)
    out = []
    for i, line in enumerate(text[m.start():].split("\n")):
        if i and (not line.strip() or re.match(r"^[a-z][a-z0-9-]*\s+::=", line)
                  or line.startswith("\\")):
            break
        out.append(line.rstrip())
    return "\n".join(out)


LOCAL_DECL = re.compile(r"^\s+(?!return\b)\w+\s*\*?(\s*restrict)?\s+(v|slot)\d+;$")


def keywords():
    """The highlighter's keywords are the lexer's, so the site cannot colour a word Lain does not have."""
    tok = (ROOT / "src" / "frontends" / "lain" / "token.h").read_text(encoding="utf-8")
    return sorted(set(re.findall(r'strncmp\(lexeme, "(\w+)", \d+\) == 0\)\s+return TOKEN_KEYWORD_', tok)))


def wrap_signature(line):
    """A function's first line as the site shows it: each `__attribute__((...))` on its own line,
    and a long parameter list one parameter a line. Only whitespace changes."""
    out, static = [], line.startswith("static __attribute__((")
    line = line[len("static "):] if static else line
    while line.startswith("__attribute__(("):
        depth = 0
        for k, ch in enumerate(line):
            depth += ch == "("
            depth -= ch == ")"
            if ch == ")" and depth == 0:
                break
        out.append(line[:k + 1])
        line = line[k + 1:].lstrip()
    head, _, params = line.partition("(")
    params, _, tail = params.rpartition(")")
    if len(line) > 56 and "(" not in params:
        ps = [x.strip() for x in params.split(",")]
        line = head + "(" + (",\n    ").join(ps) + ")" + tail
    return ("static " if static else "") + "\n".join(out + [line])


def c_function(csrc, fn):
    lines = csrc.split("\n")
    # `lain_f_<fn>(`, or `main(` itself, which keeps its C name.
    pat = re.compile(r"\b(?:\w+_)?%s\(.*\)\s*\{$" % re.escape(fn))
    for i, line in enumerate(lines):
        if pat.search(line):
            j = i
            while lines[j] != "}":
                j += 1
            # The local declarations (`uint64_t v4;`) are left out, as in the README's listings.
            return "\n".join([wrap_signature(lines[i])] + [l for l in lines[i + 1:j + 1]
                             if not l.startswith("#line") and not LOCAL_DECL.match(l)])
    raise SystemExit("emitted C has no function " + fn)


def _class(c):
    return "s" if c.isspace() else "w" if (c.isalnum() or c == "_") else "p"


def char_spans(x, y):
    """Where line y differs from line x, widened to whole words or operators (`<` -> `<=` marks `<=`)."""
    spans = []
    for tag, i1, i2, j1, j2 in difflib.SequenceMatcher(None, x, y, autojunk=False).get_opcodes():
        if tag == "equal" or j1 == j2:
            continue
        s, e = j1, j2
        while s > 0 and _class(y[s]) != "s" and _class(y[s - 1]) == _class(y[s]):
            s -= 1
        while e < len(y) and _class(y[e]) != "s" and _class(y[e]) == _class(y[e - 1]):
            e += 1
        while s < e and y[s].isspace():
            s += 1
        while e > s and y[e - 1].isspace():
            e -= 1
        if spans and s <= spans[-1][1]:
            spans[-1][1] = max(spans[-1][1], e)
        elif s < e:
            spans.append([s, e])
    return spans


def changes(old, new):
    """The lines of `new` that differ from `old`: a changed line with its changed spans, an added
    line whole (spans null). A deleted line has nothing to mark and is left out."""
    a, b = old.rstrip("\n").split("\n"), new.rstrip("\n").split("\n")
    out = []
    for tag, i1, i2, j1, j2 in difflib.SequenceMatcher(None, a, b, autojunk=False).get_opcodes():
        if tag in ("equal", "delete"):
            continue
        if tag == "replace" and i2 - i1 == j2 - j1:
            out += [{"line": j1 + k + 1, "spans": char_spans(a[i1 + k], b[j1 + k])} for k in range(j2 - j1)]
        elif tag == "replace":
            # Unequal blocks: a new line close to an old one (in order) is a changed line, the
            # rest are added whole. `func get() i32 {` -> `func get() i32 effects io {` marks
            # `effects io`, not the line.
            i = i1
            for k in range(j1, j2):
                best = max(range(i, i2), default=None,
                           key=lambda m: difflib.SequenceMatcher(None, a[m], b[k], autojunk=False).ratio())
                if best is not None and difflib.SequenceMatcher(None, a[best], b[k], autojunk=False).ratio() > 0.6:
                    out.append({"line": k + 1, "spans": char_spans(a[best], b[k])})
                    i = best + 1
                else:
                    out.append({"line": k + 1, "spans": None})
        else:
            out += [{"line": k + 1, "spans": None} for k in range(j1, j2)]
    return out


def locate(f):
    p = ROOT / f if f.startswith("tests/") else SHOW / f
    if not p.exists():
        raise SystemExit("no such specimen: " + f)
    return p


def workdir(lain, std, src_path):
    work = Path(tempfile.mkdtemp(prefix="spec_", dir=TMP))
    shutil.copy(src_path, work / src_path.name)
    (work / "std").symlink_to(std)
    return work


def run_tamper(lain, std, sp, errors, where):
    """A certificate as the compiler wrote it, with one line changed, given back to the checker:
    the specimen's source is that certificate, and its verdict is the checker's refusal."""
    src_path = locate(sp["file"])
    work = workdir(lain, std, src_path)
    name = src_path.name
    rc, out, err = sh([str(lain), name, "-o", "c1.c", "--emit-certificate", "f.cert"], work)
    cert = (work / "f.cert").read_text(encoding="utf-8").rstrip("\n")
    t = sp["tamper"]
    if rc != 0 or cert.count(t["from"]) != 1:
        errors.append("%s: %s: the certificate does not contain %r exactly once" % (where, name, t["from"]))
        return {"label": sp["label"], "file": sp["file"], "source": cert, "lang": "cert", "expect": "refused",
                "verdict": {"rc": rc, "text": "", "code": None, "line": None}, "modes": []}
    bad = cert.replace(t["from"], t["to"])
    (work / "t.cert").write_text(bad + "\n", encoding="utf-8")
    rc2, o2, e2 = sh([str(lain), name, "-o", "c2.c", "--check-certificate", "t.cert"], work)
    text = (o2 + e2).strip()
    if rc2 == 0 or "does not check" not in text:
        errors.append("%s: the changed certificate was not refused (rc=%d)\n%s" % (where, rc2, text[:300]))
    ch = changes(cert, bad)
    return {"label": sp["label"], "file": sp["file"], "source": bad, "lang": "cert", "expect": "refused",
            "info": ["the certificate --emit-certificate wrote for %s" % name, "one line changed, marked"],
            "verdict": {"rc": rc2, "text": text, "code": None, "line": ch[0]["line"] if ch else None,
                        "info": ["lain --check-certificate exited with %d, and wrote no C" % rc2,
                                 "the compiler wrote this certificate, so one that does not check is "
                                 "reported as the compiler's own failure: an internal error"]},
            "changes": ch, "modes": []}


JTOOLS = {}


def judge_tools(lain):
    """The judge's three tools, built from the tree the compiler was built from: the driver that
    states each obligation as a question (a VC), the untrusted solver that answers one with a
    certificate, and judge_check, which runs that answer through the trusted kernel."""
    root = lain.parent if (lain.parent / "src" / "tools").exists() else ROOT
    if str(root) not in JTOOLS:
        d = Path(tempfile.mkdtemp(prefix="jtools_", dir=TMP))
        for t in ("judge_vc_driver", "solve_vc", "judge_check"):
            subprocess.run(["gcc", "-std=c99", "-O2", "-w", "-o", str(d / t), "src/tools/%s.c" % t,
                            "-I", "src"], cwd=root, check=True)
        JTOOLS[str(root)] = d
    return JTOOLS[str(root)]


def judge_question(lain, work, name, m, errors, where):
    """One obligation as the judge decides it: the VC of function m["fn"] whose header ends with
    m["vc"] (its kind and ordinal, e.g. "bounds.hi 0"), the certificate the solver writes for it,
    optionally with one line changed (m["tamper"]), and the kernel's verdict on that certificate."""
    tools = judge_tools(lain)
    rc, out, err = sh([str(tools / "judge_vc_driver"), name], work)
    blocks = re.findall(r"^vc .*?^end$", out, re.M | re.S)
    hit = [b for b in blocks if b.split("\n")[0].split()[1].endswith("." + m["fn"])
           and b.split("\n")[0].endswith(" " + m["vc"])]
    if rc != 0 or len(hit) != 1:
        errors.append("%s: %s: %d VCs of %s end with %r (driver rc=%d)" % (where, name, len(hit), m["fn"],
                                                                          m["vc"], rc))
        return None
    vc = hit[0]
    (work / "q.vc").write_text(vc + "\n", encoding="utf-8")
    rc2, ans, e2 = sh([str(tools / "solve_vc"), "q.vc"], work)
    if not ans.startswith("cert "):
        errors.append("%s: %s: the solver wrote no certificate for %s\n%s" % (where, name, m["vc"], ans[:300]))
        return None
    if "tamper" in m:
        if ans.count(m["tamper"]["from"]) != 1:
            errors.append("%s: the certificate does not contain %r exactly once" % (where, m["tamper"]["from"]))
            return None
        ans = ans.replace(m["tamper"]["from"], m["tamper"]["to"])
    (work / "q.ans").write_text(ans, encoding="utf-8")
    rc3, verdict, e3 = sh([str(tools / "judge_check"), "q.vc", "q.ans"], work)
    verdict = verdict.strip().split("\n")[0]
    want = "REFUSED" if "tamper" in m else "implied"
    if not verdict.startswith(want):
        errors.append("%s: %s: the kernel's verdict is not %s: %s" % (where, name, want, verdict))
    cert = "\n".join(l for l in ans.rstrip("\n").split("\n") if not l.startswith("work "))
    return {"vc": vc, "cert": cert, "verdict": verdict, "n": len(blocks)}


def run_judge_tamper(lain, std, sp, errors, where):
    """A certificate the solver wrote for one obligation, with one line changed, given to the
    kernel: the specimen's source is that certificate, and its verdict is the kernel's refusal."""
    src_path = locate(sp["file"])
    work = workdir(lain, std, src_path)
    t = sp["judge_tamper"]
    q = judge_question(lain, work, src_path.name, {"fn": t["fn"], "vc": t["vc"],
                                                    "tamper": {"from": t["from"], "to": t["to"]}}, errors, where)
    plain = judge_question(lain, work, src_path.name, {"fn": t["fn"], "vc": t["vc"]}, errors, where)
    if not q or not plain:
        return {"label": sp["label"], "file": sp["file"], "source": "", "lang": "cert", "expect": "refused",
                "verdict": {"rc": 1, "text": "", "code": None, "line": None}, "modes": []}
    ch = changes(plain["cert"], q["cert"])
    return {"label": sp["label"], "file": sp["file"], "source": q["cert"], "lang": "cert", "expect": "refused",
            "info": ["the certificate the solver wrote for %s in %s" % (t["vc"], src_path.name),
                     "one line changed, marked"],
            "verdict": {"rc": 1, "text": q["verdict"], "code": None, "line": ch[0]["line"] if ch else None,
                        "info": ["judge_check ran the changed certificate through the kernel",
                                 "inside the compiler, a certificate the kernel refuses stops the "
                                 "compilation as an internal error, and no C is written"]},
            "changes": ch, "modes": []}


def run_specimen(lain, std, sp, errors, where):
    if "tamper" in sp:
        return run_tamper(lain, std, sp, errors, where)
    if "judge_tamper" in sp:
        return run_judge_tamper(lain, std, sp, errors, where)
    src_path = locate(sp["file"])
    source = src_path.read_text(encoding="utf-8")
    work = workdir(lain, std, src_path)
    for w in sp.get("with", []):         # modules the specimen imports, shown as their own specimens
        shutil.copy(locate(w), work / Path(w).name)
    name = src_path.name
    rc, out, err = sh([str(lain), name, "-o", "out.c"], work)
    text = (out + err).strip()
    code = re.search(r"\[(E\d{3})\]", text)
    # the error's own line: a warning printed before it has a `Ln` too
    line = re.search(r"Ln (\d+)", text[code.start():]) if code else None
    code = code.group(1) if code else None
    exp = sp["expect"]
    if exp == "pass":
        ok = rc == 0
    else:
        ok = rc != 0 and code == exp
    if not ok:
        errors.append("%s: %s expected %s, got rc=%d code=%s\n%s" % (where, name, exp, rc, code, text[:600]))
    res = {"label": sp["label"], "file": sp["file"], "source": source.rstrip("\n"),
           "expect": exp, "verdict": {"rc": rc, "text": text, "code": code,
                                      "line": int(line.group(1)) if line else None},
           "modes": []}
    if "base" in sp:
        res["changes"] = changes(locate(sp["base"]).read_text(encoding="utf-8"), source)
    if not ok:
        return res
    if exp != "pass":
        # A refused program can still be run: --check-contracts runs it on the IR's semantics and
        # stops at the first operation or contract that fails.
        for m in sp.get("modes", []):
            if m["kind"] != "check":
                errors.append("%s: %s: a refused program has only the `check` mode" % (where, name))
                continue
            rc2, o2, e2 = sh([str(lain), name, "--check-contracts"], work)
            # The header goes to stderr before the program runs, the program's own output to stdout,
            # and a failing operation or contract to stderr after it: put them back in that order.
            err = e2.rstrip().split("\n")
            start = next((i for i, l in enumerate(err) if l.startswith("lain --")), 0)
            lines = err[start:start + 1] + (o2.rstrip("\n").split("\n") if o2.strip() else []) + err[start + 1:]
            res["modes"].append({"id": "check", "label": "RUN ANYWAY", "text": "\n".join(lines),
                                 "note": "lain --check-contracts exited with %d" % rc2})
        return res
    csrc = (work / "out.c").read_text(encoding="utf-8", errors="replace")
    for m in sp.get("modes", []):
        k = m["kind"]
        if k == "run":
            if "func main" not in source:
                errors.append("%s: %s has no main to run" % (where, name))
                continue
            rc2, o2, e2 = sh([str(lain), name, "--interpret"], work)
            res["modes"].append({"id": "run", "label": "RUN", "text": o2.rstrip("\n") if o2 else "(no output)",
                                 "note": "exit %d" % rc2})
        elif k == "c":
            note = "emitted C, local declarations left out, the first line wrapped"
            if m.get("erasure"):
                rc2, o2, e2 = sh([str(lain), name, "-o", "e.c", "--check-erasure"], work)
                if rc2 != 0:
                    errors.append("%s: %s: --check-erasure failed (rc=%d)" % (where, name, rc2))
                note += "; --check-erasure: the same bytes as the program without its contracts"
            res["modes"].append({"id": "c", "label": "C", "text":
                                 "\n\n".join(c_function(csrc, f) for f in m["fn"]), "note": note})
        elif k == "dump":
            rc2, o2, e2 = sh([str(lain), name, "-o", "d.c", m["flag"]], work)
            res["modes"].append({"id": m["label"], "label": m["label"].upper(), "text": (o2 + e2).strip(),
                                 "note": m["flag"]})
        elif k == "cert":
            rc2, o2, e2 = sh([str(lain), name, "-o", "c1.c", "--emit-certificate", "f.cert"], work)
            cert = (work / "f.cert").read_text(encoding="utf-8").rstrip("\n")
            rc3, o3, e3 = sh([str(lain), name, "-o", "c2.c", "--check-certificate", "f.cert"], work)
            if rc2 != 0 or rc3 != 0:
                errors.append("%s: %s certificate round trip failed (%d, %d)" % (where, name, rc2, rc3))
            res["modes"].append({"id": "proof", "label": "CERTIFICATE", "text": cert,
                                 "note": "--emit-certificate, then --check-certificate: " +
                                         ("accepted, exit 0" if rc3 == 0 else "REFUSED, exit %d" % rc3)})
        elif k == "judge":
            q = judge_question(lain, work, name, m, errors, where)
            if q:
                res["modes"].append({"id": "vc", "label": "QUESTION", "text": q["vc"],
                                     "note": "judge_vc_driver %s: one of the %d questions it states"
                                             % (name, q["n"])})
                res["modes"].append({"id": "jcert", "label": "CERTIFICATE",
                                     "text": q["cert"] + "\n\n" + q["verdict"],
                                     "note": "solve_vc wrote the certificate; judge_check ran it "
                                             "through the kernel"})
    return res


def main():
    global TMP
    with tempfile.TemporaryDirectory(prefix="gen_showcase_") as d:
        TMP = d
        generate()


FIG_INDEX = re.compile(r"access at index (\d+) outside \[0, (\d+)\)")


def figure(lain, std, block, errors, where):
    """A figure's data, read from a run of the compiler, so a figure cannot say what the compiler
    does not."""
    out = {"figure": block["figure"], "caption": block.get("caption", "")}
    kind = block["figure"]
    src_path = locate(block["file"])
    work = workdir(lain, std, src_path)
    name = src_path.name
    if kind == "index":
        # The refused program run anyway: the read that stops it, and the string it searched.
        rc, o, e = sh([str(lain), name, "--check-contracts"], work)
        m = FIG_INDEX.search(o + e)
        lit = re.search(r'"(\w+)"', src_path.read_text(encoding="utf-8"))
        # The figure draws the read one past the end, so that is what the run must have stopped at.
        if not m or not lit or len(lit.group(1)) != int(m.group(2)) or m.group(1) != m.group(2):
            errors.append("%s: figure index: --check-contracts on %s stopped at no read of its string" % (where, name))
            return out
        out["data"] = {"index": int(m.group(1)), "len": int(m.group(2)), "cells": lit.group(1)}
    elif kind == "niche":
        # --dump-niche: the union's C type (its value range in the name), each marker's pattern.
        rc, o, e = sh([str(lain), name, "--dump-niche", "-o", "fig.c"], work)
        t = re.search(r"\[niche\] enum '(__U_u8_r(\d+)_(\d+)_\w+)'.*-> packed into u8", o + e)
        ms = re.findall(r"\[niche\]   (\w+) = (\d+)", o + e)
        if rc != 0 or not t or not ms:
            errors.append("%s: figure niche: --dump-niche on %s packed no union into a byte" % (where, name))
            return out
        out["data"] = {"ctype": t.group(1), "lo": int(t.group(2)), "hi": int(t.group(3)),
                       "markers": [{"name": n, "value": int(v)} for n, v in ms]}
    else:
        errors.append("%s: unknown figure %s" % (where, kind))
    return out


def type_names():
    """The primitive type names, as the compiler's resolver lists them; `iN`/`uN` are matched by INT_TYPE."""
    src = (ROOT / "src" / "frontends" / "lain" / "sema" / "resolve.h").read_text(encoding="utf-8")
    m = re.search(r"static const char \*const prim\[\] = \{(.*?)NULL \};", src, re.S)
    return set(re.findall(r'"(\w+)"', m.group(1))) if m else set()


def effect_names():
    """The effect names, read from the grammar's effect-name rule: identifiers, not keywords, but
    the vocabulary of every effect row."""
    g = (ROOT / "spec" / "grammar.tex").read_text(encoding="utf-8")
    m = re.search(r"^effect-name\s+::=(.*)$", g, re.M)
    return set(re.findall(r'"(\w+)"', m.group(1))) if m else set()


INT_TYPE = re.compile(r"^[iu]([1-9]|[1-5]\d|6[0-4])$")


def flags():
    args = (ROOT / "src" / "frontends" / "lain" / "args.h").read_text(encoding="utf-8")
    return set(f.rstrip("=") for f in re.findall(r'\{\s*"(--[\w-]+=?)"', args))


def excerpt(std, block, errors, where):
    """Lines of a file of the standard library, cut out of the tree the programs were compiled
    with: each part runs from the first line that starts with `start` to the next line equal to
    `end`, so an excerpt that no longer matches the library fails the run."""
    path = std.parent / block["excerpt"]
    lines = path.read_text(encoding="utf-8").split("\n") if path.exists() else []
    parts, spans = [], []
    for start, end in block["parts"]:
        a = next((i for i, l in enumerate(lines) if l.startswith(start)), None)
        b = next((j for j in range(a, len(lines)) if lines[j] == end), None) if a is not None else None
        if b is None:
            errors.append("%s: excerpt: no `%s` ... `%s` in %s" % (where, start, end, block["excerpt"]))
            continue
        parts.append("\n".join(lines[a:b + 1]))
        spans.append([a + 1, b + 1])
    return {"excerpt": block["excerpt"], "text": "\n\n".join(parts), "lines": spans}


def lifecycle(block, specimens, errors, where):
    """A resource's lifecycle, drawn by hand; each mistake on it names a program of the card, and
    the code shown against it is the one the compiler refused that program with."""
    by = {Path(s["file"]).name: s for s in specimens}
    out = {"figure": "lifecycle", "variant": block["variant"], "caption": block.get("caption", ""),
           "data": {"nodes": block["nodes"], "mistakes": []}}
    for m in block["mistakes"]:
        sp = by.get(m["file"])
        code = sp["verdict"]["code"] if sp else None
        if not code:
            errors.append("%s: lifecycle: %s is not a refused program of this card" % (where, m["file"]))
        out["data"]["mistakes"].append({"label": m["label"], "code": code})
    return out


def check_prose(blocks, specimens, where, errors, kws, fl):
    """Prose written for the site is where a site goes wrong, so it is held to the programs: each
    `code` fragment must appear in what the card's programs are or print, or in an excerpt of the
    library (or be a keyword or a flag), and each error code must be one they produce."""
    seen = " ".join(" ".join([s["source"], s["verdict"]["text"]] + [m["text"] for m in s["modes"]])
                    for s in specimens)
    seen += " " + " ".join(b["text"] for b in blocks if isinstance(b, dict) and "excerpt" in b)
    corpus = " ".join(seen.split())
    codes = set(re.findall(r"\[([EW]\d{3})\]", seen))
    files = {Path(s["file"]).name for s in specimens}
    for b in blocks:
        if isinstance(b, dict) and "program" in b and b["program"] not in files:
            errors.append("%s: prose: %s is not a program of this card" % (where, b["program"]))
        if isinstance(b, dict) and b.get("figure") == "lifecycle":
            texts = ["`%s`" % n for n in b["data"]["nodes"]]
        elif isinstance(b, dict) and "h" in b:
            texts = [b["h"]]
        else:
            texts = [b] if isinstance(b, str) else [b.get("caption", "")]
        for t in texts:
            for frag in re.findall(r"`([^`]+)`", t):
                if frag in kws or frag in fl or INT_TYPE.match(frag) or " ".join(frag.split()) in corpus:
                    continue
                errors.append("%s: prose: `%s` is in none of the programs or their output" % (where, frag))
            for code in re.findall(r"\b[EW]\d{3}\b", t):
                if code not in codes:
                    errors.append("%s: prose: %s is not a code these programs produce" % (where, code))


def generate():
    ap = argparse.ArgumentParser()
    ap.add_argument("--lain")
    ap.add_argument("--rev", default="HEAD")
    ap.add_argument("--check", action="store_true")
    ap.add_argument("--label")
    a = ap.parse_args()
    if a.lain:
        lain, std, rev = Path(a.lain).resolve(), ROOT / "std", "binary " + a.lain
    else:
        lain, std = build(a.rev)
        # The last commit that changed the compiler or its library, not a.rev itself: a commit
        # cannot contain its own hash, and a docs or website commit leaves the outputs alone.
        rev = subprocess.run(["git", "log", "-1", "--format=%h", a.rev, "--", "src", "std"], cwd=ROOT,
                             capture_output=True, text=True).stdout.strip()
    # Generated in a scratch clone that has the change committed, the last commit there is one the
    # repository will never have: --label names the compiler the cards were checked against.
    if a.label:
        rev = a.label
    cat = json.loads((SHOW / "catalog.json").read_text(encoding="utf-8"))
    gram = (ROOT / "spec" / "grammar.tex").read_text(encoding="utf-8")
    errors = []
    kws, fl = set(keywords()) | type_names() | effect_names(), flags()

    def prose(blocks, specimens, where):
        def one(b):
            if isinstance(b, str) or "h" in b or "program" in b:
                return b
            if "excerpt" in b:
                return excerpt(std, b, errors, where)
            if b.get("figure") == "lifecycle":
                return lifecycle(b, specimens, errors, where)
            return figure(lain, std, b, errors, where)
        out = [one(b) for b in blocks]
        check_prose(out, specimens, where, errors, kws, fl)
        return out

    def card(c, where):
        if "specimens" not in c:
            return c
        c = dict(c)
        c["grammar"] = [{"rule": r, "text": grammar_rule(r, gram)} for r in c.get("grammar", [])]
        c["specimens"] = [run_specimen(lain, std, s, errors, where) for s in c["specimens"]]
        if "prose" in c:
            c["prose"] = prose(c["prose"], c["specimens"], where)
        print("  ok  " + where, file=sys.stderr)
        return c

    out = {"compiler": rev, "keywords": keywords(), "home": dict(cat["home"]), "parts": []}
    out["home"]["specimens"] = [run_specimen(lain, std, s, errors, "home") for s in cat["home"]["specimens"]]
    for p in cat["parts"]:
        q = {"id": p["id"], "title": p["title"], "families": []}
        for f in p["families"]:
            q["families"].append({"id": f["id"], "title": f["title"], "spec": f.get("spec", ""),
                                  "cards": [card(c, f["id"] + "/" + c["id"]) for c in f["cards"]]})
        out["parts"].append(q)
    if errors:
        print("\n".join("FAIL " + e for e in errors), file=sys.stderr)
        sys.exit(1)
    text = json.dumps(out, indent=1, ensure_ascii=False) + "\n"
    if a.check:
        old = OUT.read_text(encoding="utf-8") if OUT.exists() else "{}"
        # The outputs decide; the compiler label alone (a compiler commit that changes no
        # output) does not.
        x = [l for l in old.split("\n") if not l.startswith(' "compiler": ')]
        y = [l for l in text.split("\n") if not l.startswith(' "compiler": ')]
        if x != y:
            diff = list(difflib.unified_diff(x, y, "committed", "fresh run", n=1, lineterm=""))
            print("\n".join(diff[:60]), file=sys.stderr)
            print("language.generated.json is stale: run scripts/website/gen_showcase.py", file=sys.stderr)
            sys.exit(1)
        return
    OUT.write_text(text, encoding="utf-8")
    n = sum(1 for p in out["parts"] for f in p["families"] for c in f["cards"] if "specimens" in c)
    print("wrote %s: %d cards with specimens, compiler %s" % (OUT.relative_to(ROOT), n, rev), file=sys.stderr)


if __name__ == "__main__":
    main()
