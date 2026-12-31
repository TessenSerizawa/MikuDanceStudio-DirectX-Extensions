# Versions and releases / 版本与发布

The root `VERSION` file is the single editable product version, starting at
`1.00`. CMake generates the C++ version header and Windows EXE version resource;
the About dialog, Conan metadata and ZIP filenames read the same value.
MMD 9.32 remains the behavioral reference, not this project's release number.
This fork counts its own versions; the upstream MikuDanceStudio version it is based
on is `kUpstreamVersion` in `cmake/version.hpp.in` and is shown in the About dialog.
Update it after merging from upstream.

版本只修改根目录 `VERSION`，格式为 `主版本.两位次版本`，例如 `1.00`、
`1.01`、`1.08`、`2.00`。不要在源码里单独修改版本，不使用浮点数表示版本。
Windows 数值版本的 `1.00` 为 `1.0.0.0`，显示文本仍为 `1.00`。

## Release requirements / 发布规范

- Public GitHub Release titles and descriptions must be written in English,
  including change summaries, validation results and installation instructions.
  Use the title `MikuDanceStudio DirectX Extensions vMAJOR.MINOR`.
- Release both Windows architectures together: x64 and x86, C++17, `Release`,
  `BUILD_TESTING=ON` and `MIKUDANCESTUDIO_DIAG=OFF`. The release workflow is the
  authoritative build and test gate; both architecture jobs must succeed before
  publication.
- Record actual passed, failed and skipped test counts per architecture, and link
  the release workflow run. Report local environment failures separately from CI
  results. Skipped GPU tests do not establish rendering parity; passing the
  configured suite does not establish full GUI or community-effect equivalence.
- Commit the intended source and `VERSION`, then create an annotated tag matching
  `VERSION` exactly. Published tags stay fixed. Rerun the workflow for the same
  commit when necessary; source changes require a new version and tag.
- Publish exactly four release assets: an x64 ZIP, an x86 ZIP and one `.zip.sha256`
  file for each. Package contents and runtime requirements follow the contract
  below; external models, motions, effects and local diagnostic files stay out.
- A release is complete after CI succeeds, the public assets are downloaded and
  verified, and the English release notes have been reviewed. Version commits
  follow the repository's [commit rules](../AGENTS.md), including no AI attribution
  trailers.

## Publish / 发布

Check the working tree and changes since the previous release. Update only the
root `VERSION` for the product version, validate it with
`python scripts/release.py --tag v1.00`, and commit the intended changes. Replace
`1.00` in these examples with the version being released. Push the source commit
and its matching annotated tag:

```sh
git tag -a v1.00 -m "MikuDanceStudio DirectX Extensions 1.00"
git push origin main v1.00
```

`.github/workflows/release.yml` checks that the tag exactly matches `VERSION`,
builds and runs CTest for x86 and x64 on Windows, and publishes a GitHub Release only
after both architectures pass. It uploads two ZIPs and their SHA-256 files. A failed
build can be rerun for the same tag; publishing replaces its matching assets.
Normal branch pushes do not publish releases. The built-in `GITHUB_TOKEN` is used;
If a tag push does not start a run, use Actions → Windows release → Run workflow
on `main` and enter the existing tag. This checks out that tag without moving it.
no personal access token is needed. Repository/organization policy must permit
the publish job's `contents: write` permission.

推送标签后自动构建并发布两个架构；标签与 `VERSION` 不一致时立即失败。
以后发布新版本：修改 `VERSION`、提交，再推送同名 `vxx.xx` 标签即可。

For a regression-only run, enable `validation_only` and set `tag` to the branch or
commit to test. This uses the same x86/x64 build and test steps, preserves the test
artifacts, and skips packaging and publishing. Existing version tags remain fixed.

```sh
gh workflow run release.yml -f tag=main -f validation_only=true
```

## English release notes / 英文发布说明

Describe the final changes since the preceding version in plain English. Lead
with user-visible fixes, then relevant maintenance changes. Include a link to
the successful release workflow, test counts for each architecture, any skips or
remaining verification limits, and a short installation reminder.

Write them into `docs/releases/<tag>.md` before tagging, English first; a Japanese
version may follow. The workflow uses that file for a new release and falls back to
`--generate-notes` without it. After the run, add the test counts and the run link:

```sh
gh release edit v1.00 --title "MikuDanceStudio DirectX Extensions v1.00" --notes-file docs/releases/v1.00.md
```

`.github/workflows/build.yml` compiles x64 and runs the tests that need no GPU on every
push; it publishes nothing.

Example description (replace the changes, test counts and run link with the
actual release evidence):

```text
This release fixes ...

- Fix ...
- Update ...

Validation: x64 N/N and x86 N/N tests passed, with no failures or skips.
CI: <release workflow run URL>

Windows x64 and x86 ZIPs and their SHA-256 checksums are attached. Extract the
entire folder and keep Data next to the executable. See RELEASES.md in the ZIP
for the required Microsoft runtimes.
```

## Verify the published release / 发布后核验

1. Wait for both architecture jobs and the publish job to finish successfully.
   Download their JUnit reports and check the actual results, including skips.
2. Confirm that the release is public, has the intended tag and title, and is
   marked as the latest stable release for a normal version update. Check that
   the remote tag resolves to the intended source commit.
3. Download all four public release assets. Verify each ZIP against its SHA-256
   file, check archive integrity and the packaged file list, and confirm that
   `VERSION` and the EXE version resource match the tag. Check the PE architecture
   of both `MikuDanceStudio-DirectX-Extensions.exe` and `Data/MMDxShow.dll` in each ZIP.
4. Apply and read back the English release notes, then share the release page
   link and the verified build/test result.

## Package and runtime / 压缩包与运行环境

Each ZIP is built by `scripts/release.py` from an explicit file list, so test
programs, logs and the settings in the local `Data` folder never get in:

| Path | Contents |
|---|---|
| `MikuDanceStudio-DirectX-Extensions.exe`, `Data/MMDxShow.dll` | The program and its AVI source filter |
| `dxcompiler.dll`, `dxil.dll` | DirectX Shader Compiler for SM6 effects (`dxil.dll` only when the DXC package has one) |
| `plugins/README.txt` | The plug-in folder with a short note; no plug-ins are included |
| `effects/*.fx` | Example effects of this repository |
| `effects/scene_switch/scene_switch.pmx` | Model whose morphs switch scenes during playback |
| `docs/`, `include/` | DX11 / DX12 and plug-in documents, and the plug-in header |
| `README.md`, `RELEASES.md`, `VERSION`, `res/README.md` | Version and readme files |
| `LICENSE`, `licenses/` | License files, including DXC's own |
| `mikudancestudio.sh`, `LINUX.md` | Launcher for Wine (x64 only) |

MME and the default toon textures are embedded in the executable.

The packager downloads the DXC version pinned in `scripts/release.py` from
nuget.org into `out/dxc` once. Without network access pass a downloaded NuGet
package, release ZIP or unpacked folder with `--dxc PATH`; `--no-dxc` leaves SM6
support out. If that DXC has no build for the architecture (x86), the ZIP is still
written, with a warning, and SM6 effects do not work in it. The Windows SDK copy
that CMake puts beside the EXE is never packaged. To test with the DLLs that are
shipped, configure with `-DMIKUDANCESTUDIO_DXC_DIR=<folder of the unpacked DLLs>`.

`full_v1_4_2_sm5.fx`, `full_v1_4_2_sm6.fx`, `sm5_outline.fx` and
`sm5_outline_smooth.fx` are derived from `full.fx`, which may be redistributed. Keep the
credits at the top of these files.
`LICENSE` contains the MIT license for MikuDanceStudio's own code.
`licenses/MikuMikuDance.txt` preserves the original MikuMikuDance permission
statement and disclaimer; the extracted resources described in `res/README.md`
retain their original terms. `licenses/Bullet.txt` contains the Bullet license.
External models, motions and effects are not included. Extract the entire folder
and keep the `Data` subdirectory next to the EXE.

Runtimes, not bundled:

- x64: the DirectX End-User Runtimes (June 2010) for `d3dx9_43.dll`. The C++
  runtime is linked into the EXE (`MIKUDANCESTUDIO_STATIC_CRT`, on by default), so
  the Visual C++ Redistributable and `vcomp140.dll` are not needed.
- x86: the same DirectX runtimes for `d3dx9_32.dll`, and the Microsoft Visual C++
  2015–2022 Redistributable (x86).

DX11, DX12 and SM4 / SM5 effects also use `d3dcompiler_47.dll`, which is part of
Windows 10 and later.
The release workflow installs the checksum-pinned Microsoft runtime on its runner
before CTest and saves JUnit results plus CTest logs, including on failure. GPU
tests may explicitly skip with code 77 when the required device is unavailable;
a skip is not a GPU parity result. Optional local `ray.fx` tests are enabled only
when `MIKUDANCESTUDIO_RAY_TEST_EFFECT` is configured; CI does not supply that asset.

When a CMake cache is available, packaging checks the configured version,
diagnostics setting and embedded MME option. The packager checks both PE
architectures and reads every ZIP entry back before writing the archive and its
SHA-256 file. ZIP timestamps are fixed so repeated packaging of identical inputs
with the same tools produces the same checksum.

压缩包需完整解压，微软运行库（DirectX June 2010，x86 另需 VC++ 2015–2022）未打包；x64 的 C++ 运行库已静态链接。CI 构建不依赖本机安装的 MMD 或任何模型。
打包脚本会核对构建版本、诊断开关、内嵌 MME 配置以及 EXE 和 DLL 的架构，
逐项回读 ZIP 后生成 SHA-256 校验文件。

## Reproduce the release build

The unmodified Bullet 2.75 `src` tree from `bullet-2.75.zip` is versioned under
`recipes/bullet275/bullet-src`. `upstream.json` records the archive SHA-256 and
every source file's checksum; each recipe build verifies the tree. The modern
CMake build stays outside the upstream tree and builds the three rigid-body
libraries used by the application. Numerical alignment uses compiler settings,
with no Bullet algorithm, expression-order, class-layout or diagnostic patches.
This does not guarantee bitwise equivalence with MMD's historical compiler.
CI creates that local recipe before installing application dependencies.
`--lockfile=""` prevents locally generated lockfiles from pinning an older
Bullet recipe revision instead of the recipe just exported from these sources.

```powershell
python -m pip install conan==2.27.1
conan profile detect --force
conan create recipes/bullet275 --profile:all profiles/x64 -s compiler.cppstd=17 -s build_type=Release --build=missing --lockfile=""
conan install . --profile:all profiles/x64 -s compiler.cppstd=17 -s build_type=Release --build=missing --lockfile="" --output-folder=out/ci
cmake -S . -B out/ci/build -G "Visual Studio 17 2022" -A x64 -DCMAKE_TOOLCHAIN_FILE="$PWD/out/ci/build/generators/conan_toolchain.cmake" -DBUILD_TESTING=ON -DMIKUDANCESTUDIO_DIAG=OFF
cmake --build out/ci/build --config Release --parallel 4
if ($LASTEXITCODE) { exit $LASTEXITCODE }
ctest --test-dir out/ci/build -C Release --output-on-failure --timeout 90 --no-tests=error
if ($LASTEXITCODE) { exit $LASTEXITCODE }
$releaseVersion = (Get-Content -Raw VERSION).Trim()
python scripts/release.py --tag "v$releaseVersion" --build-dir out/ci/build --arch x64
```

For x86 use `profiles/x86`, `-A Win32`, `--arch x86` and a separate output folder.
The GitHub release publishing commands follow the [GitHub CLI release API](https://cli.github.com/manual/gh_release_create).
