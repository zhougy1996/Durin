"""Analyze one explicitly selected crash without loading DevTool."""

import argparse
from pathlib import Path
import sys

TOOLS = Path(__file__).resolve().parent.parent
if not __package__:
    sys.path.insert(0, str(TOOLS))

from CrashTool.analysis import analyze_crash, format_crash_summary
from CrashTool.artifacts import read_artifact


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(prog="CrashTool", description=__doc__)
    parser.add_argument("path", type=Path, help="crash directory or CrashContext file")
    parser.add_argument("--symbols", type=Path, help="original Windows runtime, Apple symbol archive or .dSYM")
    parser.add_argument("--context-only", action="store_true", help="show context without offline analysis")
    parser.add_argument("--report", type=Path, help="explicit Apple .ips incident")
    parser.add_argument("--wait", type=int, default=0, help="seconds to wait for an Apple report (0-60)")
    args = parser.parse_args(argv)
    if not 0 <= args.wait <= 60:
        parser.error("--wait must be between 0 and 60")
    path = args.path.resolve()
    if path.is_dir():
        contexts = list(path.glob("*-CrashContext-v*.txt"))
        if len(contexts) != 1:
            parser.error("select a directory containing exactly one crash context")
        path = contexts[0]
    if not path.is_file() or not path.match("*-CrashContext-v*.txt"):
        parser.error(f"not a crash context: {path}")
    artifact = read_artifact(path)
    apple = artifact.values.get("ReasonKind") == "POSIXSignal"
    if not apple and (args.report or args.wait):
        parser.error("--report and --wait require a POSIX crash context")
    if args.context_only or not artifact.values or (not apple and artifact.dump_path is None):
        print(format_crash_summary(artifact))
        if not artifact.values:
            return 1
        if args.context_only:
            return 0
        print("No local minidump is available for CDB.", file=sys.stderr)
        return 1

    # Infer a local symbol directory only for the two runtime crash layouts.
    root = artifact.directory.parent
    if args.symbols:
        symbols = args.symbols.resolve()
    elif apple:
        symbols = TOOLS.parent / "Build" / "Symbols" / "MacOS"
    elif root.name == "Crashes":
        symbols = root.parent.parent if root.parent.name == "Saved" else root.parent
    else:
        parser.error("use --symbols to select the original runtime directory for a copied crash")
    if not apple and not symbols.is_dir():
        parser.error(f"missing runtime directory: {symbols}")
    analysis = analyze_crash(artifact, symbols, report=args.report, wait=args.wait,
                             log_directory=TOOLS.parent / "Build" / "CrashAnalysis")
    print(format_crash_summary(artifact, analysis))
    return analysis.exit_code


if __name__ == "__main__":
    raise SystemExit(main())
