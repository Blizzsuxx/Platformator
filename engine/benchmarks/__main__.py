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
    "plot-cross": ("plot_cross_engine", "Plot a cross-engine comparison"),
    "box2d": ("capture_box2d_upstream", "Compare one upstream Box2D scene with its port"),
}


def main():
    parser = argparse.ArgumentParser(prog="python3 engine/benchmarks", description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter,
                                     epilog="\n".join(f"  {name:12} {help_text}" for name, (_, help_text) in COMMANDS.items()))
    parser.add_argument("command", choices=COMMANDS)
    command = parser.parse_args(sys.argv[1:2]).command
    module, _ = COMMANDS[command]
    driver = import_module(module)
    args = sys.argv[1:] if module == "capture_engine" else sys.argv[2:]
    try:
        return driver.main(args)
    except (OSError, RuntimeError, ValueError, KeyError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"{command} stopped. {error}\n")


if __name__ == "__main__":
    raise SystemExit(main())
