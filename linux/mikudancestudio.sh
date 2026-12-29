#!/usr/bin/env bash
# Runs MikuDanceStudio on Linux through Wine.  The first start prepares a Wine
# prefix of its own; nothing outside the two directories below is changed.
#
#   ~/.local/share/mikudancestudio/prefix   Wine prefix
#   ~/.cache/mikudancestudio                downloads
#
# See docs/LINUX.md.
set -euo pipefail

DXVK_VERSION=2.7.1
DXVK_SHA256=d85ce7c79f57ecd765aaa1b9e7007cb875e6fde9f6d331df799bce73d513ce87
VKD3D_VERSION=3.0.1
VKD3D_SHA256=3cf2315522af5e43605ef6d3c41dad91387040bf97199934f3f7ab76caaa2f0c
MIN_WINE=11
SETUP_VERSION=1 # raise it to prepare existing prefixes again

here=$(cd -- "$(dirname -- "$(readlink -f -- "${BASH_SOURCE[0]}")")" && pwd)
WINE=${WINE:-wine}
data=${XDG_DATA_HOME:-$HOME/.local/share}/mikudancestudio
cache=${XDG_CACHE_HOME:-$HOME/.cache}/mikudancestudio
prefix=${MIKUDANCESTUDIO_PREFIX:-$data/prefix}

case ${LC_ALL:-${LC_MESSAGES:-${LANG:-}}} in ja*) japanese=1 ;; *) japanese= ;; esac
text() { if [ -n "$japanese" ]; then printf '%s\n' "$2"; else printf '%s\n' "$1"; fi; }
say() { text "$@" >&2; }
warn() { printf '%s: ' "$(text warning 警告)" >&2; text "$@" >&2; }
die() { printf '%s: ' "$(text error エラー)" >&2; text "$@" >&2; exit 1; }
have() { command -v -- "$1" >/dev/null 2>&1; }

usage() {
    text "Usage: mikudancestudio.sh [options] [model / project files...]

  --renderer dx9|dx11|dx12  graphics API for this start (default: the program's setting)
  --desktop WIDTHxHEIGHT    run inside one window of this size (Wine virtual desktop)
  --setup                   prepare the Wine prefix again, then stop
  --check                   check this computer without changing anything
  --help

Environment:
  WINE                      wine command (default: wine)
  MIKUDANCESTUDIO_EXE       path of MikuDanceStudio-DirectX-Extensions.exe
  MIKUDANCESTUDIO_PREFIX    Wine prefix to use
  MIKUDANCESTUDIO_DLL_DIR   folder with your own d3dx9_43.dll, d3dcompiler_43.dll and
                            d3dcompiler_47.dll (64-bit); winetricks is not used then
  MIKUDANCESTUDIO_FFMPEG    ffmpeg command for MP4 output" \
"使い方: mikudancestudio.sh [オプション] [モデル / プロジェクトのファイル...]

  --renderer dx9|dx11|dx12  今回の起動で使う描画API（省略時は本体の設定）
  --desktop 幅x高さ         指定した大きさの 1 つのウィンドウの中で動かす（Wine の仮想デスクトップ）
  --setup                   Wine の環境を準備し直して終了する
  --check                   何も変更せずに、このパソコンで動くか確認する
  --help

環境変数:
  WINE                      wine コマンド（省略時: wine）
  MIKUDANCESTUDIO_EXE       MikuDanceStudio-DirectX-Extensions.exe の場所
  MIKUDANCESTUDIO_PREFIX    使用する Wine prefix
  MIKUDANCESTUDIO_DLL_DIR   自分で用意した d3dx9_43.dll、d3dcompiler_43.dll、
                            d3dcompiler_47.dll（64ビット版）のフォルダー。指定すると winetricks を使わない
  MIKUDANCESTUDIO_FFMPEG    MP4 出力に使う ffmpeg コマンド"
}

renderer='' desktop='' action=run
files=()
while [ $# -gt 0 ]; do
    case $1 in
    --renderer | --desktop)
        [ $# -ge 2 ] || die "$1 needs a value" "$1 には値が必要です"
        if [ "$1" = --renderer ]; then renderer=$2; else desktop=$2; fi
        shift
        ;;
    --setup) action=setup ;;
    --check) action=check ;;
    -h | --help) usage; exit 0 ;;
    --) shift; files+=("$@"); break ;;
    -*) die "unknown option: $1" "不明なオプションです: $1" ;;
    *) files+=("$1") ;;
    esac
    shift
done
case $renderer in '' | dx9 | dx11 | dx12) ;; *) die "--renderer must be dx9, dx11 or dx12" "--renderer には dx9、dx11、dx12 のどれかを指定してください" ;; esac
[[ -z $desktop || $desktop =~ ^[0-9]+x[0-9]+$ ]] || die "--desktop must look like 1600x900" "--desktop は 1600x900 のように指定してください"

exe=${MIKUDANCESTUDIO_EXE:-}
if [ -z "$exe" ]; then
    for candidate in "$here" "$here/.." "$here/../out/ci/build/Release" "$here/../build/Release"; do
        if [ -f "$candidate/MikuDanceStudio-DirectX-Extensions.exe" ]; then
            exe=$candidate/MikuDanceStudio-DirectX-Extensions.exe
            break
        fi
    done
fi

# ---- checks ------------------------------------------------------------------

problems=0
problem() { problems=$((problems + 1)); printf 'x ' >&2; text "$@" >&2; }

check() {
    [ -n "$exe" ] && [ -f "$exe" ] ||
        problem "MikuDanceStudio-DirectX-Extensions.exe was not found. Put this script next to it, or set MIKUDANCESTUDIO_EXE." \
            "MikuDanceStudio-DirectX-Extensions.exe が見つかりません。このスクリプトを同じフォルダーに置くか、MIKUDANCESTUDIO_EXE で指定してください。"
    [ "$(uname -m)" = x86_64 ] ||
        problem "a 64-bit x86 computer is required" "64ビットの x86 パソコンが必要です"
    if ! have "$WINE"; then
        problem "Wine is not installed. Install Wine $MIN_WINE or later (https://gitlab.winehq.org/wine/wine/-/wikis/Download)." \
            "Wine が入っていません。Wine $MIN_WINE 以降を入れてください（https://gitlab.winehq.org/wine/wine/-/wikis/Download）。"
    else
        local version major
        version=$("$WINE" --version 2>/dev/null | head -n 1 || true)
        major=${version#wine-}
        major=${major%%[!0-9]*}
        if [ -z "$major" ] || [ "$major" -lt "$MIN_WINE" ]; then
            problem "${version:-this Wine} is too old: the DX11 / DX12 viewport stays empty. Wine $MIN_WINE or later is required (https://gitlab.winehq.org/wine/wine/-/wikis/Download)." \
                "${version:-この Wine} は古いため、DX11 / DX12 の画面が表示されません。Wine $MIN_WINE 以降が必要です（https://gitlab.winehq.org/wine/wine/-/wikis/Download）。"
        fi
    fi
    if have vulkaninfo; then
        local devices
        if ! devices=$(vulkaninfo --summary 2>/dev/null); then
            problem "Vulkan does not work. Install the Vulkan driver of your graphics card." \
                "Vulkan が動きません。グラフィックボードの Vulkan ドライバーを入れてください。"
        elif [[ $devices != *TYPE_*_GPU* ]]; then
            warn "Vulkan only has a software driver, so drawing will be very slow." \
                "Vulkan がソフトウェア描画しか見つけていないため、描画がとても遅くなります。"
        fi
    fi
    local locales
    locales=$(locale -a 2>/dev/null || true)
    grep -qi '^ja_JP\.utf-\?8$' <<<"$locales" ||
        problem "the locale ja_JP.UTF-8 is missing; Japanese bone and file names need it. Debian / Ubuntu: sudo locale-gen ja_JP.UTF-8. Arch: enable it in /etc/locale.gen and run locale-gen. Fedora: sudo dnf install glibc-langpack-ja" \
            "ロケール ja_JP.UTF-8 がありません。日本語のボーン名やファイル名に必要です。Debian / Ubuntu: sudo locale-gen ja_JP.UTF-8。Arch: /etc/locale.gen で有効にして locale-gen。Fedora: sudo dnf install glibc-langpack-ja"
    [ -n "$(japanese_font)" ] ||
        warn "no Japanese font was found (for example Noto Sans CJK JP)" \
            "日本語フォントが見つかりません（例: Noto Sans CJK JP）"
    have "${MIKUDANCESTUDIO_FFMPEG:-ffmpeg}" ||
        warn "ffmpeg is not installed, so MP4 output is not available" "ffmpeg がないため、MP4 出力は使えません"
}

check_setup_tools() {
    local tool tools=(curl tar gzip zstd sha256sum)
    [ -n "${MIKUDANCESTUDIO_DLL_DIR:-}" ] || tools+=(winetricks cabextract)
    for tool in "${tools[@]}"; do
        have "$tool" || problem "$tool is required for the first start. Install the package of that name." \
            "初回の準備に $tool が必要です。パッケージを入れてください。"
    done
}

japanese_font() { # [spacing]: an installed family that covers Japanese
    have fc-list || return 0
    [ -n "$(fc-list :lang=ja family 2>/dev/null | head -n 1)" ] || return 0
    fc-match -f '%{family[0]}' "${1:-sans}:lang=ja" 2>/dev/null
}

# ---- first start -------------------------------------------------------------

run_wine() {
    env WINEPREFIX="$prefix" WINEDEBUG="${WINEDEBUG:--all}" LC_ALL=ja_JP.UTF-8 \
        WINEDLLOVERRIDES="mscoree,mshtml=;winemenubuilder.exe=d${OVERRIDES:-}" "$WINE" "$@"
}

fetch() { # url sha256 -> path in the cache
    local file=$cache/${1##*/}
    if ! [ -f "$file" ] || ! printf '%s  %s\n' "$2" "$file" | sha256sum --check --status; then
        say "downloading ${1##*/}" "${1##*/} をダウンロードしています"
        curl --fail --location --silent --show-error --output "$file.part" "$1" ||
            die "the download failed: $1" "ダウンロードに失敗しました: $1"
        printf '%s  %s\n' "$2" "$file.part" | sha256sum --check --status ||
            die "the downloaded file is damaged: $1" "ダウンロードしたファイルが正しくありません: $1"
        mv -- "$file.part" "$file"
    fi
    printf '%s\n' "$file"
}

setup() {
    local system32=$prefix/drive_c/windows/system32 archive dll
    check_setup_tools
    [ "$problems" = 0 ] || exit 1
    say "Preparing the Wine environment. This happens once and takes a few minutes." \
        "Wine の環境を準備しています。初回だけの作業で、数分かかります。"
    mkdir -p -- "$cache" "$(dirname -- "$prefix")"
    run_wine wineboot --init >/dev/null 2>&1 ||
        die "Wine could not create its prefix: $prefix" "Wine の環境を作成できませんでした: $prefix"
    [ -d "$system32" ] || die "Wine could not create its prefix: $prefix" "Wine の環境を作成できませんでした: $prefix"

    archive=$(fetch "https://github.com/doitsujin/dxvk/releases/download/v$DXVK_VERSION/dxvk-$DXVK_VERSION.tar.gz" "$DXVK_SHA256")
    for dll in d3d9 d3d10core d3d11 dxgi; do
        tar -xzOf "$archive" "dxvk-$DXVK_VERSION/x64/$dll.dll" >"$cache/$dll.dll"
        install -m 644 -- "$cache/$dll.dll" "$system32/$dll.dll"
    done
    archive=$(fetch "https://github.com/HansKristian-Work/vkd3d-proton/releases/download/v$VKD3D_VERSION/vkd3d-proton-$VKD3D_VERSION.tar.zst" "$VKD3D_SHA256")
    for dll in d3d12 d3d12core; do
        zstd -dcq -- "$archive" | tar -xOf - "vkd3d-proton-$VKD3D_VERSION/x64/$dll.dll" >"$cache/$dll.dll"
        install -m 644 -- "$cache/$dll.dll" "$system32/$dll.dll"
    done

    # Microsoft's shader compiler and D3DX: Wine's own versions cannot compile
    # the effects of MMD.  winetricks fetches them; they are not redistributed here.
    if [ -n "${MIKUDANCESTUDIO_DLL_DIR:-}" ]; then
        for dll in d3dx9_43 d3dcompiler_43 d3dcompiler_47; do
            [ -f "$MIKUDANCESTUDIO_DLL_DIR/$dll.dll" ] ||
                die "$MIKUDANCESTUDIO_DLL_DIR/$dll.dll was not found" "$MIKUDANCESTUDIO_DLL_DIR/$dll.dll がありません"
            install -m 644 -- "$MIKUDANCESTUDIO_DLL_DIR/$dll.dll" "$system32/$dll.dll"
        done
    else
        say "winetricks is installing the DirectX components of Microsoft" \
            "winetricks で Microsoft の DirectX 部品を入れています"
        env WINEPREFIX="$prefix" WINE="$(command -v -- "$WINE")" WINEDEBUG=-all \
            WINEDLLOVERRIDES="mscoree,mshtml=;winemenubuilder.exe=d" \
            winetricks -q d3dx9_43 d3dcompiler_43 d3dcompiler_47 >"$cache/winetricks.log" 2>&1 ||
            die "winetricks failed, see $cache/winetricks.log" "winetricks が失敗しました。$cache/winetricks.log を確認してください"
    fi

    fonts
    printf '%s\n' "$SETUP_VERSION" >"$prefix/.mikudancestudio"
    say "The preparation is complete." "準備が終わりました。"
}

fonts() { # let installed Japanese fonts stand in for those of Windows
    local proportional fixed name
    proportional=$(japanese_font sans)
    fixed=$(japanese_font monospace)
    # Fonts as wide as MS Gothic fit the labels best.
    for name in IPA Takao; do
        if [ -n "$(fc-list "${name}PGothic" family 2>/dev/null)" ]; then
            proportional=${name}PGothic
            fixed=${name}Gothic
            break
        fi
    done
    [ -n "$proportional" ] || return 0
    {
        printf 'Windows Registry Editor Version 5.00\n\n[HKEY_CURRENT_USER\\Software\\Wine\\Fonts\\Replacements]\n'
        printf '"MS Gothic"="%s"\n' "${fixed:-$proportional}"
        for name in "MS PGothic" "MS UI Gothic" "MS Shell Dlg" "MS Shell Dlg 2" Tahoma "Segoe UI" Meiryo "Meiryo UI" \
            "Yu Gothic" "Yu Gothic UI"; do
            printf '"%s"="%s"\n' "$name" "$proportional"
        done
    } | iconv -f UTF-8 -t UTF-16LE | { printf '\377\376'; cat; } >"$prefix/drive_c/mikudancestudio-fonts.reg"
    run_wine regedit /S 'C:\mikudancestudio-fonts.reg' >/dev/null 2>&1 ||
        warn "the fonts could not be registered" "フォントを登録できませんでした"
}

# ---- start -------------------------------------------------------------------

check
if [ "$action" = check ]; then
    [ "$(cat -- "$prefix/.mikudancestudio" 2>/dev/null)" = "$SETUP_VERSION" ] || check_setup_tools
    [ "$problems" = 0 ] || exit 1
    text "This computer can run MikuDanceStudio." "このパソコンで MikuDanceStudio を動かせます。"
    exit 0
fi
[ "$problems" = 0 ] || exit 1
if [ "$action" = setup ] || [ "$(cat -- "$prefix/.mikudancestudio" 2>/dev/null)" != "$SETUP_VERSION" ]; then
    setup
fi
[ "$action" = run ] || exit 0

arguments=()
for file in ${files[@]+"${files[@]}"}; do
    [ -e "$file" ] || die "$file was not found" "$file がありません"
    arguments+=("$(run_wine winepath -w "$(readlink -f -- "$file")" 2>/dev/null | tr -d '\r')")
done
if [ -n "$renderer" ]; then
    export MIKUDANCESTUDIO_RENDERER=$renderer
fi
if have "${MIKUDANCESTUDIO_FFMPEG:-ffmpeg}"; then
    MIKUDANCESTUDIO_FFMPEG=$(command -v -- "${MIKUDANCESTUDIO_FFMPEG:-ffmpeg}")
    export MIKUDANCESTUDIO_FFMPEG
fi
export DXVK_LOG_LEVEL=${DXVK_LOG_LEVEL:-none} VKD3D_DEBUG=${VKD3D_DEBUG:-none}
OVERRIDES=';d3d9,d3d10core,d3d11,dxgi,d3d12,d3d12core,d3dx9_43,d3dcompiler_43,d3dcompiler_47=n,b'
cd -- "$(dirname -- "$exe")"
command=("./$(basename -- "$exe")" ${arguments[@]+"${arguments[@]}"})
if [ -n "$desktop" ]; then
    command=(explorer "/desktop=MikuDanceStudio,$desktop" "$(run_wine winepath -w "$PWD/$(basename -- "$exe")" 2>/dev/null | tr -d '\r')"
        ${arguments[@]+"${arguments[@]}"})
fi
run_wine "${command[@]}"
