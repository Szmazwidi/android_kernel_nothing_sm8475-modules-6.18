#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Compare one Pong display source directory, DDK output or target-files tree to the lab references."""
import argparse
import hashlib
import json
from pathlib import Path


REFERENCE = Path(__file__).resolve().parents[1] / "docs" / "display-61866.json"
MODULE = "msm_drm.ko"


def compare(root, table):
    for name, expected in table.items():
        path = root / name
        actual = hashlib.sha256(path.read_bytes()).hexdigest()
        if actual != expected:
            raise ValueError(f"{name} has SHA-256 {actual}, expected {expected}")
    return len(table)


def check_product(root, profile, reference):
    if profile == "recovery":
        raise ValueError("Select the Android profile. This test checks recovery automatically.")
    profiles = reference["profiles"]
    checked = 0
    for name, spec in reference["product"].items():
        folder = root / spec["target_files"]
        selected = "recovery" if name == "recovery" else profile
        checked += compare(folder, {MODULE: profiles[selected]["shipped_sha256"]})
        dependencies = (folder / "modules.dep").read_text().splitlines()
        display = [line for line in dependencies if Path(line.partition(":")[0]).name == MODULE]
        if display != [spec["dependency_line"]]:
            raise ValueError(f"Unexpected display dependency in {name}")
        if {path.name for path in folder.glob("modules.load*")} != set(spec["load_lists"]):
            raise ValueError(f"Unexpected module load lists in {name}")
        compare(folder, spec["load_lists"])
    return checked


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("profile", choices=["android", "first-tx", "recovery"])
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument("--source", type=Path, help="modules checkout containing input381")
    group.add_argument("--built", type=Path, help="DDK directory with both ELFs and display_Module.symvers")
    group.add_argument("--target-files", type=Path, help="extracted reference target-files directory")
    args = parser.parse_args()
    try:
        refs = json.loads(REFERENCE.read_text())
        profile = refs["profiles"][args.profile]
        if args.source:
            scope = "source inputs"
            files = {**refs["common_inputs"], **profile["inputs"]}
            checked = compare(args.source, files)
        elif args.built:
            scope = "DDK outputs"
            checked = compare(args.built, profile["built"])
        else:
            scope = "packaged modules with load lists and dependency entries"
            checked = check_product(args.target_files, args.profile, refs)
    except (ValueError, KeyError, OSError) as exc:
        parser.error(str(exc))
    print(f"{args.profile} matches {checked} {scope}")


if __name__ == "__main__":
    main()
