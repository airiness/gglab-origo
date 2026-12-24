"""Compare fixed Origo evidence offline. LEFT is the reference, RIGHT the candidate."""

import argparse
import json
from pathlib import Path
import platform
import subprocess
import sys

from comparison_rules import QUESTIONS, combined, compare
from comparison_sources import Side
from verify_package import digest

ERRORS = (OSError, ValueError, TypeError, KeyError, IndexError, AttributeError, ArithmeticError,
          RecursionError, subprocess.SubprocessError)
EXIT = {"equivalent": 0, "legal-reorder": 0, "legal-prefix": 0, "invalid": 1, "different": 3,
        "out-of-tolerance": 3, "insufficient": 4, "incompatible": 5, "execution-failed": 6}


def defaults(side):
    questions = ["alignment"]
    if side.case == "offscreen-clear":
        return questions + ["image"]
    if side.case == "independent-graph":
        return questions + ["graph"]
    if side.case == "viewer-measurement":
        return questions + ["counts", "performance"]
    if side.case == "viewer-courtyard":
        if side.ref["sourceType"] == "replay":
            questions.extend(["graph", "image"])
        return questions + ["counts", "work"]
    return questions + ["resources"]


def run(args, output):
    sides = [Side(path) for path in (args.left, args.right)]
    command = [sys.executable, "-B", "-I", "-S", str(Path(sys.argv[0]).resolve()),
               *(str(s.root) for s in sides), "--output", "<new-directory>"]
    report = dict(schema="origo.comparison/1", rules="fixed-cases/1", tool="capture-compare/1",
                  toolSha256=digest(Path(sys.argv[0]).read_bytes()), python=platform.python_version(),
                  reference="left", candidate="right", delta="right minus left", reproduce=command,
                  left=sides[0].ref, right=sides[1].ref, conditions=[], questions={},
                  requested=args.question or "case defaults", maxChannelDelta=args.max_channel_delta,
                  publication=args.publication,
                  scope="Only selected evidence. No inference about missing inputs or baseline update.")
    if args.publication:
        command.extend(["--publication", args.publication])
    for name in args.question or []:
        command.extend(["--question", name])
    if args.max_channel_delta is not None:
        command.extend(["--max-channel-delta", str(args.max_channel_delta)])
    for side in sides:
        try:
            side.open()
        except ERRORS as error:
            side.ref.update(review="missing" if isinstance(error, FileNotFoundError) else "invalid",
                            diagnostic=str(error))
        else:
            side.ref["review"] = "execution-failed" if side.failed else (
                "partial" if side.ref["missing"] else "read")
    for review, status in (("invalid", "invalid"), ("execution-failed", "execution-failed"),
                           ("missing", "insufficient")):
        if any(s.ref["review"] == review for s in sides):
            report["status"] = status
            return report
    questions = list(dict.fromkeys(args.question or defaults(sides[0]) + defaults(sides[1])))
    if args.publication:
        if any(side.case != "viewer-courtyard" for side in sides):
            report.update(status="incompatible", diagnostic="Expected courtyard deliveries")
            return report
        for side in sides:
            side.choose_publication(args.publication)
    report["unrequested"] = sorted(set(QUESTIONS)-set(questions))
    try:
        report.update(compare(*sides, questions, args.max_channel_delta, output))
        report["status"] = combined(report["questions"])
    except ERRORS as error:
        report.update(status="invalid", diagnostic=str(error))
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("left", type=Path)
    parser.add_argument("right", type=Path)
    parser.add_argument("--output", type=Path, required=True, help="new directory outside evidence trees")
    parser.add_argument("--question", action="append", choices=QUESTIONS)
    parser.add_argument("--publication", choices=("initial", "unchanged"),
                        help="match a standalone Detailed view to this courtyard publication")
    parser.add_argument("--max-channel-delta", type=int, help="absolute channel tolerance in byte units")
    args = parser.parse_args()
    if args.publication:
        args.question = args.question or ["counts", "work"]
        if set(args.question) - {"counts", "work", "resources"}:
            parser.error("--publication selects counts, work or resources only")
    if args.max_channel_delta is not None and not 0 <= args.max_channel_delta <= 255:
        parser.error("channel tolerance must be between 0 and 255")
    try:
        output = args.output.resolve()
        for path in (args.left, args.right):
            if path.resolve() in (output, *output.parents):
                parser.error("refusing output inside evidence")
        if any((p / name).exists() for p in output.parents for name in ("manifest.json", "replay.json")):
            parser.error("refusing output inside an archive or replay")
        output.mkdir()
        report = run(args, output)
        payload = json.dumps(report, indent=2, allow_nan=False).encode() + b"\n"
        with (output / "comparison.json").open("xb") as stream:
            stream.write(payload)
    except ERRORS as error:
        print(str(error), file=sys.stderr)
        return 1
    print(json.dumps(dict(status=report["status"], report=str(output / "comparison.json"),
                          questions={k: v["status"] for k, v in report["questions"].items()})))
    return EXIT[report["status"]]


if __name__ == "__main__":
    sys.exit(main())
