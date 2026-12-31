"""Validate a release tag and package one Windows Release build."""
import argparse
import hashlib
from pathlib import Path
import posixpath
import re
import sys
import tempfile
import urllib.parse
import urllib.request
import zipfile

ROOT = Path(__file__).resolve().parents[1]

# DirectX Shader Compiler for SM6 effects.  The Windows SDK copy that the build
# puts beside the EXE is for local use; packages ship the redistributable one.
DXC_VERSION = "1.10.2611.19"
DXC_URL = ("https://www.nuget.org/api/v2/package/Microsoft.Direct3D.DXC/" + DXC_VERSION)
DXC_SHA256 = "df55c8830e00dbda9b43331bc9fded0c48f9429f5ca1a5349d8b5aac4bb22a9d"  # of the .nupkg

# The EXE and the ZIP carry the name of this fork.
PRODUCT = "MikuDanceStudio-DirectX-Extensions"

# Links in the packaged documents to files that are not in the ZIP.
REPOSITORY = "https://github.com/TessenSerizawa/MikuDanceStudio-DirectX-Extensions/blob/dx11-dx12"

MACHINES = {"x86": 0x14C, "x64": 0x8664}

PLUGINS_NOTE = """\
MikuDanceStudio 専用のプラグイン (.dll) をこのフォルダーに入れます。
使い方と作り方は docs\\PLUGINS.md にあります。
MikuMikuDance 用のプラグインは動きません。
プラグインは本体と同じ権限で動くので、信頼できるものだけを入れてください。

Put plug-ins (.dll) made for MikuDanceStudio in this folder.
Plug-ins for MikuMikuDance do not work here. Only use plug-ins you trust.
"""


def version():
    value = (ROOT / "VERSION").read_text(encoding="utf-8").strip()
    if not re.fullmatch(r"[1-9][0-9]*\.[0-9]{2}", value):
        raise ValueError("VERSION must have the form 10.00")
    if int(value.split(".")[0]) > 65535:
        raise ValueError("VERSION major exceeds the Windows version-resource limit")
    return value


def check_build(build_dir, value):
    cache = build_dir / "CMakeCache.txt"
    if not cache.is_file():
        # Release binaries can also be staged without the build tree.
        return
    settings = {}
    for line in cache.read_text(encoding="utf-8").splitlines():
        if line and not line.startswith(("//", "#")) and "=" in line:
            key, setting = line.split("=", 1)
            settings[key.split(":", 1)[0]] = setting
    # CMake stores 1.00 as 1.0 and 1.05 as 1.5 (cmake/Version.cmake).
    major, minor = value.split(".")
    if settings.get("CMAKE_PROJECT_VERSION") != f"{major}.{int(minor)}":
        raise ValueError(f"Reconfigure {build_dir} for VERSION {value}")
    if settings.get("MIKUDANCESTUDIO_DIAG", "").upper() not in {"0", "OFF", "NO", "FALSE"}:
        raise ValueError("Release requires MIKUDANCESTUDIO_DIAG=OFF")
    if settings.get("MIKUDANCESTUDIO_EMBED_MME", "ON").upper() not in {"1", "ON", "YES", "TRUE"}:
        raise ValueError("Release requires MIKUDANCESTUDIO_EMBED_MME=ON")


def read_document(source, member, destinations):
    # Resolve links relative to the source first. RELEASES.md moves to the ZIP root.
    def archive_link(match):
        target = (source.parent / match[0]).resolve()
        if target in destinations:
            return posixpath.relpath(destinations[target], posixpath.dirname(member) or ".")
        # Also right for links out of the repository, as "../../releases".
        page = f"{REPOSITORY}/{source.relative_to(ROOT).as_posix()}"
        return urllib.parse.urljoin(page, match[0])

    text = source.read_bytes().decode("utf-8")
    return re.sub(r"(?<=\]\()(?![a-zA-Z]+:|#)[^()#\n]+(?=\))", archive_link, text).encode("utf-8")


def check_machine(name, data, arch):
    """Refuse to label an x86 binary as x64 (or vice versa)."""
    offset = int.from_bytes(data[0x3C:0x40], "little")
    if (data[:2] != b"MZ" or offset < 64 or data[offset:offset + 4] != b"PE\0\0" or
            int.from_bytes(data[offset + 4:offset + 6], "little") != MACHINES[arch]):
        raise ValueError(f"Wrong PE architecture or invalid header: {name}")


def download_dxc():
    """Return the pinned NuGet package, downloading it into out/dxc once."""
    target = ROOT / "out/dxc" / f"microsoft.direct3d.dxc.{DXC_VERSION}.nupkg"
    if not target.is_file():
        print(f"Downloading {DXC_URL}")
        try:
            with urllib.request.urlopen(DXC_URL, timeout=120) as response:
                data = response.read()
        except OSError as error:
            raise SystemExit(f"Could not download DXC ({error}). Download the package or a release "
                             "zip in a browser and pass it with --dxc, or use --no-dxc.")
        target.parent.mkdir(parents=True, exist_ok=True)
        partial = target.with_suffix(".part")
        partial.write_bytes(data)
        partial.replace(target)
    digest = hashlib.sha256(target.read_bytes()).hexdigest()
    if not DXC_SHA256:
        print(f"DXC {DXC_VERSION} SHA-256 (not pinned in scripts/release.py): {digest}")
    elif digest != DXC_SHA256.lower():
        raise SystemExit(f"Unexpected DXC package: {target}\n  SHA-256 {digest}")
    return target


def read_dxc(source, arch):
    """Return {package path: bytes} from a DXC .nupkg / release .zip / unpacked folder."""
    if source.is_dir():
        entries = {p.relative_to(source).as_posix(): p.read_bytes for p in source.rglob("*")
                   if p.is_file()}
        bundle = None
    else:
        bundle = zipfile.ZipFile(source)
        entries = {name: (lambda name=name: bundle.read(name)) for name in bundle.namelist()}
    try:
        found = {}
        licenses = {}
        for name in sorted(entries):
            parts = name.split("/")
            base = parts[-1].lower()
            if base in ("dxcompiler.dll", "dxil.dll") and arch in (p.lower() for p in parts[:-1]):
                found[base] = entries[name]()
                check_machine(name, found[base], arch)
            elif ("include" not in parts and  # headers are not shipped
                  re.fullmatch(r"(licen[cs]e|thirdpartynotices).*\.(txt|md|rtf)", base)):
                licenses[f"licenses/DirectXShaderCompiler/{parts[-1]}"] = entries[name]()
    finally:
        if bundle is not None:
            bundle.close()
    if "dxcompiler.dll" not in found:
        return {}
    if not licenses:
        raise SystemExit(f"No license files in {source}: use an official DXC package")
    return {**found, **licenses}


def package(build_dir, arch, output, dxc=None, use_dxc=True):
    value = version()
    check_build(build_dir, value)
    release = build_dir / "Release"
    files = {
        f"{PRODUCT}.exe": release / f"{PRODUCT}.exe",
        "Data/MMDxShow.dll": release / "MMDxShow.dll",
        "LICENSE": ROOT / "LICENSE",
        "README.md": ROOT / "README.md",
        "VERSION": ROOT / "VERSION",
        "RELEASES.md": ROOT / "docs/RELEASES.md",
        "licenses/MikuMikuDance.txt": ROOT / "licenses/MikuMikuDance.txt",
        "res/README.md": ROOT / "res/README.md",
        "licenses/Bullet.txt": ROOT / "recipes/bullet275/LICENSE.txt",
        "docs/DX11_DX12_PORTING.md": ROOT / "docs/DX11_DX12_PORTING.md",
        "docs/PLUGINS.md": ROOT / "docs/PLUGINS.md",
        "include/mikudancestudio/plugin/mds_plugin.h":
            ROOT / "include/mikudancestudio/plugin/mds_plugin.h",
    }
    for effect in sorted((ROOT / "docs/examples").glob("*.fx")):
        files[f"effects/{effect.name}"] = effect
    files["effects/scene_switch/scene_switch.pmx"] = ROOT / "docs/examples/scene_switch/scene_switch.pmx"
    if arch == "x64":
        files["mikudancestudio.sh"] = ROOT / "linux/mikudancestudio.sh"
        files["LINUX.md"] = ROOT / "docs/LINUX.md"
    for source in files.values():
        if not source.is_file():
            raise FileNotFoundError(source)
    for name in (f"{PRODUCT}.exe", "Data/MMDxShow.dll"):
        check_machine(files[name], files[name].read_bytes(), arch)
    # A BOM and CRLF, so that Notepad shows the Japanese text correctly.
    extra = {"plugins/README.txt": PLUGINS_NOTE.replace("\n", "\r\n").encode("utf-8-sig")}
    if use_dxc:
        source = dxc if dxc is not None else download_dxc()
        if not source.exists():
            raise FileNotFoundError(source)
        compiler = read_dxc(source, arch)
        extra.update(compiler)
        if not compiler:
            print(f"warning: {source} has no {arch} dxcompiler.dll; "
                  "SM6 effects will not work in this package", file=sys.stderr)
        elif "dxil.dll" not in compiler:
            print("note: this DXC has no separate dxil.dll (1.8.2505 and later sign by themselves)")
    destinations = {source.resolve(): name for name, source in files.items()}
    contents = {}
    for name, source in files.items():
        if source.suffix == ".md":
            contents[name] = read_document(source, name, destinations)
        else:
            contents[name] = source.read_bytes()
        if name.endswith(".sh"):
            contents[name] = contents[name].replace(b"\r\n", b"\n")
    contents.update(extra)

    output.mkdir(parents=True, exist_ok=True)
    stem = f"{PRODUCT}-v{value}-windows-{arch}"
    archive = output / f"{stem}.zip"
    members = {f"{stem}/{name}": data for name, data in contents.items()}
    with tempfile.TemporaryDirectory(dir=output) as staging:
        staged = Path(staging) / archive.name
        with zipfile.ZipFile(staged, "w") as bundle:
            for name, data in members.items():
                # ZipInfo uses a fixed timestamp independent of checkout and build times.
                info = zipfile.ZipInfo(name)
                if name.endswith(".sh"):  # runnable after unzip
                    info.create_system = 3
                    info.external_attr = 0o100755 << 16
                bundle.writestr(info, data, compress_type=zipfile.ZIP_DEFLATED)
        with zipfile.ZipFile(staged) as bundle:
            if bundle.namelist() != list(members):
                raise ValueError("Unexpected release archive contents")
            for name, data in members.items():
                if bundle.read(name) != data:
                    raise ValueError(f"Release archive mismatch: {name}")
        digest = hashlib.sha256(staged.read_bytes()).hexdigest()
        checksum = staged.with_suffix(".zip.sha256")
        checksum.write_text(f"{digest}  {archive.name}\n", encoding="ascii", newline="\n")
        # Publish the ZIP last. Windows can refuse to replace an archive held open.
        sidecar = archive.with_suffix(".zip.sha256")
        previous = sidecar.read_bytes() if sidecar.exists() else None
        checksum.replace(sidecar)
        try:
            staged.replace(archive)
        except OSError:
            if previous is None:
                sidecar.unlink()
            else:
                checksum.write_bytes(previous)
                checksum.replace(sidecar)
            raise
    print(*sorted(members), sep="\n")
    print(f"{archive} ({archive.stat().st_size / 1e6:.1f} MB)")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--tag", help="Require this exact vMAJOR.MINOR tag to match VERSION")
    parser.add_argument("--build-dir", type=Path)
    parser.add_argument("--arch", choices=("x86", "x64"))
    parser.add_argument("--output", type=Path, default=ROOT / "out/release")
    parser.add_argument("--dxc", type=Path,
                        help="DXC .nupkg, release .zip or unpacked folder "
                             f"(default: download {DXC_VERSION} from nuget.org into out/dxc)")
    parser.add_argument("--no-dxc", action="store_true",
                        help="Package without dxcompiler.dll (no SM6 effects)")
    args = parser.parse_args()
    value = version()
    if args.tag is not None and args.tag != f"v{value}":
        parser.error(f"Tag {args.tag!r} does not match VERSION (v{value})")
    if args.build_dir:
        if not args.arch:
            parser.error("--build-dir requires --arch")
        package(args.build_dir, args.arch, args.output, args.dxc, not args.no_dxc)
    else:
        print(value)


if __name__ == "__main__":
    main()
