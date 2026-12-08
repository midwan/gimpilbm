#!/usr/bin/env python3
# Runs tests/gimp-roundtrip.py inside a headless GIMP 3 with a freshly built
# file-ilbm plug-in, using a throwaway GIMP configuration directory.
#
# Usage: run-gimp-tests.py --plugin <built file-ilbm> [--gimp-console <exe>]
#
# GIMP's exit status does not reflect errors in batch scripts, so the result
# is taken from the sentinel line that gimp-roundtrip.py prints when every
# case passed.
#
# This program is free software; you can redistribute it and/or modify it
# under the terms of the GNU General Public License version 2 as published by
# the Free Software Foundation. See the file COPYING.

import argparse
import glob
import os
import shutil
import signal
import stat
import subprocess
import sys
import tempfile

SENTINEL = "GIMPILBM-ROUNDTRIP: ALL PASSED"
CONSOLE_NAMES = ("gimp-console-3.2", "gimp-console-3.0", "gimp-console")


def find_gimp_console(explicit):
    if explicit:
        if os.path.isfile(explicit):
            return explicit
        found = shutil.which(explicit)
        if found:
            return found
        sys.exit("gimp-console not found: %s" % explicit)

    for name in CONSOLE_NAMES:
        found = shutil.which(name)
        if found:
            return found

    patterns = []
    if sys.platform == "win32":
        for root in filter(None, (os.environ.get("ProgramFiles"),
                                  os.environ.get("ProgramW6432"),
                                  os.environ.get("LOCALAPPDATA"))):
            patterns.append(os.path.join(root, "GIMP 3*", "bin", "gimp-console*.exe"))
            patterns.append(os.path.join(root, "Programs", "GIMP 3*", "bin",
                                         "gimp-console*.exe"))
    elif sys.platform == "darwin":
        for root in ("/Applications", os.path.expanduser("~/Applications")):
            patterns.append(os.path.join(root, "GIMP*.app", "Contents", "MacOS",
                                         "gimp-console*"))
    for pattern in patterns:
        matches = sorted(glob.glob(pattern), reverse=True)
        if matches:
            return matches[0]

    sys.exit("gimp-console not found; pass --gimp-console")


def install_plugin(plugin, gimp_dir):
    if not os.path.isfile(plugin):
        sys.exit("plug-in not found: %s" % plugin)
    # GIMP 3 only runs a plug-in from a folder with the same name.
    folder = os.path.join(gimp_dir, "plug-ins", "file-ilbm")
    os.makedirs(folder)
    suffix = ".exe" if plugin.lower().endswith(".exe") else ""
    target = os.path.join(folder, "file-ilbm" + suffix)
    shutil.copy2(plugin, target)
    mode = os.stat(target).st_mode
    os.chmod(target, mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)
    return target


def main():
    parser = argparse.ArgumentParser(
        description="Round-trip tests of the file-ilbm plug-in in GIMP 3.")
    parser.add_argument("--plugin", required=True,
                        help="the built file-ilbm executable")
    parser.add_argument("--gimp-console",
                        help="gimp-console executable (default: search PATH)")
    parser.add_argument("--timeout", type=float, default=600,
                        help="seconds before GIMP is stopped (default: 600)")
    parser.add_argument("--keep", action="store_true",
                        help="keep the temporary directory")
    args = parser.parse_args()

    console = find_gimp_console(args.gimp_console)
    script = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                          "gimp-roundtrip.py")

    temp = tempfile.mkdtemp(prefix="gimpilbm-test-")
    try:
        gimp_dir = os.path.join(temp, "gimp")
        out_dir = os.path.join(temp, "out")
        result_file = os.path.join(temp, "result.txt")
        os.makedirs(out_dir)
        install_plugin(os.path.abspath(args.plugin), gimp_dir)

        env = dict(os.environ)
        env["GIMP3_DIRECTORY"] = gimp_dir
        env["ILBM_TEST_DIR"] = out_dir
        env["ILBM_TEST_RESULT"] = result_file

        code = ("exec(compile(open({0}, encoding='utf-8').read(), {0}, 'exec'), "
                "{{'__name__': '__main__', '__file__': {0}}})").format(repr(script))
        command = [console, "-i", "-n", "--batch-interpreter=python-fu-eval",
                   "-b", code, "--quit"]

        print("Running %s" % console, flush=True)
        log_path = os.path.join(temp, "gimp.log")
        timed_out = False
        # Output goes to a file: plug-ins left running after a timeout would
        # keep a pipe open.
        with open(log_path, "wb") as log:
            popen_args = {}
            if os.name == "posix":
                popen_args["start_new_session"] = True
            proc = subprocess.Popen(command, env=env, stdin=subprocess.DEVNULL,
                                    stdout=log, stderr=subprocess.STDOUT,
                                    **popen_args)
            try:
                proc.wait(timeout=args.timeout)
            except subprocess.TimeoutExpired:
                timed_out = True
                if os.name == "posix":
                    os.killpg(proc.pid, signal.SIGKILL)
                else:
                    proc.kill()
                proc.wait()
        with open(log_path, encoding="utf-8", errors="replace") as f:
            output = f.read()

        results = ""
        if os.path.exists(result_file):
            with open(result_file, encoding="utf-8", errors="replace") as f:
                results = f.read()

        passed = not timed_out and (SENTINEL in results or SENTINEL in output)

        if results:
            print(results, end="")
        if not passed:
            if timed_out:
                print("GIMP did not finish within %g seconds." % args.timeout)
            print("---- GIMP output ----")
            print(output, end="" if output.endswith("\n") else "\n")
            print("---- end of GIMP output ----")
            print("FAILED")
            return 1
        print("PASSED")
        return 0
    finally:
        if args.keep:
            print("Kept %s" % temp)
        else:
            shutil.rmtree(temp, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
