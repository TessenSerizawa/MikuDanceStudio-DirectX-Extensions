"""Build MikuDanceStudio DirectX Extensions: dependencies, configure, compile, test.

Run it from any folder.  The first run prepares Conan and the build folder; later
runs only compile and test.  It stops at the first step that fails.
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
CONAN_VERSION = "2.36.0"  # only for the private copy; has wheels for current Python versions


def run(*command):
    command = [str(part) for part in command]
    print("\n> " + subprocess.list2cmdline(command), flush=True)
    code = subprocess.run(command, cwd=ROOT).returncode
    if code != 0:
        raise SystemExit(f"\nStopped: the command above failed (exit code {code}).")


def need(program, hint):
    found = shutil.which(program)
    if found is None:
        raise SystemExit(f"{program} was not found. {hint}")
    return found


def find_conan():
    """Conan from PATH, or a private copy in out/tools (nothing is installed globally)."""
    found = shutil.which("conan")
    if found is not None:
        return found
    folder = ROOT / "out/tools"
    scripts = folder / ("Scripts" if os.name == "nt" else "bin")
    conan = scripts / ("conan.exe" if os.name == "nt" else "conan")
    if not conan.is_file():
        print(f"Conan is not installed; putting a copy into {folder}")
        run(sys.executable, "-m", "venv", folder)
        python = scripts / ("python.exe" if os.name == "nt" else "python")
        run(python, "-m", "pip", "install", "--disable-pip-version-check", f"conan=={CONAN_VERSION}")
    return conan


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--arch", choices=("x64", "x86"), default="x64")
    parser.add_argument("--setup", action="store_true", help="Prepare the dependencies again")
    parser.add_argument("--no-test", action="store_true", help="Do not run ctest")
    parser.add_argument("--package", action="store_true", help="Also build the ZIP (scripts/release.py)")
    args = parser.parse_args()

    cmake = need("cmake", "Install CMake 3.21 or later and open a new terminal.")
    output = ROOT / ("out/ci" if args.arch == "x64" else "out/ci-x86")
    build = output / "build"
    toolchain = build / "generators/conan_toolchain.cmake"

    if args.setup or not toolchain.is_file():
        conan = find_conan()
        if subprocess.run([str(conan), "profile", "path", "default"], cwd=ROOT,
                          stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode != 0:
            run(conan, "profile", "detect")
        options = (f"--profile:all=profiles/{args.arch}", "-s", "compiler.cppstd=17",
                   "-s", "build_type=Release", "--build=missing", "--lockfile=")
        run(conan, "create", "recipes/bullet275", *options)
        run(conan, "install", ".", *options, f"--output-folder={output}")
    if args.setup or not (build / "CMakeCache.txt").is_file() or not (build / "ALL_BUILD.vcxproj").is_file():
        run(cmake, "-S", ".", "-B", build, "-A", "x64" if args.arch == "x64" else "Win32",
            f"-DCMAKE_TOOLCHAIN_FILE={toolchain.as_posix()}")
    program = build / "Release/MikuDanceStudio-DirectX-Extensions.exe"
    if program.is_file():
        try:
            program.open("r+b").close()  # a running program cannot be replaced
        except OSError as error:
            raise SystemExit(f"\nCannot replace {program.name}: {error}\n"
                             "Close the program and run this again.")
    run(cmake, "--build", build, "--config", "Release")
    if not args.no_test:
        run(need("ctest", "It is part of CMake."), "--test-dir", build, "-C", "Release",
            "--output-on-failure")
    if args.package:
        run(sys.executable, "scripts/release.py", "--build-dir", build, "--arch", args.arch)
    print(f"\nDone: {build / 'Release'}")


if __name__ == "__main__":
    main()
