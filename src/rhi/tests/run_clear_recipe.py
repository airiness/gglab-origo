"""Capture two RHI clears or verify archived clear and triangle recipes without a GPU."""

import argparse
from pathlib import Path
import sys
import tempfile

if not __package__:
    sys.path.insert(0, str(Path(__file__).resolve().parents[3]))

from src.rhi.tests import offscreen_recipe as recipe
from src.rhi.tests.readback import capture, ERRORS, NO_ADAPTER


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--output", type=Path, help="capture to a fresh run directory")
    mode.add_argument("--verify", type=Path, help="read a published run without starting a device")
    mode.add_argument("--ctest", action="store_true", help="temporary run; allow no-adapter skip on auto")
    parser.add_argument("--exe", type=Path, help="origo-rhi-readback-tests executable for capture")
    parser.add_argument("--backend", choices=tuple(recipe.LOGS))
    parser.add_argument("--adapter", type=recipe.adapter_id, help="UUID or luid:<16 hex digits>")
    parser.add_argument("--row-alignment", type=int)
    parser.add_argument("--recipe", type=Path, default=recipe.RECIPES / "red-cyan.json")
    parser.add_argument("--strict-validation", action="store_true")
    parser.add_argument("--execution", choices=("manual", "graph"), help="require this path on verification")
    args = parser.parse_args(argv)
    if args.verify:
        if args.exe or args.backend or args.adapter or args.row_alignment is not None:
            parser.error("--exe, --backend, --adapter and --row-alignment are capture options")
    elif not args.exe or not args.backend or args.execution:
        parser.error("capture requires --exe and --backend; --execution applies to --verify")
    alignment = args.row_alignment
    if alignment is not None and (not 0 < alignment <= 0xffffffff or alignment & (alignment - 1)):
        parser.error("--row-alignment must be a nonzero uint32 power of two")
    try:
        if args.ctest:
            with tempfile.TemporaryDirectory() as directory:
                args.output = Path(directory)
                try:
                    if capture(args)["status"] == "skipped":
                        print("No suitable readback adapter")
                        return NO_ADAPTER
                    report = recipe.verify(args.output, args.recipe, strict=args.strict_validation)
                except ERRORS:
                    log = args.output / recipe.LOGS[args.backend]
                    if log.exists():
                        print(log.read_text(encoding="utf-8", errors="replace"), file=sys.stderr)
                    raise
        elif args.verify:
            report = recipe.verify(args.verify, args.recipe, execution=args.execution, strict=args.strict_validation)
        else:
            report = capture(args)
        for frame in report["frames"]:
            comparison = frame["comparison"]
            print(f"{frame['id']}: {comparison['matched']}/{comparison['total']} pixels, "
                  f"graphics timeline {frame['completion']['value']}, "
                  f"offset {frame['offsetBytes']}, pitch {frame['rowPitchBytes']}")
        if not args.ctest:
            print((args.output or args.verify) / "manifest.json")
        return 0
    except ERRORS as error:
        print(f"Offscreen recipe failed: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
