"""Shared time and artifact limits for engine and editor captures."""

import math
import os
from pathlib import Path
import signal
import subprocess
import time


class BudgetExceeded(RuntimeError):
    pass


class CaptureLimits:
    def __init__(self, roots, max_mib=50, max_seconds=600):
        if not all(math.isfinite(value) and value > 0 for value in (max_mib, max_seconds)):
            raise ValueError("Capture size and time limits must be finite and positive")
        # Nested phase directories count only once. Input evidence/builds are not roots.
        roots = sorted({Path(root).resolve() for root in roots}, key=lambda path: len(path.parts))
        self.roots = [root for root in roots if not any(parent in root.parents for parent in roots)]
        self.max_bytes = int(max_mib * 1024 * 1024)
        self.deadline = time.monotonic() + max_seconds
        self.max_seconds = max_seconds

    def check(self, reserve_bytes=0):
        if time.monotonic() >= self.deadline:
            raise BudgetExceeded(f"Capture exceeded {self.max_seconds:g} seconds; stopped without a success report")
        size = reserve_bytes
        for root in self.roots:
            paths = root.rglob("*") if root.is_dir() else (root,)
            for path in paths:
                if path.is_file() and not path.is_symlink():
                    size += path.stat().st_size
                    if size > self.max_bytes:
                        raise BudgetExceeded(
                            f"Capture exceeded {self.max_bytes / 1024 / 1024:g} MiB. Partial files retained")

    def wait(self, process, reserve_bytes=0):
        while True:
            self.check(reserve_bytes=reserve_bytes)
            try:
                result = process.wait(timeout=min(0.25, max(0.001, self.deadline - time.monotonic())))
            except subprocess.TimeoutExpired:
                continue
            self.check(reserve_bytes=reserve_bytes)
            return result

    def run(self, command, *, stdout, stderr=subprocess.STDOUT, cwd=None, env=None, process_group=False):
        """Stop the owned process (or external engine group) on failure or budget exhaustion."""
        self.check()
        with subprocess.Popen(command, stdout=stdout, stderr=stderr, cwd=cwd, env=env,
                              start_new_session=process_group) as child:
            try:
                code = self.wait(child)
            finally:
                if child.poll() is None:
                    if process_group:
                        try:
                            os.killpg(child.pid, signal.SIGKILL)
                        except ProcessLookupError:
                            pass
                    else:
                        child.kill()
        if code:
            raise subprocess.CalledProcessError(code, command)
