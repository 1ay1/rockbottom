#!/usr/bin/env python3
"""Build the website: site/pages/*.md -> docs/, which GitHub Pages serves.

    pip install markdown
    python3 site/build.py          # write it
    python3 site/build.py --check  # fail if docs/ is not what this would write

Every page is static HTML; app.js only adds search, themes and copy buttons.
In a page, besides Markdown:
    [[Ctrl+K]]                    a key
    {shot:window-cpu|alt|caption} a picture, dark and light (stage/shots.sh takes them)
    Note: / Tip: / Next: ...      a paragraph with its label in the margin. "Next" is
                                  for what is not in RELEASED yet, and disappears
                                  when NEXT is turned off for a release.
    ```run rb --help              the program's real output (build/gui/rb)
"""
import html, json, re, shutil, subprocess, sys, tempfile
from datetime import date
from pathlib import Path

import markdown

RELEASED = "0.8.0"   # what the installer gives
NEXT = True          # master has things RELEASED hasn't: say so where it matters
SITE = "https://1ay1.github.io"
BASE = "/rockbottom"
REPO = "https://github.com/1ay1/rockbottom"

here = Path(__file__).resolve().parent
root = here.parent
GROUPS = ["getting started", "using it", "your system", "reference"]


def read(path):
    text = path.read_text()
    head, body = re.match(r"---\n(.*?)\n---\n(.*)", text, re.S).groups()
    page = dict(line.split(": ", 1) for line in head.splitlines())
    if not NEXT:
        body = re.sub(r"^Next: .*?(\n\n|\Z)", "", body, flags=re.S | re.M)
    page.update(slug=path.stem.split("-", 1)[1], order=int(path.stem.split("-")[0]), body=body.strip())
    return page


def code_kind(code):
    """What a piece of inline code is, for its colour: as xibe.ai does."""
    code = html.unescape(code)
    if re.match(r"(rb|rb\.exe|cmake|git|curl|irm|brew|sh|tests/cost\.py)( |$)", code): return "cmd"
    if re.match(r"--?[A-Za-z]|[A-Z][A-Z_]+$|[a-z_]+=", code): return "env"
    if re.match(r"(user|state|port|cpu|mem|pid|name|cmd|!)[:\w]", code) and " " not in code[:5]: return "val"
    if re.match(r"[~/.%\\]|.*/", code): return "path"
    return ""


def shot(match):
    name, alt, *caption = match[1].split("|")
    size = None
    out = []
    for mode in ("dark", "light"):
        file = root / "docs/img" / f"{name}-{mode}.webp"
        size = webp_size(file)
        src = f"{BASE}/img/{name}-{mode}.webp"
        out.append(f'<a class="only-{mode}" href="{src}"><img src="{src}" width="{size[0] // 2}" height="{size[1] // 2}" loading="lazy" decoding="async" alt="{html.escape(alt, True)}"></a>')
    narrow = ' class="narrow"' if size[0] < 1200 else ""
    return f'<figure{narrow}>{"".join(out)}{"<figcaption>" + caption[0] + "</figcaption>" if caption else ""}</figure>'


def webp_size(file):
    b = file.read_bytes()[:30]
    if b[12:16] == b"VP8 ": return int.from_bytes(b[26:28], "little") & 0x3FFF, int.from_bytes(b[28:30], "little") & 0x3FFF
    if b[12:16] == b"VP8L":
        n = int.from_bytes(b[21:25], "little")
        return (n & 0x3FFF) + 1, (n >> 14 & 0x3FFF) + 1
    return int.from_bytes(b[24:27], "little") + 1, int.from_bytes(b[27:30], "little") + 1


def fence(match):
    lang, arg, code = match[1], match[2].strip(), match[3]
    if lang == "run":
        rb, *args = arg.split()
        code = subprocess.run([root / "build/gui/rb", *args], capture_output=True, text=True, check=True).stdout
        return f'<div class="code"><span class="from">{html.escape(arg)}</span><pre><code>{html.escape(code)}</code></pre></div>\n'
    lines = []
    for line in code.rstrip("\n").split("\n"):
        text, note = html.escape(line, False), ""
        if lang in ("sh", "powershell", "config"):
            if m := re.match(r"(.*?)(\s*(?<![^\s])#.*)$", text): text, note = m[1], f'<span class="c">{m[2]}</span>'
            lines.append(f'<span class="{"cmd" if text.strip() and lang != "config" else ""}">{text}{note}</span>')
        else:
            lines.append(text)
    return f'<div class="code" data-lang="{lang}"><pre><code>{chr(10).join(lines)}</code></pre></div>\n'


def render(body):
    kept = []
    def keep(text):
        kept.append(text)
        return f"\n\n@@{len(kept) - 1}@@\n\n"
    body = re.sub(r"^```(\w*)([^\n]*)\n(.*?)^```$", lambda m: keep(fence(m)), body, flags=re.S | re.M)
    body = re.sub(r"^\{shot:(.*?)\}$", lambda m: keep(shot(m)), body, flags=re.M)
    body = re.sub(r"\[\[(.+?)\]\]", lambda m: "<kbd>" + html.escape(m[1]) + "</kbd>", body)
    md = markdown.Markdown(extensions=["tables", "toc", "sane_lists", "md_in_html"], extension_configs={"toc": {"toc_depth": "2-3"}})
    out = md.convert(body)
    out = re.sub(r"<p>@@(\d+)@@</p>", lambda m: kept[int(m[1])], out)
    out = re.sub(r"<p>(Note|Tip|Next): ", lambda m: f'<p class="hung {m[1].lower()}"><span class="tag">{m[1].lower()}</span>', out)
    out = re.sub(r"<code>([^<]*)</code>(?!</pre>)", lambda m: f'<code class="{code_kind(m[1])}">{m[1]}</code>' if code_kind(m[1]) else m[0], out)
    out = re.sub(r"<table>(.*?)</table>", r'<div class="table"><table>\1</table></div>', out, flags=re.S)
    out = re.sub(r'<h([23]) id="([^"]+)">(.*?)</h\1>', r'<h\1 id="\2"><a class="anchor" href="#\2" aria-label="Link to this section"></a>\3</h\1>', out)
    toc = [(t["level"], t["id"], t["name"]) for t in flat(md.toc_tokens)]
    return links(out), toc


def flat(tokens):
    for t in tokens:
        yield t
        yield from flat(t["children"])


def links(text):
    return re.sub(r'(href|src)="/(?!/|rockbottom/)', rf'\1="{BASE}/', text)


def plain(text):
    text = re.sub(r"<figure.*?</figure>", " ", text, flags=re.S)
    return re.sub(r"\s+", " ", html.unescape(re.sub(r"<[^>]+>", " ", text))).strip()


def sections(page):
    """What the search looks through: a page, and each part of it."""
    parts = re.split(r'<h[23] id="([^"]+)">(.*?)</h[23]>', page["html"], flags=re.S)
    yield [page["title"], "", page["slug"], (page["desc"] + " " + plain(parts[0]))[:600]]
    for at, title, text in zip(parts[1::3], parts[2::3], parts[3::3]):
        yield [page["title"], plain(title), f'{page["slug"]}/#{at}', plain(text)[:900]]


def shell(title, desc, path, main, current="", extra="", index=True):
    nav = [("docs", "docs", "docs"), ("install", "install", "install"), ("keys", "keys", "keys"), ("what it costs", "cost", "cost")]
    top = "".join(f'<a href="{BASE}/{to}/"{" aria-current=page" if current == mark else ""}>{name}</a>' for name, to, mark in nav)
    return f"""<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>{html.escape(title)}</title>
<meta name="description" content="{html.escape(desc, True)}">
<meta name="robots" content="{'index, follow, max-image-preview:large' if index else 'noindex'}">
<link rel="canonical" href="{SITE}{BASE}{path}">
<meta name="color-scheme" content="dark light">
<link rel="icon" href="{BASE}/icon.svg" type="image/svg+xml">
<link rel="preload" href="{BASE}/fonts/mono-400.woff2" as="font" type="font/woff2" crossorigin>
<meta property="og:type" content="website">
<meta property="og:site_name" content="rockbottom">
<meta property="og:title" content="{html.escape(title, True)}">
<meta property="og:description" content="{html.escape(desc, True)}">
<meta property="og:url" content="{SITE}{BASE}{path}">
<meta property="og:image" content="{SITE}{BASE}/img/share.png">
<meta property="og:image:alt" content="rockbottom: the verdict on top, dials, the last hour, apps and processes below">
<meta name="twitter:card" content="summary_large_image">
<script>(function(d){{try{{var t=localStorage.getItem("rb-theme"),c=localStorage.getItem("rb-css");if(t)d.dataset.theme=t;if(c)d.style.cssText=c}}catch(e){{}}d.classList.add("js")}})(document.documentElement)</script>
<link rel="stylesheet" href="{BASE}/style.css">
<script src="{BASE}/app.js" defer></script>
{extra}</head>
<body>
<a class="skip" href="#main">skip to the text</a>
<header class="nav">
  <a class="brand" href="{BASE}/"><i>▌</i>rockbottom</a>
  <a class="ver" href="{REPO}/releases/latest">v{RELEASED}</a>
  <nav aria-label="Site">{top}</nav>
  <div class="right"><button type="button" class="js-only" data-open="search">search <kbd>/</kbd></button><a href="{REPO}">github</a><button type="button" class="js-only" data-open="themes">theme <span class="swatch" aria-hidden="true"><b></b><b></b><b></b><b></b></span></button></div>
</header>
{main}
</body>
</html>
"""


def sidebar(pages, slug):
    out = []
    for g in GROUPS:
        rows = "".join(f'<li><a href="{BASE}/{p["slug"]}/"{" aria-current=page" if p["slug"] == slug else ""}>{p["nav"]}</a></li>' for p in pages if p["group"] == g)
        out.append(f"<p>{g}</p><ul>{rows}</ul>")
    return "".join(out)


def doc(page, pages):
    i = pages.index(page)
    toc = "".join(f'<li class="l{level}"><a href="#{at}">{name}</a></li>' for level, at, name in page["toc"])
    def step(p, word): return f'<a rel="{word}" href="{BASE}/{p["slug"]}/"><span>{"previous" if word == "prev" else word}</span>{p["title"]}</a>' if p else "<span></span>"
    around = step(pages[i - 1] if i else None, "prev") + step(pages[i + 1] if i + 1 < len(pages) else None, "next")
    side = sidebar(pages, page["slug"])
    main = f"""<div class="docs">
<aside class="side"><nav aria-label="Documentation">{side}</nav></aside>
<main id="main">
<details class="pages"><summary>{page["group"]} · {page["nav"]}</summary><nav aria-label="Documentation">{side}</nav></details>
<h1>{page["title"]}</h1>
<p class="lead">{page["desc"]}</p>
<p class="meta"><button type="button" class="js-only" data-copy-page>copy page</button><a href="{BASE}/{page["slug"]}/index.md">view .md</a><a href="{REPO}/edit/master/site/pages/{page["file"]}">edit</a></p>
<article>{page["html"]}</article>
<nav class="around" aria-label="Next pages">{around}</nav>
</main>
<aside class="toc">{f'<p>on this page</p><ul>{toc}</ul>' if len(page["toc"]) > 1 else ''}</aside>
</div>"""
    current = page["slug"] if page["slug"] in ("install", "keys", "cost") else "docs"
    return shell(f'{page["title"]} · rockbottom', page["desc"], f'/{page["slug"]}/', main, current)


def build(out):
    pages = []
    for file in sorted((here / "pages").glob("*.md")):
        page = read(file)
        page["file"] = file.name
        page["html"], page["toc"] = render(page["body"])
        pages.append(page)

    def write(path, text):
        path = out / path
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text)

    for page in pages:
        write(f'{page["slug"]}/index.html', doc(page, pages))
        text = re.sub(r"^\{shot:(.*?)\}\n*", "", page["body"], flags=re.M).replace("[[", "`").replace("]]", "`")
        text = re.sub(r"^```run (.*)\n```$", r"Run `\1`.", text, flags=re.M)
        write(f'{page["slug"]}/index.md', f'# {page["title"]}\n\n{page["desc"]}\n\n' + text.replace("](/", f"]({SITE}{BASE}/") + "\n")

    faq = next(p for p in pages if p["slug"] == "faq")
    asked = [{"@type": "Question", "name": name, "acceptedAnswer": {"@type": "Answer", "text": s[3]}} for (_, _, name), s in zip(faq["toc"], list(sections(faq))[1:])]
    about = {"@context": "https://schema.org", "@graph": [
        {"@type": "SoftwareApplication", "name": "rockbottom", "alternateName": "rb", "applicationCategory": "UtilitiesApplication", "operatingSystem": "Linux, macOS, Windows",
         "softwareVersion": RELEASED, "url": f"{SITE}{BASE}/", "downloadUrl": f"{REPO}/releases/latest", "license": "https://opensource.org/licenses/MIT", "image": f"{SITE}{BASE}/img/share.png",
         "author": {"@type": "Person", "name": "Ayush Bhat"}, "offers": {"@type": "Offer", "price": "0", "priceCurrency": "USD"}},
        {"@type": "FAQPage", "mainEntity": asked}]}
    home = (here / "home.html").read_text().replace("{{version}}", RELEASED)
    if not NEXT: home = re.sub(r"<!--next-->.*?<!--/next-->", "", home, flags=re.S)
    home = links(re.sub(r"\{shot:(.*?)\}", shot, home))
    desc = "rockbottom (rb) is a free system monitor for Linux, macOS and Windows that tells you in one sentence whether your computer is fine and which process is to blame if it isn't."
    write("index.html", shell("rockbottom — a system monitor that reads the numbers for you", desc, "/", home, extra=f'<script type="application/ld+json">{json.dumps(about, ensure_ascii=False)}</script>\n'))
    lost = f'<main id="main" class="lost"><p><b class="critical">× critical</b> <span id="path">this page</span> is missing</p><p><a href="{BASE}/">home</a> · <a href="{BASE}/docs/">docs</a> · <a href="{REPO}/issues">tell us</a></p></main>'
    write("404.html", shell("Page not found · rockbottom", "This page is missing.", "/404.html", lost, index=False))

    write("search.json", json.dumps([s for p in pages for s in sections(p)], ensure_ascii=False, separators=(",", ":")))
    listed = "\n".join(f'- [{p["title"]}]({SITE}{BASE}/{p["slug"]}/index.md): {p["desc"]}' for p in pages)
    write("llms.txt", f"# rockbottom\n\n> {desc}\n\n{listed}\n")
    urls = "".join(f"  <url><loc>{SITE}{BASE}{p}</loc></url>\n" for p in ["/"] + [f'/{p["slug"]}/' for p in pages])
    write("sitemap.xml", f'<?xml version="1.0" encoding="UTF-8"?>\n<urlset xmlns="http://www.sitemaps.org/schemas/sitemap/0.9">\n{urls}</urlset>\n')
    write("robots.txt", f"User-agent: *\nAllow: /\n\nSitemap: {SITE}{BASE}/sitemap.xml\n")
    for name in ("style.css", "app.js"): shutil.copy(here / name, out / name)
    check_links(out)
    return len(pages)


def check_links(out):
    ids = {}
    files = list(out.rglob("*.html"))
    for f in files: ids[f] = set(re.findall(r'id="([^"]+)"', f.read_text()))
    bad = []
    for f in files:
        for to in re.findall(rf'(?:href|src)="((?:{BASE}/|#)[^"]*)"', f.read_text()):
            path, _, at = to.partition("#")
            target = f if not path else out / path[len(BASE) + 1:]
            if path.endswith("/"): target = target / "index.html"
            there = target.exists() or (root / "docs" / target.relative_to(out)).exists()
            if not there or (at and at not in ids.get(target, {at})): bad.append(f"{f.relative_to(out)}: {to}")
    if bad: sys.exit("broken links:\n  " + "\n  ".join(sorted(set(bad))))


if __name__ == "__main__":
    if "--check" in sys.argv:
        with tempfile.TemporaryDirectory() as t:
            build(Path(t))
            stale = [str(f.relative_to(t)) for f in Path(t).rglob("*") if f.is_file() and (not (o := root / "docs" / f.relative_to(t)).exists() or o.read_bytes() != f.read_bytes())]
        sys.exit("docs/ is behind site/, run site/build.py: " + ", ".join(stale) if stale else 0)
    print(f"{build(root / 'docs')} pages and the home page in docs/")
