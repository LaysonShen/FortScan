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


def check_markdown_output(out: pathlib.Path, limit: int) -> bool:
    files = sorted(out.glob("*.md"))
    if not files:
        print("no numbered Markdown files were generated")
        return False
    for number, path in enumerate(files, 1):
        expected = "{:04d}.md".format(number)
        if path.name != expected:
            print("unexpected Markdown file name:", path.name,
                  "expected:", expected)
            return False
        lines = path.read_text(encoding="utf-8-sig").splitlines()
        if len(lines) > limit:
            print("Markdown line limit exceeded:", path.name, len(lines))
            return False
        fence_count = sum(
            1 for line in lines if line.lstrip().startswith("```")
        )
        if fence_count % 2:
            print("unbalanced code fences:", path.name)
            return False
        nonblank = [line for line in lines if line.strip()]
        if nonblank and nonblank[-1].startswith("#"):
            print("orphaned trailing heading:", path.name,
                  nonblank[-1])
            return False
    if (out / "project_interfaces_and_variables.md.tmp").exists():
        print("temporary Markdown was not removed")
        return False
    return True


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
        if not check_markdown_output(out, 10000):
            return 1
        default_files = sorted(out.glob("*.md"))
        if len(default_files) < 10:
            print("expected at least one Markdown file per chapter")
            return 1
        chapter_texts = "\n".join(
            path.read_text(encoding="utf-8-sig")
            for path in default_files
        )
        for marker in ("Generic interface", "base_dt"):
            if marker not in chapter_texts:
                print("report marker missing:", marker)
                return 1

        small_out = out / "limit200"
        small_cmd = cmd[:]
        small_cmd[small_cmd.index("--output") + 1] = str(small_out)
        small_cmd += ["--max-md-lines", "200"]
        small = subprocess.run(small_cmd, cwd=str(fixture),
                               capture_output=True, text=True)
        if small.returncode != 0:
            print(small.stderr)
            print("small-limit scanner return code:", small.returncode)
            return 1
        if not check_markdown_output(small_out, 200):
            return 1
        if len(list(small_out.glob("*.md"))) <= len(default_files):
            print("smaller line limit did not split Markdown further")
            return 1
        print("RESULT: PASS")
        return 0
    finally:
        shutil.rmtree(out, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
