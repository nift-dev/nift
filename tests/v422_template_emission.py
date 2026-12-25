#!/usr/bin/env python3
"""v4.22 compiled whole-template emission plan correctness contract.

The plan admits static literals, simple $[path] values and @content. All other
constructs must fall back to the canonical parser with identical output,
diagnostics and warnings.
"""
import json, os, pathlib, subprocess, sys, tempfile
NIFT = os.environ.get("NIFT_BIN", str(pathlib.Path(__file__).resolve().parents[1] / "nift"))
CHECKS = 0
def check(label, cond, detail=""):
    global CHECKS
    CHECKS += 1
    if not cond:
        raise AssertionError(f"{label}: {detail}")
def write(root, rel, text):
    p = root / rel; p.parent.mkdir(parents=True, exist_ok=True); p.write_text(text)
def run(root, *args, ok=True):
    p = subprocess.run([NIFT, *args], cwd=root, capture_output=True, text=True)
    if ok and p.returncode != 0:
        raise AssertionError(f"{' '.join(args)} failed rc={p.returncode}\n{p.stdout}\n{p.stderr}")
    return p
def setup(root, template, pages=(("p/0", "T0", "body0"), ("p/1", "T1", "body1")), optional=False):
    for d in ("templates", "content/p", "public", ".nift"):
        (root / d).mkdir(parents=True, exist_ok=True)
    cfg = {"content-dir": "content/", "content-ext": ".html", "output-dir": "public/",
           "output-ext": ".html", "default-template": "templates/template.html",
           "build-threads": 2, "incremental-mode": "modified"}
    if optional: cfg["optional-content"] = True
    write(root, ".nift/config.json", json.dumps({"config": cfg}))
    write(root, "templates/template.html", template)
    tracked = []
    for name, title, body in pages:
        tracked.append({"name": name, "title": title, "template": "templates/template.html"})
        if body is not None:
            write(root, f"content/{name}.html", body)
    write(root, ".nift/tracked.json", json.dumps({"tracked": tracked}))

with tempfile.TemporaryDirectory(prefix="nift-v422-emit-") as td:
    scratch = pathlib.Path(td)
    # Admitted plan: literals, <, page metadata paths, @content and @content().
    root = scratch / "admitted"; setup(root,
        '<!doctype html>\n<div class="x" data-n="$[page.name]">$[page.title]|$[title]|$[page.name]|$[name]</div>\n<main>@content</main>\n')
    run(root, "build", "--all")
    for name, title, body in (("p/0", "T0", "body0"), ("p/1", "T1", "body1")):
        want = ('<!doctype html>\n<div class="x" data-n="' + name + '">' + title + '|' + title + '|' + name +
                '|' + name + '</div>\n<main>' + body + '</main>\n')
        got = (root / "public" / f"{name}.html").read_text()
        check(f"admitted {name}: exact output", got == want, (got, want))
    # Template edit produces the new plan/output.
    write(root, "templates/template.html", '<p>$[page.title]</p>@content')
    run(root, "build")
    check("admitted edit: updated output", (root / "public/p/0.html").read_text() == "<p>T0</p>body0")
    # @content() empty-parameter form and optional absent content.
    opt = scratch / "optional"; setup(opt, '<x>@content()</x>', pages=(("p/0", "T0", None),), optional=True)
    run(opt, "build", "--all")
    check("optional content: empty insertion", (opt / "public/p/0.html").read_text() == "<x></x>",
          (opt / "public/p/0.html").read_text())
    # Exactly-one-content rule is preserved through the plan.
    extra = scratch / "extra"; setup(extra, '@content@content')
    p = run(extra, "build", "--all", ok=False)
    check("two contents: rejected", p.returncode != 0 and "@content may be executed exactly once" in p.stderr, p.stderr)
    # Unknown simple path stays literal and warns like the canonical parser.
    unknown = scratch / "unknown"; setup(unknown, '<p>$[missing_value]</p>@content')
    run(unknown, "build", "--all")
    check("unknown path: literal output", (unknown / "public/p/0.html").read_text() == "<p>$[missing_value]</p>body0")
    out = run(unknown, "build", "--all")
    check("unknown path: warning parity", "unknown value" in (out.stdout + out.stderr), out.stdout + out.stderr)
    # Non-renderable value diagnostic keeps the template source location.
    diag = scratch / "diag"; setup(diag, 'line1\n<p>$[frontmatter]</p>@content')
    p = run(diag, "build", "--all", ok=False)
    check("diagnostic: fails cleanly", p.returncode != 0 and "cannot render JSON object" in p.stderr, p.stderr)
    check("diagnostic: template line 2", "templates/template.html:2:" in p.stderr, p.stderr)
    # Unsupported constructs fall back to the canonical parser byte-identically.
    for label, template in (
        ("if", '@if(true){Y}else{N}@content'),
        ("for", '<ul>@for(x : [1,2]){<li>$[x]</li>}</ul>@content'),
        ("escape", '\\@literal \\$value @content'),
        ("pre", '<pre>a<b>c</pre>@content'),
        ("break-boundary", 'break@content'),
        ("json", '@json(x, "data/x.json")$[x.v]@content'),
    ):
        r = scratch / label; setup(r, template)
        write(r, "data/x.json", '{"v":42}')
        run(r, "build", "--all")
        check(f"fallback {label}: built", (r / "public/p/0.html").is_file())
    check("fallback if: output", (scratch / "if/public/p/0.html").read_text() == "Ybody0")
    check("fallback for: output", (scratch / "for/public/p/0.html").read_text() == "<ul><li>1</li><li>2</li></ul>body0")
    check("fallback escape: output", (scratch / "escape/public/p/0.html").read_text() == "@literal $value body0")
    check("fallback pre: output", (scratch / "pre/public/p/0.html").read_text() == "<pre>a&lt;b>c</pre>body0")
    check("fallback json: output", (scratch / "json/public/p/0.html").read_text() == "42body0")
print(f"PASS v422 template emission ({CHECKS} checks)")
