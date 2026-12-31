#!/usr/bin/env python3
"""Convert FortScan numbered Markdown files to standalone LaTeX files.

By default this converts files such as 0001.md, 0002.md, ... in sorted
numeric order.  Each output .tex file is a complete LaTeX document that
can be compiled on its own; tex_to_pdf.py later compiles them separately
and merges the resulting PDFs.
"""

import argparse
import pathlib
import subprocess
import sys


def numbered_markdown_files(input_dir, include_all=False):
    files = list(input_dir.glob("*.md"))
    if include_all:
        return sorted(files, key=lambda p: p.name.lower())
    numbered = [p for p in files if p.stem.isdigit()]
    return sorted(numbered, key=lambda p: int(p.stem))


def main():
    default_template = pathlib.Path(__file__).resolve().with_name(
        "pandoc-template.tex")

    parser = argparse.ArgumentParser(
        description="Batch-convert numbered Markdown files to standalone "
                    "LaTeX files using a Pandoc template.")
    parser.add_argument(
        "--input", default=".",
        help="directory containing the Markdown files (default: current "
             "directory)")
    parser.add_argument(
        "--output", default=None,
        help="output directory for .tex files (default: <input>/tex)")
    parser.add_argument(
        "--template", default=str(default_template),
        help="Pandoc LaTeX template (default: tools/pandoc-template.tex)")
    parser.add_argument(
        "--pandoc", default="pandoc",
        help="Pandoc executable (default: pandoc from PATH)")
    parser.add_argument(
        "--all-md", action="store_true",
        help="convert all .md files instead of only numeric names")

    args = parser.parse_args()
    input_dir = pathlib.Path(args.input).resolve()
    if not input_dir.is_dir():
        print("error: input directory not found:", input_dir)
        return 2

    output_dir = (pathlib.Path(args.output).resolve()
                  if args.output else input_dir / "tex")
    template = pathlib.Path(args.template).resolve()
    if not template.is_file():
        print("error: Pandoc template not found:", template)
        return 2

    files = numbered_markdown_files(input_dir, args.all_md)
    if not files:
        print("error: no Markdown files matched")
        if not args.all_md:
            print("       expected numeric names such as 0001.md; "
                  "use --all-md for arbitrary names")
        return 2

    output_dir.mkdir(parents=True, exist_ok=True)
    print("template:", template)
    print("input:   ", input_dir)
    print("output:  ", output_dir)

    for index, md_path in enumerate(files, 1):
        tex_path = output_dir / (md_path.stem + ".tex")
        cmd = [
            args.pandoc,
            "--from=markdown",
            "--to=latex",
            "--standalone",
            "--no-highlight",
            "--template", str(template),
            str(md_path),
            "-o", str(tex_path),
        ]
        print("[{}/{}] {} -> {}".format(
            index, len(files), md_path.name, tex_path.name))
        try:
            result = subprocess.run(
                cmd, capture_output=True, text=True,
                encoding="utf-8", errors="replace")
        except FileNotFoundError:
            print("error: Pandoc executable not found:", args.pandoc)
            return 2
        if result.returncode != 0:
            print("error: Pandoc failed for", md_path.name)
            if result.stderr:
                print(result.stderr.strip())
            return 1

    print("done: {} LaTeX files written to {}".format(
        len(files), output_dir))
    return 0


if __name__ == "__main__":
    sys.exit(main())
