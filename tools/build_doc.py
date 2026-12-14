#!/usr/bin/env python3
"""Builds the design document PDF: regenerates UML from code, renders hand-written diagrams,
converts docs/design/DesignDocument.md to HTML and prints it to PDF.

    python tools/build_doc.py [--game ../TurboRacers] [--plantuml plantuml.jar] [--skip-uml]

Requires: Python packages `markdown` and `weasyprint`; Java + Graphviz for PlantUML; libclang (pip
`libclang`) for UML extraction.
"""
import argparse, glob, os, re, subprocess, sys

import markdown

HERE = os.path.dirname(os.path.abspath(__file__))
ENGINE = os.path.normpath(os.path.join(HERE, ".."))
DOCS = os.path.join(ENGINE, "docs")

CSS = """
@page { size: A4; margin: 18mm 16mm 18mm 16mm;
        @bottom-center { content: counter(page); font-size: 9pt; color: #777; } }
@page landscape { size: A4 landscape; margin: 10mm; }
@page cover { margin: 0; @bottom-center { content: none; } }
html { font-family: "DejaVu Sans", "Helvetica", sans-serif; font-size: 10pt; line-height: 1.42; color: #1d1d1f; }
h1 { font-size: 19pt; color: #1b3a5c; border-bottom: 2px solid #1b3a5c; padding-bottom: 3px; margin-top: 0; page-break-before: always; }
h2 { font-size: 13.5pt; color: #1b3a5c; margin-top: 16px; page-break-after: avoid; }
h3 { font-size: 11pt; color: #2e6da4; margin-top: 12px; page-break-after: avoid; }
p, li { text-align: justify; }
code { font-family: "DejaVu Sans Mono", monospace; font-size: 8.6pt; background: #f2f4f7; padding: 0 2px; border-radius: 2px; }
pre { background: #f2f4f7; padding: 8px; font-size: 8.4pt; border-radius: 3px; white-space: pre-wrap; }
pre code { background: none; }
table { border-collapse: collapse; width: 100%; margin: 6px 0 12px 0; font-size: 8.4pt; page-break-inside: auto; }
th { background: #1b3a5c; color: white; text-align: left; padding: 4px 5px; }
td { border-bottom: 1px solid #d9dee5; padding: 3px 5px; vertical-align: top; }
tr { page-break-inside: avoid; }
tr:nth-child(even) td { background: #f7f9fb; }
img { max-width: 100%; }
img.full { display: block; margin: 6px auto; max-height: 215mm; }
img.small { display: block; margin: 6px auto; max-height: 120mm; }
img.tall { display: block; margin: 0 auto; max-height: 238mm; max-width: 100%; }
div.landscape { page: landscape; page-break-before: always; page-break-after: always; text-align: center; }
div.landscape img { max-width: 277mm; max-height: 168mm; }
div.landscape h1 + h2 + img { max-height: 148mm; }
div.landscape h2 { text-align: left; margin-top: 0; }
div.landscape h1 { text-align: left; page-break-before: avoid; }
nav.toc li { line-height: 1.25; }
div.landscape p.caption { font-size: 9pt; color: #555; margin: 2px 0 0 0; text-align: center; }
.author { border: 1.5px dashed #c07a00; background: #fff8ec; padding: 8px 10px; margin: 8px 0; font-size: 9.2pt; border-radius: 4px; }
.titlepage { page: cover; height: 297mm; display: flex; flex-direction: column; justify-content: center;
             padding: 0 25mm; background: linear-gradient(160deg, #1b3a5c 0%, #2e6da4 100%); color: white; }
.titlepage h1 { color: white; border: none; font-size: 40pt; page-break-before: avoid; margin-bottom: 4px; }
.titlepage h2 { color: #d8e6f5; font-size: 16pt; font-weight: normal; margin-top: 0; }
.titlepage p { color: white; font-size: 12pt; text-align: left; }
.titlepage strong { color: #ffd27a; }
nav.toc { page-break-after: always; }
nav.toc h1 { page-break-before: avoid; }
nav.toc ul { list-style: none; padding-left: 12px; margin: 2px 0; }
nav.toc > ul { padding-left: 0; }
nav.toc a { color: #1d1d1f; text-decoration: none; }
nav.toc a::after { content: leader('.') target-counter(attr(href), page); color: #777; }
nav.toc > ul > li { font-weight: bold; margin-top: 5px; }
nav.toc > ul > li li { font-weight: normal; }
"""

def run_uml(game, plantuml):
    cmd = [sys.executable, os.path.join(HERE, "uml", "uml_gen.py"), "--plantuml", plantuml]
    if game:
        cmd += ["--game", game]
    subprocess.run(cmd, check=True)
    diagrams = sorted(glob.glob(os.path.join(DOCS, "diagrams", "*.puml")))
    for fmt in ("png", "svg"):
        subprocess.run(["java", "-DPLANTUML_LIMIT_SIZE=16384", "-jar", plantuml, f"-t{fmt}", "-o", os.path.join(DOCS, "diagrams")] + diagrams,
                       check=False, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

def build_pdf(md_path, pdf_path):
    import weasyprint
    text = open(md_path, encoding="utf-8").read()
    text = re.sub(r"\A---\n.*?\n---\n", "", text, flags=re.S)  # YAML front matter
    md = markdown.Markdown(extensions=["tables", "fenced_code", "attr_list", "toc", "md_in_html"],
                           extension_configs={"toc": {"toc_depth": "1-2"}})
    body = md.convert(text)
    # table of contents (built by the toc extension) replaces the placeholder
    toc = md.toc.replace('<div class="toc">', '<nav class="toc"><h1>Contents</h1>').replace("</div>", "</nav>", 1)
    toc = re.sub(r'<li><a href="#macroengine">.*?</a>(\s*<ul>.*?</ul>)?\s*</li>', "", toc, count=1, flags=re.S)
    body = body.replace('<div class="toc-placeholder"></div>', toc)
    # wide diagrams get their own landscape page, with the alt text as caption
    # (the section heading moves onto the landscape page with its diagram)
    body = re.sub(r'((?:<h1[^>]*>.*?</h1>\s*)?<h2[^>]*>.*?</h2>)\s*<p>\s*(<img alt="([^"]*)" class="wide" src="[^"]+"\s*/?>)\s*</p>',
                  r'<div class="landscape">\1\2<p class="caption">\3</p></div>', body)
    html = f"<html><head><meta charset='utf-8'><style>{CSS}</style></head><body>{body}</body></html>"
    with open(pdf_path.replace(".pdf", ".html"), "w", encoding="utf-8") as f:
        f.write(html)
    weasyprint.HTML(string=html, base_url=os.path.dirname(md_path)).write_pdf(pdf_path)
    print("wrote", os.path.relpath(pdf_path))

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game")
    ap.add_argument("--plantuml", default=os.environ.get("PLANTUML_JAR", "plantuml.jar"))
    ap.add_argument("--skip-uml", action="store_true")
    ap.add_argument("--out", default=os.path.join(DOCS, "DesignDocument.pdf"))
    a = ap.parse_args()
    if not a.skip_uml:
        run_uml(a.game, a.plantuml)
    build_pdf(os.path.join(DOCS, "design", "DesignDocument.md"), a.out)

if __name__ == "__main__":
    main()
