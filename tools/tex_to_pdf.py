#!/usr/bin/env python3
"""Compile numbered standalone .tex files separately and merge the PDFs.

The script deliberately does not build one giant TeX document.  Each .tex
file is compiled by itself to reduce LaTeX memory use, then the resulting
PDFs are merged in order with LaTeX's pdfpages package.  Landscape pages
are detected from markers written to each piece's log, so no Python PDF
library is needed.
"""

import argparse
import pathlib
import re
import shutil
import subprocess
import sys


RESERVED_TEX_NAMES = {
    "main.tex", "combined.tex", "merge.tex", "pandoc-template.tex",
}


def numbered_tex_files(input_dir, include_all=False):
    files = list(input_dir.glob("*.tex"))
    if include_all:
        return sorted(
            (p for p in files if p.name.lower() not in RESERVED_TEX_NAMES),
            key=lambda p: p.name.lower())
    numbered = [p for p in files if p.stem.isdigit()]
    return sorted(numbered, key=lambda p: int(p.stem))


def resolve_engine(requested):
    if requested != "auto":
        path = shutil.which(requested)
        return (path, requested) if path else (None, requested)
    for candidate in ("xelatex", "lualatex", "pdflatex"):
        path = shutil.which(candidate)
        if path:
            return path, candidate
    return None, None


def run_tex(engine_path, args, cwd):
    cmd = [engine_path] + args
    return subprocess.run(
        cmd, cwd=str(cwd), capture_output=True, text=True,
        encoding="utf-8", errors="replace")


def print_failure(title, result, limit=40):
    print(title)
    output = (result.stdout or "") + "\n" + (result.stderr or "")
    lines = output.strip().splitlines()
    if len(lines) > limit:
        lines = lines[-limit:]
    if lines:
        print("\n".join(lines))


def inject_page_start(tex_text, start_page):
    marker = "\\begin{document}"
    pos = tex_text.find(marker)
    if pos < 0:
        return None
    insert_at = pos + len(marker)
    line = "\n\\setcounter{page}{%d}\n" % start_page
    return tex_text[:insert_at] + line + tex_text[insert_at:]


def page_count_from_log(log_path):
    try:
        log = log_path.read_text(encoding="utf-8", errors="replace")
    except OSError:
        return None
    match = re.search(r"Output written on .*?\((\d+) pages?", log,
                      re.DOTALL)
    return int(match.group(1)) if match else None


def landscape_pages_from_log(log_path, start_page, page_count):
    try:
        log = log_path.read_text(encoding="utf-8", errors="replace")
    except OSError:
        return set()
    begins = [int(v) for v in re.findall(
        r"FORSCAN-LS-BEGIN:(\d+)", log)]
    ends = [int(v) for v in re.findall(
        r"FORSCAN-LS-END:(\d+)", log)]
    pages = set()
    for begin, end in zip(begins, ends):
        for global_page in range(begin, end):
            local_page = global_page - start_page + 1
            if 1 <= local_page <= page_count:
                pages.add(local_page)
    return pages


def merge_pdfs(engine_path, build_dir, pieces, output_pdf):
    merge_tex = build_dir / "merge.tex"
    wrapper = [
        "\\documentclass[a4paper]{article}\n",
        "\\usepackage{pdfpages}\n",
        "\\pagestyle{empty}\n",
        "\\begin{document}\n",
    ]
    for pdf_path, _start_page, page_count, landscape_pages in pieces:
        page = 1
        while page <= page_count:
            is_landscape = page in landscape_pages
            run_end = page
            while ((run_end + 1 <= page_count and
                    ((run_end + 1) in landscape_pages) == is_landscape)):
                run_end += 1
            page_range = (str(page) if run_end == page
                          else "{}-{}".format(page, run_end))
            options = ["pages=" + page_range, "noautoscale"]
            if is_landscape:
                options.append("landscape=true")
            wrapper.append("\\includepdf[{}]{{{}}}\n".format(
                ",".join(options), pdf_path.name))
            page = run_end + 1
    wrapper.append("\\end{document}\n")
    merge_tex.write_text("".join(wrapper), encoding="utf-8")

    merged_pdf = build_dir / "merge.pdf"
    if merged_pdf.exists():
        merged_pdf.unlink()
    result = run_tex(
        engine_path,
        [
            "-interaction=nonstopmode",
            "-halt-on-error",
            "-file-line-error",
            "merge.tex",
        ],
        build_dir)
    if result.returncode != 0 or not merged_pdf.is_file():
        print_failure("error: PDF merge failed", result)
        return False
    if merged_pdf.resolve() != output_pdf.resolve():
        shutil.copyfile(str(merged_pdf), str(output_pdf))
    return True


def main():
    parser = argparse.ArgumentParser(
        description="Compile numbered standalone TeX files separately and "
                    "merge the PDFs into one complete document.")
    parser.add_argument(
        "--input", default=".",
        help="directory containing numbered .tex files (default: current "
             "directory)")
    parser.add_argument(
        "--output", default=None,
        help="final PDF path (default: <input>/combined.pdf)")
    parser.add_argument(
        "--build-dir", default=None,
        help="directory for per-file PDFs and aux files "
             "(default: <input>/_tex_build)")
    parser.add_argument(
        "--engine", default="auto",
        help="LaTeX engine: auto, xelatex, lualatex, or pdflatex "
             "(default: auto)")
    parser.add_argument(
        "--all-tex", action="store_true",
        help="compile all .tex files instead of only numeric names")

    args = parser.parse_args()
    input_dir = pathlib.Path(args.input).resolve()
    if not input_dir.is_dir():
        print("error: input directory not found:", input_dir)
        return 2

    tex_files = numbered_tex_files(input_dir, args.all_tex)
    if not tex_files:
        print("error: no TeX files matched")
        if not args.all_tex:
            print("       expected numeric names such as 0001.tex; "
                  "use --all-tex for arbitrary names")
        return 2

    engine_path, engine_name = resolve_engine(args.engine)
    if not engine_path:
        if args.engine == "auto":
            print("error: no xelatex, lualatex, or pdflatex found in PATH")
        else:
            print("error: LaTeX engine not found:", args.engine)
        return 2

    build_dir = (pathlib.Path(args.build_dir).resolve()
                 if args.build_dir else input_dir / "_tex_build")
    build_dir.mkdir(parents=True, exist_ok=True)
    output_pdf = (pathlib.Path(args.output).resolve()
                  if args.output else input_dir / "combined.pdf")
    output_pdf.parent.mkdir(parents=True, exist_ok=True)

    print("engine: ", engine_name)
    print("input:  ", input_dir)
    print("build:  ", build_dir)

    pieces = []
    next_page = 1
    for index, tex_file in enumerate(tex_files, 1):
        start_page = next_page
        expected_pdf = build_dir / (tex_file.stem + ".pdf")
        if expected_pdf.exists():
            expected_pdf.unlink()
        try:
            source_text = tex_file.read_text(encoding="utf-8")
        except OSError as exc:
            print("error: cannot read {}: {}".format(tex_file.name, exc))
            return 1
        injected = inject_page_start(source_text, next_page)
        if injected is None:
            print("error: \\begin{{document}} not found in",
                  tex_file.name)
            return 1
        compile_tex = build_dir / tex_file.name
        compile_tex.write_text(injected, encoding="utf-8")
        print("[{}/{}] compiling {}".format(
            index, len(tex_files), tex_file.name))
        result = run_tex(
            engine_path,
            [
                "-interaction=nonstopmode",
                "-halt-on-error",
                "-file-line-error",
                "-output-directory", str(build_dir),
                compile_tex.name,
            ],
            build_dir)
        if result.returncode != 0 or not expected_pdf.is_file():
            print_failure(
                "error: LaTeX failed for " + tex_file.name, result)
            print("       build directory was kept:", build_dir)
            return 1
        page_count = page_count_from_log(
            build_dir / (tex_file.stem + ".log"))
        if not page_count:
            print("error: cannot determine page count for", tex_file.name)
            print("       build directory was kept:", build_dir)
            return 1
        next_page += page_count
        landscape_pages = landscape_pages_from_log(
            build_dir / (tex_file.stem + ".log"),
            start_page, page_count)
        pieces.append(
            (expected_pdf, start_page, page_count, landscape_pages))

    print("merging {} PDFs".format(len(pieces)))
    if not merge_pdfs(engine_path, build_dir, pieces, output_pdf):
        print("       build directory was kept:", build_dir)
        return 1
    print("done: {}".format(output_pdf))
    print("build files kept in: {}".format(build_dir))
    return 0


if __name__ == "__main__":
    sys.exit(main())
