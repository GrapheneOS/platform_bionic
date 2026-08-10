#!/usr/bin/env python3

import argparse
import difflib
import logging
import os
from pathlib import Path
import re
import shlex
import sys
from typing import Optional, Sequence

copyrights = set()


def is_interesting(path_str: str) -> bool:
    path = Path(path_str.lower())
    uninteresting_extensions = (
        ".bp",
        ".map",
        ".md",
        ".mk",
        ".py",
        ".pyc",
        ".so",
        ".swp",
        ".txt",
        ".xml",
        ".zip",
    )
    if path.suffix in uninteresting_extensions:
        return False
    if path.name in {"notice", "readme", "pylintrc"}:
        return False
    # Backup files for some editors.
    if path.match("*~"):
        return False
    return True


def is_copyright_end(line: str, first_line_was_hash: bool) -> bool:
    endings = [
        " $FreeBSD: ",
        "$Citrus$",
        "$FreeBSD$",
        "*/",
        "From: @(#)",
        # OpenBSD likes to say where stuff originally came from:
        "Original version ID:",
        "\t$Citrus: ",
        "\t$NetBSD: ",
        "\t$OpenBSD: ",
        "\t@(#)",
        "\tcitrus Id: ",
        "\tfrom: @(#)",
        "from OpenBSD:",
    ]
    if first_line_was_hash and not line:
        return True

    for ending in endings:
        if ending in line:
            return True

    return False


def extract_copyright_at(lines: Sequence[str], i: int) -> int:
    first_line_was_hash = lines[i].startswith("#")

    # Do we need to back up to find the start of the copyright header?
    start = i
    if not first_line_was_hash:
        while start > 0:
            if "/*" in lines[start - 1]:
                break
            start -= 1

    # Read comment lines until we hit something that terminates a
    # copyright header.
    while i < len(lines):
        if is_copyright_end(lines[i], first_line_was_hash):
            break
        i += 1

    end = i

    # Trim trailing cruft.
    while end > 0:
        line = lines[end - 1]
        if line not in {
                " *", " * ===================================================="
        }:
            break
        end -= 1

    # Remove C/assembler comment formatting, pulling out just the text.
    clean_lines = []
    for line in lines[start:end]:
        line = line.replace("\t", "    ")
        line = line.replace("/* ", "")
        line = re.sub(r"^ \* ", "", line)
        line = line.replace("** ", "")
        line = line.replace("# ", "")
        if line.startswith("++Copyright++"):
            continue
        line = line.replace("--Copyright--", "")
        line = line.rstrip()
        # These come last and take care of "blank" comment lines.
        if line in {"#", " *", "**", "-"}:
            line = ""
        clean_lines.append(line)

    # Trim blank lines from head and tail.
    while clean_lines[0] == "":
        clean_lines = clean_lines[1:]
    while clean_lines[len(clean_lines) - 1] == "":
        clean_lines = clean_lines[0:(len(clean_lines) - 1)]

    copyrights.add("\n".join(clean_lines))

    return i


def do_file(path: str) -> None:
    content = Path(path).read_text(encoding="utf-8")
    lines = content.split("\n")

    if len(lines) <= 4:
        logging.debug("ignoring short file %s", path)
        return

    if not "Copyright" in content:
        if "public domain" in content.lower():
            logging.debug("ignoring public domain file %s", path)
            return
        logging.warning('no copyright notice found in "%s" (%d lines)', path, len(lines))
        return

    # Skip over our own files if they're SPDX licensed.
    # Because we use the // comment style, without this we'd copy the whole source file!
    if re.compile(r'^// Copyright \(C\) 2\d\d\d The Android Open Source Project\n' + \
                   '// SPDX-License-Identifier: ').match(content):
        return

    # Manually iterate because extract_copyright_at tells us how many lines to
    # skip.
    i = 0
    while i < len(lines):
        if "Copyright" in lines[i] and not "@(#) Copyright" in lines[i]:
            i = extract_copyright_at(lines, i)
        else:
            i += 1


def do_dir(arg):
    for directory, sub_directories, filenames in os.walk(arg):
        if ".git" in sub_directories:
            sub_directories.remove(".git")
        sub_directories = sorted(sub_directories)

        for filename in sorted(filenames):
            path = os.path.join(directory, filename)
            if is_interesting(path):
                do_file(path)


def find_bionic_dir(target_dir: Path) -> Optional[Path]:
    if target_dir.name == "bionic":
        return target_dir
    for parent in target_dir.parents:
        if parent.name == "bionic":
            return parent
    return None


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description="Generate, update, or check Bionic NOTICE files.")
    parser.add_argument(
        "--check",
        action="store_true",
        help="Check NOTICE file for diffs instead of updating.",
    )
    parser.add_argument(
        "--verbose",
        action="store_true",
        help="Enable debug log output.",
    )
    parser.add_argument(
        "notice_file",
        type=Path,
        help="Path to the NOTICE file to generate or check.",
    )
    args = parser.parse_args()

    if args.notice_file.name != "NOTICE":
        parser.error(f"target must be a NOTICE file, got '{args.notice_file}'")

    # Resolve this now, since we do `relative_to` checks later, and those are
    # textual.
    args.notice_file = args.notice_file.resolve()
    target_dir = args.notice_file.parent
    if not target_dir.is_dir():
        parser.error(f"directory '{target_dir}' does not exist or is not a directory")

    bionic_dir = find_bionic_dir(target_dir)
    if not bionic_dir:
        parser.error(f"{target_dir} is not in bionic/")
    # It's admittedly a bit hacky to pretend this is a flag, but probably
    # less so than `find_bionic_dir`ing here for validation, and again later to
    # actually use the value?
    args.bionic_dir = bionic_dir
    return args


def check_notice_is_okay(notice_file: Path, generated_text: str) -> bool:
    try:
        existing_text = notice_file.read_text(encoding="utf-8")
    except FileNotFoundError:
        logging.warning("File at %s does not exist", notice_file)
        return False

    if existing_text.strip() == generated_text.strip():
        print(f"NOTICE file at {notice_file} is up-to-date.")
        return True

    diff_str = "".join(
        difflib.unified_diff(
            existing_text.splitlines(keepends=True),
            generated_text.splitlines(keepends=True),
            fromfile=f"a/{notice_file}",
            tofile=f"b/{notice_file}",
        )
    )
    logging.error("NOTICE file out of date: %s\n%s", notice_file, diff_str)

    return False


def main() -> None:
    args = parse_args()

    # `args.check` is intended for use in builds, so ignore warnings to keep spam down.
    if args.verbose:
        log_level = logging.DEBUG
    elif args.check:
        log_level = logging.ERROR
    else:
        log_level = logging.WARNING

    logging.basicConfig(level=log_level, format="%(levelname)s: %(message)s")

    notice_file: Path = args.notice_file
    target_dir = notice_file.parent
    do_dir(target_dir)

    output_lines = []
    for notice in sorted(copyrights):
        output_lines += (
            notice,
            "",
            "-" * 67,
            "",
        )

    generated_text = "\n".join(output_lines)

    if not args.check:
        notice_file.write_text(generated_text, encoding="utf-8")
        return

    if check_notice_is_okay(notice_file, generated_text):
        return

    bionic_dir: Path = args.bionic_dir
    android_root = bionic_dir.parent

    script_path = (bionic_dir / "libc" / "tools" / "generate_notice.py").relative_to(android_root)
    notice_path = notice_file.relative_to(android_root)

    regen_cmd = shlex.join(("python3", str(script_path), str(notice_path)))
    # Include a _literal_ `cd ANDROID_BUILD_TOP` here, since it's likely that
    # the user is seeing this notice either from an `envsetup`'ed shell or
    # treehugger error. Variable expansion is portable.
    cmd_str = f'(cd "${{ANDROID_BUILD_TOP:?}}" && {regen_cmd})'
    logging.error("To update this NOTICE file, run:\n  %s\n\n", cmd_str)
    sys.exit(1)


if __name__ == "__main__":
    main()
