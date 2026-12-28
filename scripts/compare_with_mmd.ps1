<#
Compares this build with the original MikuMikuDance v9.32 x64.

  ./scripts/compare_with_mmd.ps1 -Mmd C:\MMD\MikuMikuDance.exe [-Model C:\models\miku.pmx] [-Mme C:\MMD]

The original files are only read. The tests check their SHA-256, so other
versions of MMD are refused. Results: <build>\Testing\physics-reference-*.json
and <build>\native-scene*.
#>
param(
    [Parameter(Mandatory = $true)][string]$Mmd,
    [string]$Model = "",
    [string]$Mme = "",
    [string]$Build = "out/ci/build",
    [string]$Config = "Release"
)
$ErrorActionPreference = "Stop"
Set-Location (Join-Path $PSScriptRoot "..")

$expected = "07516FD3BF1E6B1339836B6773A156F61BDD6F848EEB621FDDA012375DF313A1"
if ((Get-FileHash -Algorithm SHA256 -LiteralPath $Mmd).Hash -ne $expected) {
    throw "This is not the x64 MikuMikuDance.exe of v9.32 that the comparison is made for: $Mmd"
}
function CMakePath([string]$path) { (Resolve-Path -LiteralPath $path).ProviderPath.Replace("\", "/") }

$options = @("-DMDS_ORIGINAL_MMD_EXE=$(CMakePath $Mmd)")
$options += if ($Model) { "-DMDS_NATIVE_PMX_FILE=$(CMakePath $Model)" } else { "-DMDS_NATIVE_PMX_FILE=" }
$options += if ($Mme) { "-DMDS_ORIGINAL_MME_DIR=$(CMakePath $Mme)" } else { "-DMDS_ORIGINAL_MME_DIR=" }
cmake -S . -B $Build @options
if ($LASTEXITCODE -ne 0) { throw "CMake failed." }
cmake --build $Build --config $Config
if ($LASTEXITCODE -ne 0) { throw "The build failed." }

# physics_reference*: 600 frames of physics; *_native: text and background picture;
# native_scene*: skinning (SDEF, UV morphs), materials, outlines, shadows and MME.
ctest --test-dir $Build -C $Config --output-on-failure `
    -R "physics_reference|_native$|^native_scene|strict|bullet_kernel_parity|physics_trajectory_reference_digest"
exit $LASTEXITCODE
