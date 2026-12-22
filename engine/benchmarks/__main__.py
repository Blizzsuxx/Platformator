"""Run Platformator benchmark captures and plot their results."""

import argparse
from importlib import import_module
import subprocess
import sys


# Load only the selected driver so captures work without plotting dependencies.
COMMANDS = {
    "sweep": ("sweep_scaling", "Measure one Platformator scenario at selected sizes"),
    "plot": ("plot_scaling", "Plot a sweep or compare worker counts"),
    "capture": ("capture_engine", "Record a build for before-and-after comparisons"),
    "compare": ("capture_engine", "Compare matched builds"),
    "cross": ("run_cross_engine", "Compare Platformator, Box2D, Godot and optional Unity"),
    "plot-cross": ("plot_cross_engine", "Plot a cross-engine comparison (thesis layout by default)"),
    "box2d": ("capture_box2d_upstream", "Compare one upstream Box2D scene with its port"),
    "plot-box2d": ("plot_thesis", "Plot an upstream Box2D vs Platformator report"),
    "pmu": ("thesis_pmu", "Capture or summarize Linux perf PMU counters"),
    "plot-pmu": ("plot_thesis", "Plot a PMU cache/dTLB/IPC report"),
}


def main():
    parser = argparse.ArgumentParser(prog="python3 engine/benchmarks", description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter,
                                     epilog="\n".join(f"  {name:12} {help_text}" for name, (_, help_text) in COMMANDS.items()))
    parser.add_argument("command", choices=COMMANDS)
    command = parser.parse_args(sys.argv[1:2]).command
    module, _ = COMMANDS[command]
    driver = import_module(module)
    if module == "capture_engine":
        args = sys.argv[1:]
    elif command in ("plot-box2d", "plot-pmu"):
        args = [command, *sys.argv[2:]]
    else:
        args = sys.argv[2:]
    try:
        return driver.main(args)
    except (OSError, RuntimeError, ValueError, KeyError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"{command} stopped. {error}\n")


if __name__ == "__main__":
    raise SystemExit(main())
