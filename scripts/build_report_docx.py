#!/usr/bin/env python3
"""Build docs/report.docx from docs/report.md.

No external Python packages: the Markdown subset used by the report (headings,
paragraphs, tables, lists, code fences, blockquotes) is converted to HTML, then
LibreOffice turns the HTML into a Word document. Re-run after editing the
Markdown.

Usage:
    python3 scripts/build_report_docx.py
"""

from __future__ import annotations

import html
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SOURCE = ROOT / "docs" / "report.md"
TARGET = ROOT / "docs" / "report.docx"

HEADING = re.compile(r"^(#{1,4})\s+(.*)$")
BULLET = re.compile(r"^[-*]\s+(.*)$")
NUMBERED = re.compile(r"^\d+\.\s+(.*)$")
TABLE_SEP = re.compile(r"^\s*\|?[\s:-]+\|[\s:|-]*$")
IMAGE = re.compile(r"^!\[([^\]]*)\]\(([^)]+)\)$")


def inline(text: str) -> str:
    text = html.escape(text, quote=False)
    text = re.sub(r"`([^`]+)`", r"<code>\1</code>", text)
    text = re.sub(r"\*\*([^*]+)\*\*", r"<strong>\1</strong>", text)
    text = re.sub(r"(?<!\*)\*([^*]+)\*(?!\*)", r"<em>\1</em>", text)
    text = re.sub(r"\[([^\]]+)\]\(([^)]+)\)", r'<a href="\2">\1</a>', text)
    return text


def split_row(line: str) -> list[str]:
    row = line.strip()
    if row.startswith("|"):
        row = row[1:]
    if row.endswith("|"):
        row = row[:-1]
    return [cell.strip() for cell in row.split("|")]


def convert(markdown: str) -> str:
    lines = markdown.splitlines()
    out: list[str] = []
    index = 0
    paragraph: list[str] = []

    def flush_paragraph() -> None:
        if paragraph:
            out.append(f"<p>{inline(' '.join(paragraph))}</p>")
            paragraph.clear()

    while index < len(lines):
        line = lines[index]
        stripped = line.strip()

        if stripped.startswith("```"):
            flush_paragraph()
            index += 1
            code: list[str] = []
            while index < len(lines) and not lines[index].strip().startswith("```"):
                code.append(lines[index])
                index += 1
            out.append("<pre><code>" + html.escape("\n".join(code)) + "</code></pre>")
            index += 1
            continue

        if not stripped:
            flush_paragraph()
            index += 1
            continue

        heading = HEADING.match(stripped)
        if heading:
            flush_paragraph()
            level = len(heading.group(1))
            out.append(f"<h{level}>{inline(heading.group(2))}</h{level}>")
            index += 1
            continue

        if stripped == "---":
            flush_paragraph()
            out.append("<hr>")
            index += 1
            continue

        image = IMAGE.match(stripped)
        if image:
            flush_paragraph()
            alt, src = image.group(1), image.group(2)
            target = Path(src) if Path(src).is_absolute() else (ROOT / "docs" / src).resolve()
            if not target.exists():
                raise FileNotFoundError(target)
            out.append(
                f'<div class="figure"><img src="{target.as_uri()}" width="635" '
                f'style="width:16.8cm" alt="{html.escape(alt, quote=True)}">'
                f'<p class="caption">{inline(alt)}</p></div>'
            )
            index += 1
            continue

        if stripped.startswith("|") and index + 1 < len(lines) and TABLE_SEP.match(lines[index + 1]):
            flush_paragraph()
            header = split_row(lines[index])
            index += 2
            rows: list[list[str]] = []
            while index < len(lines) and lines[index].strip().startswith("|"):
                rows.append(split_row(lines[index]))
                index += 1
            out.append('<table width="100%" cellspacing="0" style="width:100%">')
            widths = None
            if header[:1] == ["Metric"]:
                widths = [20, 38, 42]
            elif header[:1] == ["Test"]:
                widths = [62, 38]
            elif header[:1] == ["Member"]:
                widths = [28, 32, 40]
            if widths:
                out.append("<colgroup>" + "".join(f'<col style="width:{w}%">' for w in widths) + "</colgroup>")
            out.append("<thead><tr>" + "".join(f"<th>{inline(cell)}</th>" for cell in header) + "</tr></thead>")
            out.append("<tbody>")
            for row in rows:
                out.append("<tr>" + "".join(f"<td>{inline(cell)}</td>" for cell in row) + "</tr>")
            out.append("</tbody></table>")
            continue

        if BULLET.match(stripped):
            flush_paragraph()
            items: list[str] = []
            while index < len(lines):
                match = BULLET.match(lines[index].strip())
                if not match:
                    break
                text = match.group(1)
                index += 1
                # Continuation lines are indented; join them into the same item.
                while index < len(lines) and lines[index].strip() and lines[index][:1] in (" ", "\t"):
                    text += " " + lines[index].strip()
                    index += 1
                items.append(text)
            out.append("<ul>" + "".join(f"<li>{inline(item)}</li>" for item in items) + "</ul>")
            continue

        if NUMBERED.match(stripped):
            flush_paragraph()
            items = []
            while index < len(lines):
                match = NUMBERED.match(lines[index].strip())
                if not match:
                    break
                text = match.group(1)
                index += 1
                while index < len(lines) and lines[index].strip() and lines[index][:1] in (" ", "\t"):
                    text += " " + lines[index].strip()
                    index += 1
                items.append(text)
            out.append("<ol>" + "".join(f"<li>{inline(item)}</li>" for item in items) + "</ol>")
            continue

        if stripped.startswith(">"):
            flush_paragraph()
            quotes: list[str] = []
            while index < len(lines) and lines[index].strip().startswith(">"):
                quotes.append(lines[index].strip()[1:].strip())
                index += 1
            out.append("<blockquote>" + inline(" ".join(quotes)) + "</blockquote>")
            continue

        paragraph.append(stripped)
        index += 1

    flush_paragraph()
    return "\n".join(out)


CSS = """
@page { size: A4; margin: 20mm 18mm 18mm 18mm; }
body { font-family: Sarabun; font-size: 11pt;
       line-height: 1.38; color: #1a1a1a; }
h1 { font-size: 21pt; color: #0f4c46; margin: 0 0 4pt 0; line-height: 1.15; }
h2 { font-size: 14pt; color: #0f4c46; margin: 14pt 0 4pt 0;
     border-bottom: 1.2pt solid #b9d8d2; padding-bottom: 2pt; }
h3 { font-size: 11.5pt; color: #1c3b37; margin: 10pt 0 3pt 0; }
h1, h2, h3 { font-family: Sarabun; }
p { margin: 0 0 6pt 0; text-align: left; }
code { font-family: Consolas; font-size: 9pt;
       background: #f1f5f4; padding: 0 1pt; }
pre { font-family: Consolas; font-size: 8.5pt;
      background: #f4f7f6; border: 0.8pt solid #d7e3e0; padding: 6pt 8pt;
      margin: 4pt 0 8pt 0; white-space: pre-wrap; }
pre code { background: none; font-size: 8.5pt; }
table { border-collapse: collapse; width: 100%; max-width: 100%; margin: 4pt 0 9pt 0;
        font-size: 9pt; table-layout: fixed; page-break-inside: avoid; }
th, td { border: 0.7pt solid #b9c9c6; padding: 3.5pt 5pt; text-align: left;
         vertical-align: top; overflow-wrap: break-word; }
th { background: #e8f1ef; font-weight: bold; }
tr { page-break-inside: avoid; }
ul, ol { margin: 2pt 0 7pt 16pt; padding: 0; }
li { margin: 0 0 2pt 0; }
blockquote { margin: 4pt 0 8pt 0; padding: 4pt 8pt; background: #f5f8f7;
             border-left: 2pt solid #9ec9c2; color: #33413f; }
.figure { text-align: center; margin: 6pt 0 10pt 0; page-break-inside: avoid; }
.figure img { width: 16.8cm; }
.caption { font-size: 8.5pt; color: #4b5b58; text-align: center; margin: 3pt 0 0 0; }
hr { border: none; border-top: 0.7pt solid #cfddda; margin: 10pt 0; }
a { color: #0f766e; text-decoration: none; }
"""


def png_size(path: Path) -> tuple[int, int]:
    with path.open("rb") as handle:
        header = handle.read(33)
    if header[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError(f"{path} is not a PNG")
    return struct.unpack(">II", header[16:24])


def pin_image_size(docx: Path, width_cm: float = 16.8) -> None:
    """Set the embedded picture extent in EMU.

    LibreOffice's HTML import ignores the CSS width for images and places them
    at their intrinsic pixel size, which overflows the page. Rewriting the
    drawing extent is deterministic: Word and LibreOffice both honour it.
    """
    image = ROOT / "docs" / "architecture.png"
    width_px, height_px = png_size(image)
    width_emu = int(width_cm / 2.54 * 914400)
    height_emu = int(width_emu * height_px / width_px)

    temp = docx.with_suffix(".tmp.docx")
    with zipfile.ZipFile(docx, "r") as source, zipfile.ZipFile(temp, "w", zipfile.ZIP_DEFLATED) as target:
        for item in source.infolist():
            data = source.read(item.filename)
            if item.filename == "word/document.xml":
                text = data.decode("utf-8")
                text = re.sub(r'(<wp:extent )cx="\d+" cy="\d+"',
                              rf'\1cx="{width_emu}" cy="{height_emu}"', text)
                text = re.sub(r'(<a:ext )cx="\d+" cy="\d+"',
                              rf'\1cx="{width_emu}" cy="{height_emu}"', text)
                data = text.encode("utf-8")
            target.writestr(item, data)
    temp.replace(docx)


def embed_image(docx: Path, image: Path) -> None:
    """Replace LibreOffice's external image link with an embedded media file."""
    temp = docx.with_suffix(".embed.docx")
    with zipfile.ZipFile(docx, "r") as source:
        rels = source.read("word/_rels/document.xml.rels").decode("utf-8")
        match = re.search(r'<Relationship\b[^>]*Type="[^"]*/image"[^>]*/>', rels)
        if not match:
            return
        rid = re.search(r'Id="([^"]+)"', match.group(0)).group(1)
    with zipfile.ZipFile(docx, "r") as source, zipfile.ZipFile(temp, "w", zipfile.ZIP_DEFLATED) as target:
        for item in source.infolist():
            data = source.read(item.filename)
            if item.filename == "word/_rels/document.xml.rels":
                text = data.decode("utf-8")
                replacement = (
                    f'<Relationship Id="{rid}" '
                    'Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/image" '
                    'Target="media/image1.png"/>'
                )
                text = re.sub(r'<Relationship\b[^>]*Type="[^"]*/image"[^>]*/>', replacement, text, count=1)
                data = text.encode("utf-8")
            elif item.filename == "word/document.xml":
                text = data.decode("utf-8").replace(f'r:link="{rid}"', f'r:embed="{rid}"')
                data = text.encode("utf-8")
            elif item.filename == "[Content_Types].xml":
                text = data.decode("utf-8")
                if 'Extension="png"' not in text:
                    text = text.replace("</Types>", '<Default Extension="png" ContentType="image/png"/></Types>')
                data = text.encode("utf-8")
            target.writestr(item, data)
        target.writestr("word/media/image1.png", image.read_bytes())
    temp.replace(docx)


def main() -> int:
    if not SOURCE.exists():
        print(f"missing {SOURCE}", file=sys.stderr)
        return 1
    body = convert(SOURCE.read_text(encoding="utf-8"))
    document = (
        "<!doctype html><html><head><meta charset=\"utf-8\">"
        f"<style>{CSS}</style></head><body>{body}</body></html>"
    )
    with tempfile.TemporaryDirectory() as temp:
        html_path = Path(temp) / "report.html"
        html_path.write_text(document, encoding="utf-8")
        result = subprocess.run(
            ["soffice",
             "-env:UserInstallation=file:///tmp/smart-parcel-lo-profile",
             "--headless", "--convert-to",
             "docx:MS Word 2007 XML", "--outdir", temp, str(html_path)],
            capture_output=True, text=True,
        )
        built = Path(temp) / "report.docx"
        if result.returncode != 0 or not built.exists():
            print(result.stdout, result.stderr, file=sys.stderr)
            return 1
        shutil.copyfile(built, TARGET)
    pin_image_size(TARGET)
    embed_image(TARGET, ROOT / "docs" / "architecture.png")
    print(f"wrote {TARGET} ({TARGET.stat().st_size} bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
