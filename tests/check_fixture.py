"""Small regression check for FortScan.

Usage:
    python check_fixture.py path\\to\\forscan.exe

The tool itself has no Python dependency. This script is for developers.
"""

import json
import pathlib
import shutil
import subprocess
import sys
import tempfile


def main() -> int:
    if len(sys.argv) != 2:
        print("usage: python check_fixture.py <path-to-forscan>")
        return 2
    exe = pathlib.Path(sys.argv[1]).resolve()
    here = pathlib.Path(__file__).resolve().parent
    fixture = here / "fixture"
    if not exe.is_file():
        print("scanner not found:", exe)
        return 2
    out = pathlib.Path(tempfile.mkdtemp(prefix="forscan_test_"))
    try:
        cmd = [
            str(exe),
            "--input", str(fixture),
            "--entry", "main.f90",
            "--output", str(out),
            "-I", str(fixture / "include"),
        ]
        p = subprocess.run(cmd, cwd=str(fixture), capture_output=True, text=True)
        print(p.stdout)
        if "[1/2] Scan" not in p.stderr or "[2/2] Markdown" not in p.stderr:
            print(p.stderr)
            print("progress stage markers were not emitted")
            return 1
        if p.returncode != 0:
            print(p.stderr)
            print("scanner return code:", p.returncode)
            return 1
        model = json.loads((out / "project_model.json").read_text(encoding="utf-8"))
        expected = {
            "modules": 3,
            "types": 1,
            "procedures": 8,
            "reachable_procedures": 8,
            "variables": 9,
        }
        for key, value in expected.items():
            got = model["counts"].get(key)
            if got != value:
                print("count mismatch:", key, "expected", value, "got", got)
                return 1
        names = {p["name"]: p for p in model["procedures"]}
        if not names["initialize_solver"]["generic"]:
            print("generic interface was not parsed")
            return 1
        if not names["initialize_solver"]["reachable"]:
            print("generic interface should be reachable")
            return 1
        if not names["run_solver"]["reachable"]:
            print("run_solver should be reachable")
            return 1
        if not names["compute_dt"]["reachable"]:
            print("compute_dt should be reachable")
            return 1
        persistent = {
            v["name"] for v in model["variables"]
            if (v["scope"] == "module" or v["save"]) and not v["parameter"]
        }
        for required in ("t", "nstep", "state", "restart_count"):
            if required not in persistent:
                print("missing persistent variable:", required)
                return 1
        if "zero" in persistent:
            print("PARAMETER constant must not be a checkpoint candidate")
            return 1
        index_path = out / "project_interfaces_and_variables.md"
        index_text = index_path.read_text(encoding="utf-8")
        chapters = [
            "Contents",
            "1. Scan summary",
            "2. Reachable call chain",
            "3. Modules and module interfaces",
            "4. Derived types",
            "5. Procedure interfaces",
            "6. Variable index",
            "7. Checkpoint-oriented state inventory",
            "8. Diagnostics and unresolved references",
            "Appendix A. Method and limitations",
        ]
        for title in chapters:
            chapter_path = out / (title + ".md")
            if not chapter_path.is_file():
                print("chapter Markdown missing:", chapter_path.name)
                return 1
            chapter_text = chapter_path.read_text(encoding="utf-8")
            if not chapter_text.lstrip("\ufeff").startswith("## " + title):
                print("chapter heading mismatch:", title)
                return 1
            if ("- [{}](<{}.md>)".format(title, title)) not in index_text:
                print("index link missing:", title)
                return 1
        chapter_texts = "\n".join(
            (out / (title + ".md")).read_text(encoding="utf-8")
            for title in chapters
        )
        for marker in ("Generic interface", "base_dt"):
            if marker not in chapter_texts:
                print("report marker missing:", marker)
                return 1
        md_files = {p.name for p in out.glob("*.md")}
        if len(md_files) != len(chapters) + 1:
            print("unexpected Markdown file count:", sorted(md_files))
            return 1
        if (out / "project_interfaces_and_variables.md.tmp").exists():
            print("temporary Markdown was not removed")
            return 1
        print("RESULT: PASS")
        return 0
    finally:
        shutil.rmtree(out, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
