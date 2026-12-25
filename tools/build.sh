#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds PC5 (PPSA11018) from source: prospero-win at its v0.2.0 release with this repo's
# patch and title/, its Wine, RADV and Mesa Zink for the console, VKD3D-Proton, and the app.
#
#   tools/build.sh [PIECE...]      build these pieces, in the order below (default: all)
#   tools/build.sh pair            verify and replace the Debug and Release ZIPs together
#   tools/build.sh key PIECE...    each piece's key: a fingerprint of all it is built from
#   tools/build.sh paths PIECE...  what each piece leaves for the pieces after it
#   tools/build.sh work PIECE...   what a piece keeps to build again in less time
#   tools/build.sh ci              every piece's key and paths, for GitHub's build ($GITHUB_OUTPUT)
#   tools/build.sh toolchain       a fingerprint of the compilers installed here
#
# The pieces, in order. Each fetches what it is built from, so any one runs on its own once
# the pieces it uses are there, and one whose key is the same as when it was built here is
# skipped.
#   sources   every project and archive the app is built from, fetched in parallel (what
#             bundle archives)
#   title     the PS5 payload SDK, the Lapy helper for PPSA11018, mbedTLS for the console,
#             the eboot with PC5 in it
#   radv      RADV, the console's Vulkan driver (PS5_Vulkan, PS5_Mesa with patches/radv)
#   tools     Wine's own tools for this computer (winebuild, widl, winegcc and the rest),
#             which the PS5 Wine is built with: minutes, where the whole of hostwine is the
#             longest piece
#   hostwine  Wine's Windows side, built for this computer: the PE modules the console runs
#             (every DLL, 32- and 64-bit), its NLS files, and the Wine that makes PC5's empty
#             Windows template; the 32-bit CPUs' Windows halves (wowprospero.dll, wow64native.dll)
#   wineps5   Wine's PS5 side (PRX modules), with FFmpeg and FreeType; the native WoW64 CPU's
#             PS5 module (uses radv and tools)
#   dxvk      DXVK 2.6.2-prospero3 with patches/dxvk, 64- and 32-bit, for the Windows template
#   vkd3d     VKD3D-Proton 3.0.1 with patches/vkd3d-proton, 64- and 32-bit, for the Windows template
#   zink      Mesa's WGL/Zink with patches/zink, OpenGL for the games that draw with it
#   package   prospero-win's tools/package_release.sh, with Zink (uses title and the pieces above)
#   app       release/PPSA11018/ (art, fonts, the Windows template), release/PPSA11018.zip and
#             Wine Mono's source archive beside it
#   bundle    release/PPSA11018-sources.tar.xz: the source of everything in the app, at the
#             commits it was built from (the GPL and LGPL ask for it beside the binaries)
#
# PC5_RELEASE=DIR puts the app there instead of release/ (on a shared build machine, say
# /mnt/media/builder/releases/PC5); PC5_BUILD_DIR=DIR builds there instead of .build/.
# PC5_ZINK_JOBS sets Zink's jobs (default 2).
# PC5_TRACE=1 builds the tracing variant. Release is the default.
#
# On Debian 13 or Ubuntu 24.04 (x86-64) with tools/packages.txt installed it runs here, as
# root or a user who can write the repo; anywhere else it runs itself inside
# tools/Dockerfile's image (Docker needed), the image GitHub's build runs in. Each piece
# writes its log to .build/logs/<piece>.log and prints one line.
set -euo pipefail
here=$(realpath -- "$(dirname -- "$0")/..")
release=$(realpath -m -- "${PC5_RELEASE:-$here/release}")
B=$(realpath -m -- "${PC5_BUILD_DIR:-$here/.build}")
export PC5_TRACE=${PC5_TRACE:-0}
# The retail package never enables instrumentation through the environment.
export PC5_TELEMETRY=$PC5_TRACE
case "$PC5_TRACE" in
    0|1) ;;
    *) echo "PC5_TRACE must be 0 or 1" >&2; exit 2 ;;
esac

# ---- the projects, each at a fixed commit ------------------------------------------
PW_URL=https://github.com/mpereiraesaa/prospero-win.git
PW_COMMIT=644e32e400c555e340d507383398c5d21b39b0b0        # v0.2.0 (2026-10-10)
VULKAN_URL=https://github.com/mpereiraesaa/PS5_Vulkan.git
VULKAN_COMMIT=8aee3afb37bcfad06f0c7d263b901040f08ebbd0    # RADV from PS5_Mesa 01d7057
MESA_URL=https://github.com/mpereiraesaa/PS5_Mesa.git
SDK_FORK_URL=https://github.com/mihawk-99/PS5_PayloadSDK.git
BOILERPLATE_URL=https://github.com/mpereiraesaa/ps5-native-app-boilerplate.git
LAPY_URL=https://github.com/mpereiraesaa/PS5-Lapy-JB-Daemon.git
LAPY_COMMIT=b48b7d7236eca25c7b9dfd6c040c763ae05dde80      # v0.3.2-experimental
WINE_URL=https://github.com/wine-mirror/wine.git
# Read from the pinned projects themselves, after prospero-win is fetched: Wine
# (build_wine_ps5.sh), the title's boilerplate (build_native.sh), the PRX
# boilerplate (build_wine_ps5.sh), PS5_Mesa for RADV (build-radv.sh) and for Zink
# (build_mesa_zink.sh, with its llvm-mingw), the SDK fork (setup-native-dependencies.sh).
VKD3D_VERSION=3.0.1                                       # needs DXVK 2.1's dxgi or newer (its CHANGELOG)
MBEDTLS_VERSION=3.6.7                                     # LTS: the covers' HTTPS
# Wine Mono, .NET Framework for the games: the version and SHA-256 Wine's appwiz.cpl names
# (dlls/appwiz.cpl/addons.c, MONO_VERSION and MONO_SHA), from its release on GitHub.
MONO_VERSION=11.3.0
MONO_URL=https://github.com/madewokherd/wine-mono/releases/download/wine-mono-$MONO_VERSION/wine-mono-$MONO_VERSION-x86.msi
MONO_SHA256=df2dfc1665c2511882e7cabd56eafd0c0a3d94e5a7e86f969277f6c189d418d3
MONO_SOURCE_URL=https://github.com/madewokherd/wine-mono/releases/download/wine-mono-$MONO_VERSION/wine-mono-$MONO_VERSION-src.tar.xz
MONO_SOURCE_SHA256=9f4f03285fbeed484980efbb1eba1c19069244aea401d2ff1585e3990782edf7
MONO_COPYING_URL=https://raw.githubusercontent.com/madewokherd/wine-mono/wine-mono-$MONO_VERSION/COPYING
MONO_COPYING_SHA256=0265443ffc97c9450dbcf402c2430bf9fe87d7a6c92d5d7684fcecfe749bf75d
# Fonts in Wine's own fonts folder, which every game finds: Liberation 2.1.5 (Arial, Times New
# Roman and Courier New's metrics) as Ubuntu 24.04 packages it, and Droid Sans Fallback
# (Chinese, Japanese and Korean) from Android 7.1.2. make-prefix.py names them for Windows.
LIBERATION_VERSION=2.1.5
LIBERATION_URL=https://archive.ubuntu.com/ubuntu/pool/main/f/fonts-liberation/fonts-liberation_$LIBERATION_VERSION-3_all.deb
LIBERATION_SHA256=065c2ab1abc9108b17d401016dc594b79750904390f095845c93bb06e1153acc
LIBERATION_LICENSE_URL=https://raw.githubusercontent.com/liberationfonts/liberation-fonts/$LIBERATION_VERSION/LICENSE
LIBERATION_LICENSE_SHA256=93fed46019c38bbe566b479d22148e2e8a1e85ada614accb0211c37b2c61c19b
DROID_FALLBACK_URL=https://raw.githubusercontent.com/aosp-mirror/platform_frameworks_base/android-7.1.2_r39/data/fonts/DroidSansFallbackFull.ttf
DROID_FALLBACK_SHA256=acb6440a713d880a13a21b468ba7cd43f5a2b2934972e51be791c880730777b8
DROID_FALLBACK_NOTICE_URL=https://raw.githubusercontent.com/aosp-mirror/platform_frameworks_base/android-7.1.2_r39/data/fonts/NOTICE
DROID_FALLBACK_NOTICE_SHA256=38751245389e1e23f73e6f5384b5cbe7fa972cc4410c5adc9c04b082a0b9561a
# PC5's own text in Korean (pc5/fonts-ko.bin, tools/make-font.py): Droid Sans Fallback has no
# Hangul, so Noto Sans KR 2.004 (SIL OFL 1.1), the subset OTFs of Noto CJK's release, regular and
# bold (4.6 and 4.8 MB, read at build time only: the app gets the letters its ko.po uses).
NOTO_KR_URL=https://raw.githubusercontent.com/notofonts/noto-cjk/Sans2.004
NOTO_KR_REGULAR_SHA256=69975a0ac8472717870aefeab0a4d52739308d90856b9955313b2ad5e0148d68
NOTO_KR_BOLD_SHA256=5a6ceb287ed2fc6cfc6213144ebea68cbd94b20fc9eb873d8486493bf02d9bda
NOTO_KR_LICENSE_SHA256=6a73f9541c2de74158c0e7cf6b0a58ef774f5a780bf191f2d7ec9cc53efe2bf2
MBEDTLS_URL=https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-$MBEDTLS_VERSION/mbedtls-$MBEDTLS_VERSION.tar.bz2
MBEDTLS_SHA256=a7e8bcbec0e6f761b4af24f25677626b35f762f68eef79c08677a363212d11f6
# DXVK: the release prospero-win's pw_install.py pins (2.6.2-prospero3, since prospero-win
# df9802f: prospero2 with Direct3D 9 texture packs, d3d9.texturePack and d3d9.textureDump, and
# the HUD's "menu" item), built here with patches/dxvk; app/pc5/dxvk.txt names the result, and
# PC5 gives installed games its DLLs.
DXVK_URL=https://github.com/mpereiraesaa/dxvk.git
DXVK_COMMIT=4228f2e06b410df7ea3f552f07c2fd7c9d368df6      # tag v2.6.2-prospero3
DXVK_NAME=2.6.2-prospero3-pc5.1
# OpenAL Soft (LGPL 2.0 or later), built with DXVK (piece dxvk) as OpenAL32.dll for the
# template's system32 and syswow64: Wine no longer has an openal32 of its own, and a game
# made for OpenAL that doesn't bring the DLL crashed (Mini Ninjas, #533). It plays through
# Wine's WASAPI.
OPENAL_URL=https://github.com/kcat/openal-soft.git
OPENAL_COMMIT=dc7d7054a5b4f3bec1dc23a42fd616a0847af948    # tag 1.24.3
# gbe_fork, a Steamworks emulator (LGPL 3.0), its release build unchanged: PC5 puts its
# steam_api.dll or steam_api64.dll in place of Valve's in a game that has it
# (title/pc5_steam.c). The DLLs are pinned by SHA-256 too; its source, at the release's
# commit, goes in the source bundle.
GBE_RELEASE=release-2026_09_27
GBE_URL=https://github.com/Detanup01/gbe_fork/releases/download/$GBE_RELEASE/emu-win-release-vs22.7z
GBE_SHA256=300186c34f49a9ea75b33ce2af299267cc1dad0225cf45e81a229578d4e11c85
GBE_DLL64_SHA256=70d9826a402d3a78b0c07e9f7ea7c6832468a1113013f31ea570fccaa5445ea9
GBE_DLL32_SHA256=cae4372bceda997d6c73cebc1c14eb27d39b74a7999d8f28384bdfd8d746a79c
GBE_SOURCE_URL=https://github.com/Detanup01/gbe_fork.git
GBE_COMMIT=7103add7ca6ef3ef8353279219880068f2494fc8       # tag release-2026_09_27
GBE_LICENSE_URL=https://raw.githubusercontent.com/Detanup01/gbe_fork/$GBE_COMMIT/LICENSE
GBE_LICENSE_SHA256=e3a994d82e644b03a792a930f574002658412f62407f5fee083f2555c5f23118
# The PS5 Forwarder Format: the home screen tiles' program (template/) and psfwd, which
# title/third_party/psfwd holds unchanged.
FORWARDER_URL=https://github.com/heydemoura/ps5-forwarder-format.git
FORWARDER_COMMIT=22e8762ad7dbd01e18bd8c0e95f86461fdf8aaf4
# Project Nayuki's QR Code generator (C): Report on GitHub's codes, which
# title/third_party/qrcodegen holds unchanged.
QRCODEGEN_URL=https://github.com/nayuki/QR-Code-generator.git
QRCODEGEN_COMMIT=3c6d0b3cefb4e049dc337e82237c9644399716a8
VKD3D_SOURCE_URL=https://github.com/HansKristian-Work/vkd3d-proton.git
VKD3D_SOURCE_COMMIT=3b10bd7a7ec6a7347e616cf8bea59333afec2255   # tag v3.0.1, the release's build
# Built here with patches/vkd3d-proton (piece vkd3d); app/pc5/dxvk.txt names the result with
# DXVK's, and PC5 gives installed games its DLLs when the name changes.
VKD3D_NAME=3.0.1-pc5.4

TITLE=PPSA11018
STEPS="sources title radv tools hostwine wineps5 dxvk vkd3d zink package app bundle"
# The pieces with a key: built again only when it changes. GitHub's build keeps what each
# leaves (paths) under its key, and builds only the pieces whose key it hasn't kept.
KEYED="title radv tools hostwine wineps5 dxvk vkd3d zink"
COMMANDS="pair key paths work ci toolchain"

# ---- here on Debian 13 or Ubuntu 24.04, else in the build image ----------------------
supported() {
    local id version
    id=$(. /etc/os-release 2>/dev/null && echo "$ID") version=$(. /etc/os-release 2>/dev/null && echo "$VERSION_ID")
    [[ $(uname -m) == x86_64 && ( ($id == debian && $version == 13) || ($id == ubuntu && $version == 24.04) ) ]]
}
if [[ -z ${PC5_IN_IMAGE:-} ]] && ! supported; then
    command -v docker >/dev/null || { echo "build.sh: this is neither Debian 13 nor Ubuntu 24.04 (x86-64), and there is no Docker" >&2; exit 2; }
    mkdir -p "$B" "$release"
    docker build -q -t pc5-build "$here/tools" >/dev/null
    exec docker run --rm -v "$here:/PC5" -v "$release:$release" -v "$B:$B" -w /PC5 -e PC5_IN_IMAGE=1 \
        -e PC5_RELEASE="$release" -e PC5_BUILD_DIR="$B" -e PC5_TRACE -e PC5_ZINK_JOBS="${PC5_ZINK_JOBS:-2}" pc5-build tools/build.sh "$@"
fi

export LC_ALL=C TZ=UTC
# The time every build says it was made at (2026-10-22, tools/make-app.py's STAMP), so two
# builds of one commit give the same files: strip and the linkers date the PE modules with
# it, tools/make-prefix.py the Windows template's registry. An update downloads only the
# files that changed (tools/make-update.py).
export SOURCE_DATE_EPOCH=1792627200
PW=$B/prospero-win
jobs=$(nproc)
mkdir -p "$B/logs" "$B/downloads" "$B/stamps"
pin() { sed -n "s/^$2=\\([0-9a-f]\\{40\\}\\).*/\\1/p" "$1" | head -1; }
value() { sed -n "s/^$2=\\([^ ]*\\).*/\\1/p" "$1" | head -1; }
wine_commit() { sed -n 's/^WINE_COMMIT=//p' "$PW/tools/build_wine_ps5.sh"; }

# A clone of url in dir at commit (only that commit is fetched).
fetch() { # dir url commit
    [[ -d $1/.git ]] || git init -q "$1"
    if ! git -C "$1" cat-file -e "$3^{commit}" 2>/dev/null; then
        git -C "$1" fetch -q --depth 1 "$2" "$3" || git -C "$1" fetch -q "$2"
    fi
    git -C "$1" -c advice.detachedHead=false checkout -q --force "$3"
}
# A file downloaded once and checked against its SHA-256.
download() { # file url sha256
    if [[ ! -f $1 ]] || ! echo "$3  $1" | sha256sum --check --status; then
        curl -fsSL --retry 3 -o "$1.part" "$2"
        echo "$3  $1.part" | sha256sum --check --status || { echo "$2 does not match its pinned SHA-256" >&2; rm -f "$1.part"; return 1; }
        mv "$1.part" "$1"
    fi
}
# Functions run at once, each in the background with a log of its own; fails when one did.
parallel() { # function...
    local f i status=0 pids=()
    for f; do
        ( set -euo pipefail; "$f" ) > "$B/logs/fetch-$f.log" 2>&1 &
        pids+=($!)
    done
    for i in "${!pids[@]}"; do
        if ! wait "${pids[$i]}"; then
            status=1
            echo "${*:i+1:1} failed, the end of .build/logs/fetch-${*:i+1:1}.log:"
            tail -20 "$B/logs/fetch-${*:i+1:1}.log"
        fi
    done
    return $status
}

# ---- the sources, each fetched by the pieces built from it ---------------------------

# prospero-win v0.2.0 + patches/prospero-win + title/: committed with fixed names and dates,
# so the same repo gives the same prospero-win commit (SOURCES.txt names it). Made again only
# when one of them changed or the tree was.
src_pw() {
    local id=(-c user.name="PC5 build" -c user.email="pc5@invalid") made want
    want=$(cd "$here" && { echo "$PW_COMMIT" pw-series-v2
        sha256sum patches/prospero-win/*.patch tools/pc5-lsfg/{pc5_lsfg_pack.h,resolve.comp,build-resolve.py} title/pc5*.c title/pc5*.h title/child/*.c title/third_party/stb_image.h \
            title/third_party/stb_image_write.h title/third_party/dr_mp3.h $(find title/third_party/psfwd title/third_party/qrcodegen title/third_party/lzma title/third_party/zstd -type f | sort)
    } | sha256sum | cut -c1-64)
    made=$(git -C "$PW" rev-parse -q --verify HEAD 2>/dev/null || true)
    if [[ -n $made && $(cat "$B/stamps/prospero-win" 2>/dev/null) == "$want $made" ]] && git -C "$PW" diff --quiet HEAD; then
        return 0
    fi
    fetch "$PW" "$PW_URL" "$PW_COMMIT" || return 1
    git -C "$PW" reset -q --hard "$PW_COMMIT" || return 1
    git -C "$PW" clean -q -fd || return 1
    git -C "$PW" "${id[@]}" am -q --committer-date-is-author-date "$here"/patches/prospero-win/*.patch || return 1
    cp "$here"/title/pc5*.c "$here"/title/pc5*.h "$PW/native/"
    cp "$here/tools/pc5-lsfg/pc5_lsfg_pack.h" "$PW/wine/ps5/"
    python3 "$here/tools/pc5-lsfg/build-resolve.py" "$PW/wine/ps5/pc5_lsfg_resolve.h"
    git -C "$PW" add wine/ps5/pc5_lsfg_pack.h wine/ps5/pc5_lsfg_resolve.h
    mkdir -p "$PW/native/child"
    cp "$here"/title/child/*.c "$PW/native/child/"   # pc5child.elf's, not the eboot's
    mkdir -p "$PW/native/third_party"
    cp "$here/title/third_party/stb_image.h" "$here/title/third_party/stb_image_write.h" "$here/title/third_party/dr_mp3.h" "$PW/native/third_party/"
    cp -r "$here/title/third_party/psfwd" "$here/title/third_party/qrcodegen" "$here/title/third_party/lzma" "$here/title/third_party/zstd" "$PW/native/third_party/"
    git -C "$PW" add native/pc5* native/child native/third_party
    GIT_AUTHOR_DATE="2026-10-22T17:00:00+0100" GIT_COMMITTER_DATE="2026-10-22T17:00:00+0100" \
        git -C "$PW" "${id[@]}" commit -q -m "PC5: its screens (title/ of the PC5 repo)"
    git -C "$PW" log --oneline -3
    echo "$want $(git -C "$PW" rev-parse HEAD)" > "$B/stamps/prospero-win"
}
src_wine() { fetch "$PW/.deps/wine/source" "$WINE_URL" "$(wine_commit)"; }
# FFmpeg for the games' videos and sound (winedmo.prx, winegstreamer.prx).
src_ffmpeg() {
    fetch "$PW/.deps/ffmpeg/source" "$(value "$PW/tools/build_ffmpeg_ps5.sh" FFMPEG_URL)" \
        "$(pin "$PW/tools/build_ffmpeg_ps5.sh" FFMPEG_COMMIT)"
}
# ps5-framegen's interpolator, linked into libvulkan.prx for Frame generation.
src_framegen() {
    fetch "$B/ps5-framegen" "$(value "$PW/tools/link_radv_prx.sh" FRAMEGEN_URL)" "$(pin "$PW/tools/link_radv_prx.sh" FRAMEGEN_COMMIT)"
}
src_foundation() { fetch "$PW/.deps/ps5-native-app-boilerplate" "$BOILERPLATE_URL" "$(pin "$PW/tools/build_native.sh" pin)"; }
src_prxfoundation() { fetch "$B/prx-foundation" "$BOILERPLATE_URL" "$(pin "$PW/tools/build_wine_ps5.sh" MODULE_EXPORTS_COMMIT)"; }
src_vulkan() {
    fetch "$B/PS5_Vulkan" "$VULKAN_URL" "$VULKAN_COMMIT"
    fetch "$B/PS5_Mesa" "$MESA_URL" "$(pin "$B/PS5_Vulkan/tools/build-radv.sh" mesa_revision)"
    fetch "$B/PS5_PayloadSDK" "$SDK_FORK_URL" "$(pin "$B/PS5_Vulkan/tools/setup-native-dependencies.sh" sdk_revision)"
}
src_lapy() { fetch "$B/lapy" "$LAPY_URL" "$LAPY_COMMIT"; }
# A project at a commit with PC5's patches on it, committed with fixed names and dates, with
# its submodules: made again only when the commit or the patches changed, or the tree did.
patched() { # dir url commit patches-dir
    local id=(-c user.name="PC5 build" -c user.email="pc5@invalid") made want stamp
    stamp=$B/stamps/$(basename "$1")
    want=$( { echo "$3"; cat "$4"/*.patch; } | sha256sum | cut -c1-64)
    made=$(git -C "$1" rev-parse -q --verify HEAD 2>/dev/null || true)
    if [[ -n $made && $(cat "$stamp" 2>/dev/null) == "$want $made" ]] && git -C "$1" diff --quiet HEAD; then
        return 0
    fi
    fetch "$1" "$2" "$3"
    git -C "$1" reset -q --hard "$3"
    git -C "$1" clean -q -fdx
    git -C "$1" submodule -q update --init --recursive
    git -C "$1" "${id[@]}" am -q --committer-date-is-author-date "$4"/*.patch
    echo "$want $(git -C "$1" rev-parse HEAD)" > "$stamp"
}
src_dxvk() { patched "$B/dxvk-source" "$DXVK_URL" "$DXVK_COMMIT" "$here/patches/dxvk"; }
src_openal() { fetch "$B/openal-soft" "$OPENAL_URL" "$OPENAL_COMMIT"; }
src_vkd3d() {
    patched "$B/vkd3d-proton-source" "$VKD3D_SOURCE_URL" "$VKD3D_SOURCE_COMMIT" "$here/patches/vkd3d-proton"
    local id=(-c user.name="PC5 build" -c user.email="pc5@invalid") sub=$B/vkd3d-proton-source/subprojects/dxil-spirv stamp=$B/stamps/dxil-spirv want made
    if compgen -G "$here/patches/dxil-spirv/*.patch" > /dev/null; then
        want=$(cat "$here"/patches/dxil-spirv/*.patch | sha256sum | cut -c1-64)
        made=$(git -C "$sub" rev-parse -q --verify HEAD 2>/dev/null || true)
        if [[ -z $made || $(cat "$stamp" 2>/dev/null) != "$want $made" ]] || ! git -C "$sub" diff --quiet HEAD; then
            git -C "$B/vkd3d-proton-source" submodule -q update --init --force subprojects/dxil-spirv
            git -C "$sub" "${id[@]}" am -q --committer-date-is-author-date "$here"/patches/dxil-spirv/*.patch
            echo "$want $(git -C "$sub" rev-parse HEAD)" > "$stamp"
        fi
    fi
}
# The home screen tiles: psfwd in title/third_party must be the format's own, unchanged.
src_forwarder() {
    local pair
    fetch "$B/ps5-forwarder-format" "$FORWARDER_URL" "$FORWARDER_COMMIT"
    for pair in src/psfwd.c:psfwd.c include/psfwd.h:psfwd.h LICENSE:LICENSE; do
        cmp -s "$B/ps5-forwarder-format/${pair%%:*}" "$here/title/third_party/psfwd/${pair##*:}" ||
            { echo "title/third_party/psfwd/${pair##*:} differs from the PS5 Forwarder Format at $FORWARDER_COMMIT" >&2
              return 1; }
    done
}
# Report on GitHub's QR codes: qrcodegen in title/third_party must be Project Nayuki's, unchanged.
src_qrcodegen() {
    local pair
    fetch "$B/qrcodegen" "$QRCODEGEN_URL" "$QRCODEGEN_COMMIT"
    for pair in c/qrcodegen.c:qrcodegen.c c/qrcodegen.h:qrcodegen.h; do
        cmp -s "$B/qrcodegen/${pair%%:*}" "$here/title/third_party/qrcodegen/${pair##*:}" ||
            { echo "title/third_party/qrcodegen/${pair##*:} differs from the QR Code generator at $QRCODEGEN_COMMIT" >&2
              return 1; }
    done
}
# Zink's Mesa, as tools/build_mesa_zink.sh pins it.
src_zink() { fetch "$B/mesa-zink-source" "$MESA_URL" "$(pin "$PW/tools/build_mesa_zink.sh" MESA_COMMIT)"; }
src_mbedtls() {
    download "$B/downloads/mbedtls-$MBEDTLS_VERSION.tar.bz2" "$MBEDTLS_URL" "$MBEDTLS_SHA256"
    [[ -f $B/mbedtls-$MBEDTLS_VERSION/include/mbedtls/ssl.h ]] || tar -xjf "$B/downloads/mbedtls-$MBEDTLS_VERSION.tar.bz2" -C "$B"
}
src_mono() { download "$B/downloads/wine-mono-$MONO_VERSION-x86.msi" "$MONO_URL" "$MONO_SHA256"; }
# Its source, unchanged, released beside the app (parts of Mono are under the LGPL and GPL).
src_mono_source() {
    download "$B/downloads/wine-mono-$MONO_VERSION-src.tar.xz" "$MONO_SOURCE_URL" "$MONO_SOURCE_SHA256"
    download "$B/downloads/wine-mono-$MONO_VERSION-COPYING" "$MONO_COPYING_URL" "$MONO_COPYING_SHA256"
}
# gbe_fork's release build and its licence, for the app; its source, for the bundle.
src_gbe() {
    download "$B/downloads/gbe_fork-$GBE_RELEASE-emu-win-release-vs22.7z" "$GBE_URL" "$GBE_SHA256"
    download "$B/downloads/gbe_fork-$GBE_RELEASE-LICENSE" "$GBE_LICENSE_URL" "$GBE_LICENSE_SHA256"
}
src_gbe_source() { fetch "$B/gbe_fork" "$GBE_SOURCE_URL" "$GBE_COMMIT"; }
src_fonts() {
    download "$B/downloads/fonts-liberation_$LIBERATION_VERSION-3_all.deb" "$LIBERATION_URL" "$LIBERATION_SHA256"
    download "$B/downloads/liberation-fonts-$LIBERATION_VERSION-LICENSE" "$LIBERATION_LICENSE_URL" "$LIBERATION_LICENSE_SHA256"
    download "$B/downloads/DroidSansFallbackFull.ttf" "$DROID_FALLBACK_URL" "$DROID_FALLBACK_SHA256"
    download "$B/downloads/DroidSansFallbackFull-NOTICE" "$DROID_FALLBACK_NOTICE_URL" "$DROID_FALLBACK_NOTICE_SHA256"
    download "$B/downloads/NotoSansKR-Regular.otf" "$NOTO_KR_URL/Sans/SubsetOTF/KR/NotoSansKR-Regular.otf" "$NOTO_KR_REGULAR_SHA256"
    download "$B/downloads/NotoSansKR-Bold.otf" "$NOTO_KR_URL/Sans/SubsetOTF/KR/NotoSansKR-Bold.otf" "$NOTO_KR_BOLD_SHA256"
    download "$B/downloads/NotoSansCJK-LICENSE" "$NOTO_KR_URL/LICENSE" "$NOTO_KR_LICENSE_SHA256"
}
# FreeType's release archive, as build_wine_ps5.sh pins it (PROSPERO_FREETYPE_TARBALL names a
# local copy), unpacked for the source bundle.
src_freetype() {
    local ft=$PW/tools/build_wine_ps5.sh version tarball
    version=$(sed -n 's/^FREETYPE_VERSION=//p' "$ft")
    tarball=${PROSPERO_FREETYPE_TARBALL:-$B/downloads/freetype-$version.tar.xz}
    # Savannah, FreeType's home, is down now and then (502/504 for an hour on 2026-11-30): then
    # SourceForge's copy of the same release, which the pinned SHA-256 still has to match.
    local sha256 && sha256=$(sed -n 's/^FREETYPE_SHA256=//p' "$ft")
    [[ -n ${PROSPERO_FREETYPE_TARBALL:-} ]] ||
        download "$tarball" "$(sed -n 's/^FREETYPE_URL=//p' "$ft" | sed "s/\$FREETYPE_VERSION/$version/")" "$sha256" ||
        download "$tarball" "https://downloads.sourceforge.net/project/freetype/freetype2/$version/freetype-$version.tar.xz" \
            "$sha256"
    rm -rf "$B/freetype-src" && mkdir -p "$B/freetype-src"
    tar -xJf "$tarball" -C "$B/freetype-src" --strip-components=1
}
# Python tools for Mesa's builds (meson 1.9 and the rest, as prospero-win pins them).
src_venv() {
    [[ -x $B/venv/bin/meson ]] || {
        python3 -m venv "$B/venv"
        "$B/venv/bin/pip" install -q -r "$PW/tools/mesa_zink_requirements.txt"
    }
}
# What bundle archives, besides prospero-win.
SOURCES="src_wine src_ffmpeg src_framegen src_foundation src_prxfoundation src_vulkan src_lapy src_dxvk
 src_openal src_vkd3d src_forwarder src_qrcodegen src_zink src_mbedtls src_freetype src_gbe_source"

# The PS5 payload SDK the title's boilerplate pins, and the module tool the Wine PS5 build
# signs its PRX modules with (from the PRX boilerplate).
need_sdk() {
    src_foundation
    # The zlib release archive the boilerplate pins, from zlib's own GitHub release, which has
    # the same archive: zlib.net answered a build runner with something else (its pinned
    # SHA-256 didn't match) and the build stopped. The boilerplate takes an archive already
    # there when its SHA-256 matches, and downloads it only when none is.
    local deps=$PW/.deps/ps5-native-app-boilerplate setup zlib_version zlib_hash
    setup=$deps/tools/setup-native-dependencies.sh
    zlib_version=$(sed -n 's/^zlib_version="\(.*\)"$/\1/p' "$setup")
    zlib_hash=$(sed -n 's/^zlib_hash="\(.*\)"$/\1/p' "$setup")
    if [[ -n $zlib_version && -n $zlib_hash ]]; then
        mkdir -p "$deps/.deps/native/zlib"
        download "$deps/.deps/native/zlib/zlib-$zlib_version.tar.gz" \
            "https://github.com/madler/zlib/releases/download/v$zlib_version/zlib-$zlib_version.tar.gz" "$zlib_hash" ||
            echo "zlib $zlib_version from GitHub didn't come: the boilerplate tries zlib.net" >&2
    fi
    bash "$setup"
}
need_native_tool() {
    local native=$B/prx-foundation/tooling/native tool=$B/prx-foundation/build/host/ps5-native-tool
    src_prxfoundation
    if [[ ! -x $tool ]]; then
        mkdir -p "${tool%/*}"
        c++ -std=c++20 -O2 "$native/native_app_builder.cpp" "$native/self_container.cpp" \
            "$native/elf_object.cpp" "$native/sce_module_writer.cpp" -lz -o "$tool"
    fi
}
# Another piece's outputs, there before this one runs.
need() { # piece
    local path missing=
    for path in $(paths_of "$1"); do
        compgen -G "$path" >/dev/null || missing+=" $path"
    done
    [[ -z $missing ]] || { echo "build.sh: $1 is not built (missing:$missing): run tools/build.sh $1 first" >&2; return 1; }
}

# ---- the pieces ----------------------------------------------------------------------

step_sources() {
    src_pw
    parallel $SOURCES
}

step_title() {
    stage "its sources and the payload SDK"
    src_pw; src_lapy; src_mbedtls; need_sdk
    local foundation=$PW/.deps/ps5-native-app-boilerplate sources
    make -C "$foundation" libc
    local sdk=$foundation/.deps/native/ps5-payload-sdk
    local bidi=$B/fribidi-pc5 bidi_source=$here/third_party/fribidi-1.0.18
    env PS5_PAYLOAD_SDK="$sdk" PC5_FRIBIDI_PC5_ALLOC=1 bash "$here/tools/build-fribidi.sh" \
        "$bidi" "$foundation/tooling/prospero-clang18" "$sdk/bin/llvm-ar"
    # A game's background video: H.264 in MP4 or MOV, silent, read through PC5's own file IO.
    # The title is also the program every game runs in, so its FFmpeg is the pinned source
    # built with only what that needs (the MP4/MOV demuxer, the H.264 parser and decoder,
    # the scaler), not Wine's build with every format (a 22 MB libavcodec in every game).
    src_ffmpeg
    local video_ffmpeg=$B/video-ffmpeg
    local video_eagain
    # The SDK driver adds startup objects unless compile-only is requested.
    # Keep -c even with -E so it never preprocesses binary crt1.o as C input.
    video_eagain=$(printf '#include <errno.h>\nPC5_ERRNO_VALUE EAGAIN\n' | "$sdk/bin/prospero-clang" -c -x c -E -P - | awk '/^PC5_ERRNO_VALUE / {value=$2} END {print value}')
    [[ $video_eagain =~ ^[0-9]+$ ]] || { echo "could not determine FFmpeg SDK EAGAIN" >&2; return 1; }
    echo "background video: FFmpeg SDK EAGAIN=$video_eagain"
    local video_stamp
    video_stamp="$(sh "$PW/tools/build_ffmpeg_ps5.sh" --print-commit) h264-mov-1"
    if [[ $(cat "$video_ffmpeg/.pc5-stamp" 2>/dev/null) != "$video_stamp" ]]; then
        rm -rf "$video_ffmpeg" && mkdir -p "$video_ffmpeg/build"
        (cd "$video_ffmpeg/build" && "$PW/.deps/ffmpeg/source/configure" --prefix="$video_ffmpeg" \
            --enable-cross-compile --target-os=freebsd --arch=x86_64 --enable-static --disable-shared --enable-pic \
            --enable-pthreads --disable-autodetect --disable-programs --disable-doc --disable-debug --disable-network \
            --disable-avdevice --disable-avfilter --disable-swresample --disable-everything \
            --enable-demuxer=mov --enable-parser=h264 --enable-decoder=h264 --enable-swscale \
            --cc="$sdk/bin/prospero-clang" --ar="$sdk/bin/llvm-ar" --ranlib="$sdk/bin/llvm-ranlib" \
            --nm="$sdk/bin/llvm-nm" --strip="$sdk/bin/llvm-strip" \
            --extra-cflags="-ffunction-sections -fdata-sections" > "$video_ffmpeg/configure.log" 2>&1) ||
            { echo "background video: FFmpeg's configure failed; see $video_ffmpeg/configure.log" >&2; return 1; }
        for licence in GPL NONFREE VERSION3; do
            grep -q "^#define CONFIG_$licence 0$" "$video_ffmpeg/build/config.h" ||
                { echo "background video: CONFIG_$licence is on: FFmpeg would not be LGPL 2.1" >&2; return 1; }
        done
        make -C "$video_ffmpeg/build" -j"$jobs" > "$video_ffmpeg/make.log" 2>&1 &&
            make -C "$video_ffmpeg/build" install > "$video_ffmpeg/install.log" 2>&1 ||
            { echo "background video: FFmpeg's build failed; see $video_ffmpeg/make.log" >&2; return 1; }
        echo "$video_stamp" > "$video_ffmpeg/.pc5-stamp"
    fi
    # Keep Wine's FFmpeg archives unchanged. Replace mem.o only in the title's
    # private copy, including internal av_mallocz/realloc/free calls in mem.c.
    "$sdk/bin/prospero-clang" -c -std=c11 -O2 -fPIC -ffunction-sections -fdata-sections \
        -DHAVE_AV_CONFIG_H -D_POSIX_C_SOURCE=200112L -I"$video_ffmpeg/build" -I"$PW/.deps/ffmpeg/source" \
        -Dmalloc=pc5_video_malloc -Drealloc=pc5_video_realloc -Dfree=pc5_video_free \
        -Dposix_memalign=pc5_video_memalign -Daligned_alloc=pc5_video_aligned_alloc \
        -Dmemalign=pc5_video_aligned_alloc \
        "$PW/.deps/ffmpeg/source/libavutil/mem.c" -o "$B/mem.o"
    cp "$video_ffmpeg/lib/libavutil.a" "$B/video-avutil.a"
    "$sdk/bin/llvm-ar" rcs "$B/video-avutil.a" "$B/mem.o"
    # The same title-safe libc adapters and 1 MiB decoder thread stacks Wine uses.
    env PS5_PAYLOAD_SDK="$sdk" sh "$foundation/tooling/prospero-clang18" -std=c11 -O2 \
        -c "$PW/wine/ps5/pw_ffmpeg_libc.c" -o "$B/video_ffmpeg_shim.o"
    # These codec/shim definitions are private to the executable. The native
    # application converter accepts imports but does not publish app exports.
    printf '{ local: *; };\n' > "$B/video-local.map"
    # The /data helper, built for this title: a helper only elevates the title it was built for.
    PS5_PAYLOAD_SDK="$sdk" make -C "$B/lapy" owned-helper TARGET_TITLE="$TITLE" LOGGING_CLIENT="$PW/native/ps5log"
    local helper=$B/lapy/build/owned_root_helper-$TITLE
    printf '{\n  "published_at": null,\n  "release_url": "%s/tree/%s",\n  "repository": "mpereiraesaa/PS5-Lapy-JB-Daemon",\n  "tag_name": "v0.3.2-experimental (%s), built for %s"\n}\n' \
        "${LAPY_URL%.git}" "$LAPY_COMMIT" "${LAPY_COMMIT:0:7}" "$TITLE" > "$helper/release.json"
    # mbedTLS for the console, with PC5's settings (title/pc5_mbedtls_config.h).
    local tls=$B/mbedtls-ps5 mbedtls=$B/mbedtls-$MBEDTLS_VERSION config='-DMBEDTLS_USER_CONFIG_FILE="pc5_mbedtls_config.h"'
    rm -rf "$tls" && mkdir -p "$tls"
    local pids=() pid
    for source in "$mbedtls"/library/*.c; do
        env PS5_PAYLOAD_SDK="$sdk" sh "$foundation/tooling/prospero-clang18" -std=c99 -O2 -ffunction-sections \
            -fdata-sections -I"$mbedtls/include" -I"$mbedtls/library" -I"$here/title" "$config" \
            -c "$source" -o "$tls/$(basename "$source" .c).o" &
        pids+=($!)
        if (( ${#pids[@]} >= jobs )); then wait "${pids[0]}"; pids=("${pids[@]:1}"); fi
    done
    for pid in "${pids[@]}"; do wait "$pid"; done
    /usr/lib/llvm-18/bin/llvm-ar rcs "$tls/libmbedtls-pc5.a" "$tls"/*.o
    sources=$(cd "$PW" && ls native/pc5*.c | tr '\n' ' ')
    (cd "$PW" && PW_TITLE_ID=$TITLE PW_LAPY_DIR=$helper PW_EXTRA_SOURCES="$sources" \
        PW_EXTRA_CFLAGS="-DPW_PC5=1 -DPC5_TRACE=$PC5_TRACE -DPC5_TELEMETRY=$PC5_TELEMETRY -DFRIBIDI_LIB_STATIC -I$bidi_source/lib -I$bidi_source/pc5-config -DPC5_VIDEO_FFMPEG=1 -DPC5_FFMPEG_EAGAIN=$video_eagain -I$video_ffmpeg/include -I$PW/wine/ps5 -I$mbedtls/include $config" \
        PW_EXTRA_LIBS="$bidi/libfribidi-pc5.a $tls/libmbedtls-pc5.a $B/video_ffmpeg_shim.o $video_ffmpeg/lib/libavformat.a $video_ffmpeg/lib/libavcodec.a $video_ffmpeg/lib/libswscale.a $B/video-avutil.a --wrap=pthread_create --version-script=$B/video-local.map" \
        PS5_NATIVE_FOUNDATION="$foundation" PW_FOUNDATION_READY=1 tools/build_native.sh)
    # The loader for a program a game starts, a process of its own (title/pc5_children.h):
    # an ELF of its own that elfldr runs, beside lapy.elf, not part of the eboot.
    "$sdk/bin/prospero-clang" -std=c11 -O2 -Wall -Wextra -Werror -I"$PW/src" -I"$PW/include" \
        "$PW/native/child/pc5child.c" "$PW/native/pc5_child_wire.c" "$PW/src/pw_wine_start.c" \
        "$PW/wine/ps5/pw_wine_prx.c" -lpthread -o "$PW/dist/$TITLE/pc5child.elf"
    [[ $(head -c 4 "$PW/dist/$TITLE/pc5child.elf" | od -An -tx1 | tr -d ' \n') == 7f454c46 ]] ||
        { echo "pc5child.elf is not an ELF file" >&2; return 1; }
    # The eboot's imports, each from a library a title gets. A title's imports from
    # libkernel_sys, libkernel_web and libScePosixForWebKit stay empty, and a call to one
    # jumps to nothing; the console's statvfs and fstatvfs go through libkernel_sys.
    local stubs=$sdk/target/lib imports=$PW/build/native/PW_DYNAMIC_IMPORTS.txt nm=/usr/lib/llvm-18/bin/llvm-nm bad
    defined() { for lib; do "$nm" -D --defined-only "$stubs/$lib.so" | awk 'NF {print $NF}'; done | sort -u; }
    local gets lacks
    gets=$(defined $(cd "$stubs" && ls *.so | sed 's/\.so$//' | grep -vxE 'libkernel_sys|libkernel_web|libScePosixForWebKit|.*_stub_weak'))
    lacks=$(defined libkernel_sys libkernel_web libScePosixForWebKit)
    bad=$( (comm -12 <(sort -u "$imports") <(echo "$lacks") | comm -23 - <(echo "$gets"); grep -xE 'f?statv?fs|getfsstat|getmntinfo' "$imports") | sort -u || true)
    [[ -z $bad ]] || { echo "the eboot imports what a title doesn't get: $(echo $bad)" >&2; return 1; }
}

# The build revision includes instrumentation. Shader compatibility uses the
# same deterministic commit with the original tracing mode so existing Debug
# caches remain readable. Both paths include every compiler and ABI change.
radv_revision() {
    local pin=$1 index=$2 trace=$3 tree blob hdr=src/amd/vulkan/winsys/ps5/radv_ps5_winsys.h
    blob=$({ printf '#define PC5_TRACE %s\n' "$trace"
             GIT_INDEX_FILE=$index git -C "$B/PS5_Mesa" show ":$hdr"
           } | git -C "$B/PS5_Mesa" hash-object -w --stdin)
    GIT_INDEX_FILE=$index git -C "$B/PS5_Mesa" update-index --cacheinfo "100644,$blob,$hdr"
    if (( $# > 3 )); then
        hdr=src/util/pc5_telemetry.h
        blob=$({ printf '#define PC5_TELEMETRY %s\n' "$4"
                 GIT_INDEX_FILE=$index git -C "$B/PS5_Mesa" show ":$hdr"
               } | git -C "$B/PS5_Mesa" hash-object -w --stdin)
        GIT_INDEX_FILE=$index git -C "$B/PS5_Mesa" update-index --cacheinfo "100644,$blob,$hdr"
    fi
    tree=$(GIT_INDEX_FILE=$index git -C "$B/PS5_Mesa" write-tree)
    GIT_AUTHOR_NAME=PC5 GIT_AUTHOR_EMAIL=pc5@invalid GIT_AUTHOR_DATE=2026-10-25T00:00:00Z \
    GIT_COMMITTER_NAME=PC5 GIT_COMMITTER_EMAIL=pc5@invalid GIT_COMMITTER_DATE=2026-10-25T00:00:00Z \
        git -C "$B/PS5_Mesa" commit-tree "$tree" -p "$pin" -m "PC5's patches/radv"
}

radv_cache_revision() {
    local pin=$1 index=$2 patch changed i
    local -a patches=("$here"/patches/radv/*.patch)
    # Database internals do not change shader bytes. Outside those files,
    # exempt only the reviewed diffs for arena ownership and UMA backing.
    # Future edits to code generation or serialization must get a new key.
    for ((i=${#patches[@]}-1; i>=0; i--)); do
        patch=${patches[i]}
        grep -qx 'PC5-Cache-Compatible: yes' "$patch" || continue
        changed=$(git -C "$B/PS5_Mesa" apply --numstat "$patch" | cut -f3-)
        if [[ -z $changed ]] || grep -qvE '^src/util/(crc32|mesa_cache_db)\.[ch]$' <<<"$changed"; then
            case $(sha256sum "$patch" | cut -c1-64) in
                a02b18bc24082b286e4ae30ebb4e68caf6dbc773340bfa35665ced3e34e186c9) ;; # 0046
                c286c7e104bf4030bb0062395e140e1083dd41f79bd42a02026e8df7bbfbe601) ;; # 0047
                83ac4a42782f5fdda8ab86195dfd71e63ac86a4a34181cca04e0e6035b179c61) ;; # 0048
                fef6d9d5dc1d2b425f4476f6cefd22292dff11e8a9ac07488fb33c677d23de0f) ;; # 0049
                8b19ea8787b24b6fa37f1a6283ebf68da0ab375b7fb9f71fcd7b7dca558b0203) ;; # 0050
                ead3d566203e65e61e99ce617358b55aa3c6dbdb04db938ad40c22de98690255) ;; # 0051
                50f5dd5dd80da214c8eacff1934419cdd8df707af95458a431190ce18e6e3659) ;; # 0052
                eb08a97a0fb7cebfdc41528a46122ce66ceb83d052eae7a2bd7b4d314283e6b6) ;; # 0053
                b283b9d87da74086507c236e1a95a0d0799ae2450c89e6f3c6624332447af2ba) ;; # 0054
                a3b76f9c79313cd22329f88897a723582013fbe3013941405149840af956aee3) ;; # 0055
                6165f55f23a38031bdecfe0028a6ed2c14b9f8d7998e9227c1feee778d92eab9) ;; # 0056
                4e1e8d294464cb25eeffada24f751fdc7f830e09cf68cb0994863cd7af4b724c) ;; # 0057
                9ba8126d2327971ae82ccf03cdf643c7f49e3e460752969d070046c26687d072) ;; # 0058
                702231d57ac99b89f5caf7ae130c51d5fe9e93e71addd1836739d83813126686) ;; # 0059
                9ec2c1d0f511ffaff79b9a9ccb1d1982c5b81243904ae23cf0ab224d63fbdc16) ;; # 0060
                a803b94884ffa44f17a8a24a315415421620f9f3b7707aec5c1c62fc82f03643) ;; # 0061
                94daffc69c6af8e71902fda04f1bad8bfabc3e373f189876ae319f4c911ea1d1) ;; # 0062
                c20618e6b1e4f991aba44b7d06a698ba714ccebf2ffb1eea25628616b1eb9ab8) ;; # 0063
                bd1f74e5eee1b141ef71ec1e8ae1b3fc4212999fb1fd9d2eb6bdd40dcd849e46) ;; # 0064
                25ea58717f1aa602878780f3fe4452ca170ba0e9193575b971f5fbda9366d7b6) ;; # 0065, trace-only CPU path
                c2d77b4478e50bc2fcf03c29bfd6768041a756ba33a7b8d166b823141e865151) ;; # 0066, trace-only poll generation
                8914f8316632cfad128c23607a6b0ee801583f7165b86a9a1dbc3b35cfaecb78) ;; # 0067, shader backend timing only
                c41b890c547b88394808298807b1472274904ba20b0278547aafdfe02e27cd60) ;; # 0068, primary recorder timing only
                f724145b2195d559b845d29d2ce2053cac6d6ce99eb46598303be66a406b93a5) ;; # 0069, host command assembly only
                63954ff350130f06c3eaed341cc3bdbd440fedb35a408a92fc16769e1fd14efe) ;; # 0070, direct host copy and recorder timing
                34e8b941b7b628f961c81e473467c1373399230f878a86a041b7c3e27f565a57) ;; # 0071, host pending sync snapshot
                c4637e26c9b2eb96d3b47dd5194a13273c1cbe23f1748c98f53c6da183ba0493) ;; # 0072, host completion polling
                763bf632b1c47d096e5eccbe248b4f069c6abe1c66f64d6a96330778917cfbe2) ;; # 0073, VideoOut buffer selection
                5137e682360c5900860f7a7b8b53a12491bbba699c10599e85f1510aed88cfa8) ;; # 0074, sampled AGC host timing
                f644aad9860decf5fc189d7ed39d4122be8c0695083da0ff1ed110f63dc85d26) ;; # 0075, allocation recovery
                634d6afccb424e7b0ceeda64ff4b5c080fd358eb560197d4b80eb72f1fa16336) ;; # 0076, UMA budget and placement
                113c2750a934974d69e6418478b77f70ea4f5e63c98cd058aecdd3558a6124ac) ;; # 0077, completed BO retirement
                4918c7b4c8cb1c443281056b8acee40b0563f9c53cfd42f641b96e15c1c7183c) ;; # 0078, ordinary BO placement and allocation reports
                6dd4a3145888ab6c5151605d73b444c73c39a376875fab625a515b82baddb7ef) ;; # 0079, dynamic extent backing
                73db1995cb011b0def35965d00247a111df784664c09cab49793487d757495b8) ;; # 0080, shader window physical backing
                6fda6fee6bd8b3dc38e8845d9baa384ec9146935578e172aa757f43b069d88c5) ;; # 0081, queue timing only
                56c726507fc644022571325d410683872b72566942a3b4360b14f01e6835d743) ;; # 0082, runtime timeline wait
                004198b4ae37241764b868d1e73d32064d54f452e36e3e91ff52d9bfa01eb379) ;; # 0083, physical page placement
                2d5b0267baa7842f8851554da9c76d9fb09f96ecb42f4a24a415d60f412d5a37) ;; # 0084, alignment of private backing
                1082a16fbb27302baa049e2cc8b0d069d1bdfb808b92acf3f69eadf81baf5201) ;; # 0085, shared physical extent selection
                c491d44b57a853ccefe178b8112aef812e06d0218d6b1ae299458cda2d7dbf97) ;; # 0086, flexible tail admission
                a23c41870dd01407f28e821607ed4553badac06ee1a271bfd97534f725228bb0) ;; # 0089, sparse physical aliases
                b3fe9dbbf51083bed002e312bc2f189f6ce4e4c08897d20cf7b65f3be4f48ac5) ;; # 0090, aliasable memory types
                9fd1a6fc96dff04a612c96d4fe650d515472bf703ca0f7919de19f5ea16b1fd5) ;; # 0091, ring retirement and timestamp slots
                d2959b9b2e91b4b0dedf91a81da52da44d25358d7182772a06232b36f3b0c023) ;; # 0092, binary sync waiters
                5518737e81d2a5b1dddef43a7c24f6ad873db9e398ec068898385a3b2b54390c) ;; # 0093, single-part command assembly
                1be8115b3ae6e9016c2258fb93035acc9aa9bfd0e3b810f196818fe3ded86856) ;; # 0094, AGC CPU sampling
                daf9f9567bdd0d0a5cf6a2afa8d7b18a16dbbe8618469bbb289214084682592f) ;; # 0095, FIFO free interval and queue publication
                5eb0ff65415b2f8941830aebd5519a53cf28101f85c592db1c9775fb9738d58a) ;; # 0096, private 32-bit window backing
                644195c9d8f6f4bc53102528c1692f45ee511f2f6eb768e1464c6e50ef3effea) ;; # 0097, upload storage sizing
                588db23e64a75a9376c9bc7d2bac3481ffa79ec9c71675c97412609fb1d852bb) ;; # 0098, physical budget accounting
                6c081a74f8cd32fb73b7b9a59e49d63f9f870bf4ad4b62d19082d58bd9a8ab42) ;; # 0099, host recording capacity and ring fallback
                147469f181820a4e9f17abcf27e9addf4a558bcd40b0361a3ea832884eb200ea) ;; # 0100, physical placement of private BOs
                8a5010f64e4688a72d8c4a0e8438bc5671a29cc5a47051d338f036f2d99c0bca) ;; # 0101, idle storage lifetime at command reset
                a5823d15037500b42f02ce0dd7665367a5e3db0d01eaae6f61b81c7fb7f4d9b5) ;; # 0102, native retry target query
                23d1936ce4fde559fb3a0ffcd258a1aa83ebd47d089fd763c5526b6a0d0f7b49) ;; # 0103, native extent contention
                46371b7091624a69918dbc5a24e0f37afd6c786d8918ee593491343d5215a4ab) ;; # 0104, shader arena placement
                02f7085ee27f33325915381a668cd715cd29feecad90d0372e6843f0dcbc5041) ;; # 0105, command object retirement
                3a5d5c4998d42927bb9f77334d86f3a30236c34d90fbe4c130476ba883ee32f5) ;; # 0106, private sub-granule backing
                15e09c5a442526f432364d074225fd7e75c01b9073c7039ea47ba7739e412512) ;; # 0107, ownership counters
                c9b508f70109cb0c6d504957274aed8bd45b69a6451b6ed0effbfa786333e06b) ;; # 0108, upload page lifetime
                3b320c5ca313677c5dc6a8dba4c3ecfd402a61a487d468a25b7f0f4ba9fa4769) ;; # 0109, private split recovery target
                f76e4d42cadad62de89db53619d0f8d437d4ed2723d27ccede50f81a2a3e32a5) ;; # 0110, split placement progress and extent selection
                2ec794ccf5f584b61d744146ad6f83e4412eea27f8c46f4cfea97ec179bc3cae) ;; # 0111, host command chunk reuse and sizing
                79a98e23a8976b7322cfbe8b36bf6ca86800d3c40671d07741a21cb38bccfa4a) ;; # 0112, speculative CPU recording growth
                33f1ba5acce1f4b00c7262e9e013ce2e7fba5b55ce08eee4896aeb3de8040b0a) ;; # 0113, physical allocation progress and hints
                f2408b551bae738d31535b4b3255a3d21c1aae123f0a95a3879d005790dd43c4) ;; # 0114, dense direct extents
                968516439a7d9d56bd49476534e5e0c6364b2419c23786fdc8ecb6cfe163eaa1) ;; # 0115, grouped physical mapping
                d6463ce161b68969b0a0e3c52f31e0b21641ceb01bd2328fe3d3de95a31bc690) ;; # 0116, CPU cache operations and timestamps
                c51726b06864e2688a5787bea148dc382b01e9e01a0113bab080ec1d23fa1a3f) ;; # 0117, batched virtual unmapping
                049a9af94f669905a643513de65a1ce51ffd81388c58822e39926050b3d368eb) ;; # 0118, direct CPU monotonic clock
                8538a9152fc026ed00a8c71d12be76b440da8df6f5a7ada5763d5bab699493a3) ;; # 0119, CPU presentation buffers
                e26ca258c81a40463458838fdd61bab98dfe3a2a4cd7339d93a4a988599a201f) ;; # 0120, host command allocation
                1ae3100d341d800f5feddf4e5a835a8848065ededf2f9aa0688fb0afe4ae3fd9) ;; # 0121, physical window budget
                11f4ec3b66be90487a736b7af65dea80609b24a6adc0decb4fd3e60a4848fb60) ;; # 0122, native window placement
                d84823243db31bab24a45a49411b17d299903eaa097cd094786df354e54f3f75) ;; # 0123, CPU sleep for short polls
                25f5017fb3ff8593c1fa1fc972d198b2eef7994071a08ad767bed757b7e59ba8) ;; # 0124, host mapping and clock
                96f8739bb540274b294f90c88e39356750e49ab4f6524443dc67c488c381048c) ;; # 0125, host deadlines and telemetry
                c8551af6b7cc4eafb33843867be4f3f155b8a3b9c18875f294d4c716766f099e) ;; # 0126, DCB submission and barrier traversal
                9203a48ee23fa959c44dbeda9650a356c4e03c2faf3b8d52152b492f919cba93) ;; # 0127, host-side descriptor binding state
                179c42d8bde770af3d8d731a2f756ff6fdb4893db71cb2536dfcf318b11fa0c7) ;; # 0128, VideoOut image enumeration and acquisition
                53339eb010e5827337328b4320aeb5d78f78946baa43b2302968349a734c22e6) ;; # 0129, scanout wake
                3d1166e1f7c5207096b0a07950646c5087765bf02b1e22a4ceb6b231ed8e9910) ;; # 0130, generation image selection
                6ffe335fd59ec2b830790cc5b7922e8808921022fbd1965fa043c618fa508846) ;; # 0131, image wait metrics
                cd1f2b2d084357b7fd8f4245cbdc870e97015e45f1f05c80ec71a6f2becea351) ;; # 0132, optional driver diagnostics
                806fba152f70e655501ada2b43abf99aa088de4a138fbce04352d14b22097b92) ;; # 0133, native scanout colour capabilities
                c3adf1db7ae1c1550db39ffb0d714186d453caaf5d17114e713a6666847d588d) ;; # 0134, VideoOut FIFO pacing
                ceb47457fcb1c1844fe8f34804309e00e6a49f8eeb15775465585bb3bc6a388b) ;; # 0135, native AGC entry points
                442d1262cae28fb47bbaa6177aa129540d6010a3f4c980780fb7d5afa5464388) ;; # 0136, partial command cleanup and inline RRA set
                2099d0f6ad7fe8c0af588fd739a0b1851bda41f599afff160d43496b1c0bed5c) ;; # 0137, shared command pressure
                050348bfb2888efff9589f6c4fd78b59f844684336005314bf8255429608c776) ;; # 0138, direct AGC publishing
                4ea71d8fe78a4790f2ca9ac1a179fe2a98b424a0f92f57a88098ee87ef0656b6) ;; # 0139, fixed PS5 backend dispatch
                73b86d750aba355e70ac24cb12d96a3a6e9fe9130d9fe8b40df6cadd8628127a) ;; # 0140, bounded RT query recording
                700cb938034f82b667c0d752fd65948b7e97bb10b6c1658960043d2d0a54dca9) ;; # 0141, skip clean graphics validation
                b748226e02a9c58281fc7fe8fca4949e8fa63e3c93be84c9453012b4b529a940) ;; # 0142, bound multi-draw command growth
                f7f23944bc100cb5d60a4f2d0db53cc7a194db9c09a58bf0437ccf7f6d189a6b) ;; # 0143, consume completed VideoOut waits
                757aaa7d2f5f169f4f0725bc5fa35459e321a18278c205832b1fa77a3f0db0e0) ;; # 0144, AGC multi-chunk publication
                e33a10e1944f7aa001537eacc4f31950f852b383c4fe2e28d52965274d7a58fd) ;; # 0145, draw and dispatch packet stores
                507a13cd5172a9599365d3f46004302ba7cee5bbd4345129cabbbde51e45fb6a) ;; # 0146, disjoint physical placement
                33c9d785e1560c38f754ddf1895f927ec6ab75848e73d41a7e612390f0bf3aa9) ;; # 0147, validated AGC encoder templates
                *) continue ;;
            esac
        fi
        GIT_INDEX_FILE=$index git -C "$B/PS5_Mesa" apply --cached --reverse "$patch" || continue
    done
    radv_revision "$pin" "$index" 1
}

step_radv() {
    src_pw; src_vulkan; src_venv
    cd "$B/PS5_Vulkan"
    local setup=tools/setup-native-dependencies.sh zlib_version zlib_hash
    zlib_version=$(sed -n 's/^zlib_version="\(.*\)"$/\1/p' "$setup")
    zlib_hash=$(sed -n 's/^zlib_hash="\(.*\)"$/\1/p' "$setup")
    if [[ -n $zlib_version && -n $zlib_hash ]]; then
        mkdir -p .deps/native/zlib
        download ".deps/native/zlib/zlib-$zlib_version.tar.gz" \
            "https://github.com/madler/zlib/releases/download/v$zlib_version/zlib-$zlib_version.tar.gz" "$zlib_hash" ||
            echo "zlib $zlib_version from GitHub didn't come: PS5_Vulkan tries zlib.net" >&2
    fi
    bash "$setup"
    # PC5's patches/radv on the pinned revision, as a commit with fixed names and a fixed
    # date, made without a checkout: the same patches always give the same revision, which
    # build-radv.sh (a copy naming it) builds incrementally.
    local pin rev cache index=$B/radv-pc5.index
    pin=$(pin tools/build-radv.sh mesa_revision)
    rm -f "$index"
    GIT_INDEX_FILE=$index git -C "$B/PS5_Mesa" read-tree "$pin"
    GIT_INDEX_FILE=$index git -C "$B/PS5_Mesa" apply --cached "$here"/patches/radv/*.patch
    cp "$index" "$index.cache"
    rev=$(radv_revision "$pin" "$index" "$PC5_TRACE" "$PC5_TELEMETRY")
    cache=$(radv_cache_revision "$pin" "$index.cache")
    rm -f "$index.cache"
    rm -f "$index"
    [[ $rev =~ ^[0-9a-f]{40}$ && $cache =~ ^[0-9a-f]{40}$ ]] || return 1
    sed -e "s/^mesa_revision=.*/mesa_revision=$rev/" \
        -e "/radv-build-id/s/\$mesa_revision/$cache/g" \
        -e "/^if .*PROVENANCE.txt/s/\]\] /\]\] \&\& grep -qx 'shader cache: $cache' \"\$install\/PROVENANCE.txt\" /" \
        -e "/^revision: /a shader cache: $cache" tools/build-radv.sh > tools/build-radv-pc5.sh
    echo "RADV: $pin with patches/radv is $rev (shader cache $cache)"
    MESON=$B/venv/bin/meson PATH="$B/venv/bin:$PATH" bash tools/build-radv-pc5.sh release
    grep -qx "$cache" .deps/work/radv-build-ps5-release/.radv-build-id
    grep -qx "shader cache: $cache" .deps/native/radv-release/PROVENANCE.txt
}

step_tools() {
    src_pw; src_wine
    stage "Wine's tools"
    cd "$PW"
    tools/build_host_wine.sh --source "$PW/.deps/wine/source" --work "$PW/.deps/wine-tools" --jobs "$jobs" --tools-only
}

step_hostwine() {
    src_pw; src_wine
    cd "$PW"
    local build=$PW/.deps/wine-host/build source=$PW/.deps/wine-host/source
    stage "Wine's Windows side"
    tools/build_host_wine.sh --source "$PW/.deps/wine/source" --work "$PW/.deps/wine-host" --jobs "$jobs"
    stage "the 32-bit CPUs' Windows halves"
    # The 32-bit CPUs' Windows halves, built against this Wine. The copy is made without
    # .git, and both scripts check the Wine commit there: it points at the checkout it came
    # from, which is at WINE_COMMIT.
    [[ -e $source/.git ]] || echo "gitdir: $PW/.deps/wine/source/.git" > "$source/.git"
    tools/build_wowprospero.sh --build "$build" --source "$source" --jobs "$jobs"
    rm -rf "$PW/.deps/wow64native/x86_64-windows" "$PW/.deps/wow64native/x86_64-unix"
    tools/build_wow64native.sh --source "$source" --build "$build" --output "$PW/.deps/wow64native"
}

step_wineps5() {
    stage "its sources"
    src_pw; src_wine; src_ffmpeg; src_framegen; src_vulkan; src_venv
    stage "the payload SDK"
    need_sdk; need_native_tool
    need tools; need radv
    # wrc resolves localized user32 resources beside the host tools.
    make -C "$PW/.deps/wine-tools/build" -j"$jobs" nls/all
    cd "$PW"
    local sdk=$PW/.deps/ps5-native-app-boilerplate/.deps/native/ps5-payload-sdk work=$PW/.deps/wine-ps5
    # GnuTLS and nettle for Wine's schannel: without them a game's HTTPS through Windows'
    # own networking (WinHTTP, WinINet, libcurl's schannel) failed with SEC_E_SECPKG_NOT_FOUND
    # ("no schannel support"), as World of Tanks' web services did. build_wine_ps5.sh links
    # libgnutls.prx and secur32 when they're there; package_release.sh ships them.
    stage "TLS for Wine's schannel"
    tools/build_tls_ps5.sh --sdk "$sdk" --jobs "$jobs"
    stage "Wine for the PS5"
    bash "$here/tools/build-vulkan-heap.sh" "$B/PS5_PayloadSDK" "$B/vulkan-heap"
    PC5_HEAP_DIR="$B/vulkan-heap" PC5_PLATFORM_SRC="$B/PS5_PayloadSDK/platform/src" \
    PATH="$B/venv/bin:$PATH" tools/build_wine_ps5.sh --source "$PW/.deps/wine/source" \
        --host-tools "$PW/.deps/wine-tools/build" --prx-foundation "$B/prx-foundation" \
        --radv "$B/PS5_Vulkan" --ffmpeg-source "$PW/.deps/ffmpeg/source" --framegen "$B/ps5-framegen" --jobs "$jobs" ||
        { # what make stopped on, last, where the log's end shows it
          echo "-- the errors in .deps/wine-ps5/make.log:"
          grep -E "error:|\] Error [0-9]|No rule to make|undefined (symbol|reference)" "$work/make.log" | tail -25
          return 1; }
    # The link is skipped, not failed, when something it needs is missing: check what it made.
    for module in ntdll win32u winevulkan libvulkan winedmo winegstreamer libgnutls; do
        [[ -f $work/prx/sce_module/$module.prx ]] ||
            { echo "no $module.prx: see the prx section of .deps/wine-ps5/report.json" >&2; return 1; }
    done
    grep -q '"framegen": "[0-9a-f]\{40\}"' "$work/report.json" ||
        { echo "libvulkan.prx was linked without frame generation: see .deps/wine-ps5/prx/libvulkan.link.log" >&2; return 1; }
    /usr/lib/llvm-18/bin/llvm-nm --defined-only "$work/prx/libvulkan.shared.elf" |
        grep -E ' [tT] pc5_heap_report$' >/dev/null ||
        { echo "libvulkan.prx lacks the PC5 Vulkan heap" >&2; return 1; }
    ls "$work/prx/sce_module"
    # The native WoW64 CPU's PS5 module, against this Wine, with the title's import stubs less
    # the two WebKit libraries it must not import.
    [[ -e $work/source/.git ]] || echo "gitdir: $PW/.deps/wine/source/.git" > "$work/source/.git"
    local stubs=$B/title-stubs
    rm -rf "$stubs" && mkdir -p "$stubs"
    find "$sdk/target/lib" -maxdepth 1 -name '*.so' ! -name libkernel_web.so ! -name libScePosixForWebKit.so \
        -exec cp {} "$stubs/" \;
    stage "the native CPU's PS5 module"
    rm -rf "$PW/.deps/wow64native/ps5"
    tools/build_wow64native.sh --ps5-only --output "$PW/.deps/wow64native" --ps5-sdk "$sdk" --ps5-wine "$work" \
        --ps5-ntdll "$work/prx/ntdll.shared.elf" --ps5-foundation "$B/prx-foundation" --ps5-stubs "$stubs"
}

step_dxvk() {
    # 64- and 32-bit, each into $B/dxvk/x64 and $B/dxvk/x32, as DXVK's own releases lay them out.
    src_pw; src_dxvk; src_venv
    local arch out=$B/dxvk
    rm -rf "$out"
    for arch in 64 32; do
        stage "DXVK $arch-bit ($([[ $arch == 64 ]] && echo 1 || echo 2) of 2)"
        rm -rf "$B/dxvk-build.w$arch"
        (cd "$B/dxvk-source" && "$B/venv/bin/meson" setup --cross-file "build-win$arch.txt" \
            -Dc_args="-DPC5_TELEMETRY=$PC5_TELEMETRY" -Dcpp_args="-DPC5_TELEMETRY=$PC5_TELEMETRY" --buildtype release --strip \
            --prefix "$out" --bindir "x$arch" --libdir "x$arch" -Dbuild_id=false "$B/dxvk-build.w$arch")
        ninja -C "$B/dxvk-build.w$arch" -j"$jobs" install
    done
    for arch in 64 32; do
        for dll in d3d8 d3d9 d3d10core d3d11 dxgi; do
            [[ -f $out/x$arch/$dll.dll ]] || { echo "no x$arch/$dll.dll" >&2; return 1; }
        done
    done
    rm -f "$out"/x*/*.dll.a
    cp "$B/dxvk-source/LICENSE" "$out/LICENSE"
    echo "$DXVK_NAME" > "$out/NAME"
    # OpenAL Soft beside it: $out/openal/x64 and x32 hold OpenAL32.dll, its runtimes linked in.
    src_openal
    local cpu
    for arch in 64 32; do
        stage "OpenAL Soft $arch-bit ($([[ $arch == 64 ]] && echo 1 || echo 2) of 2)"
        [[ $arch == 64 ]] && cpu=x86_64 || cpu=i686
        printf '%s\n' "set(CMAKE_SYSTEM_NAME Windows)" "set(CMAKE_SYSTEM_PROCESSOR $cpu)" \
            "set(CMAKE_C_COMPILER $cpu-w64-mingw32-gcc-posix)" "set(CMAKE_CXX_COMPILER $cpu-w64-mingw32-g++-posix)" \
            "set(CMAKE_RC_COMPILER $cpu-w64-mingw32-windres)" "set(CMAKE_FIND_ROOT_PATH /usr/$cpu-w64-mingw32)" \
            "set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)" "set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)" \
            "set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)" > "$B/openal-win$arch.cmake"
        rm -rf "$B/openal-build.w$arch"
        cmake -S "$B/openal-soft" -B "$B/openal-build.w$arch" -G Ninja -DCMAKE_TOOLCHAIN_FILE="$B/openal-win$arch.cmake" \
            -DCMAKE_BUILD_TYPE=Release -DLIBTYPE=SHARED -DALSOFT_UTILS=OFF -DALSOFT_EXAMPLES=OFF -DALSOFT_INSTALL=OFF \
            -DALSOFT_EMBED_HRTF_DATA=ON -DALSOFT_REQUIRE_WASAPI=ON -DALSOFT_STATIC_LIBGCC=ON -DALSOFT_STATIC_STDCXX=ON \
            -DALSOFT_STATIC_WINPTHREAD=ON
        ninja -C "$B/openal-build.w$arch" -j"$jobs" OpenAL
        mkdir -p "$out/openal/x$arch"
        cp "$B/openal-build.w$arch/OpenAL32.dll" "$out/openal/x$arch/OpenAL32.dll"
        "$cpu-w64-mingw32-strip" "$out/openal/x$arch/OpenAL32.dll"
        # Nothing but Windows' own DLLs: a MinGW runtime left out would be missing on the console.
        if "$cpu-w64-mingw32-objdump" -p "$out/openal/x$arch/OpenAL32.dll" | grep -i "DLL Name:" | grep -qi "libgcc\|libstdc\|libwinpthread"; then
            echo "build.sh: OpenAL32.dll ($arch-bit) needs a MinGW runtime DLL" >&2; return 1
        fi
    done
    cp "$B/openal-soft/COPYING" "$out/openal/COPYING"
    ls -l "$out"/x64 "$out"/x32 "$out"/openal/x64 "$out"/openal/x32
}

step_vkd3d() {
    # 64- and 32-bit into $B/vkd3d/vkd3d-proton-<version>.tar.zst, laid out as VKD3D-Proton's own
    # releases are (its package-release.sh: x64/ and x86/).
    src_pw; src_vkd3d; src_venv
    local arch out=$B/vkd3d stage
    rm -rf "$out"
    stage=$out/vkd3d-proton-$VKD3D_VERSION
    for arch in 64 86; do
        stage "VKD3D-Proton $([[ $arch == 64 ]] && echo '64-bit (1' || echo '32-bit (2') of 2)"
        rm -rf "$B/vkd3d-build.x$arch"
        (cd "$B/vkd3d-proton-source" && "$B/venv/bin/meson" setup --cross-file "build-win${arch/86/32}.txt" \
            -Dc_args="-DPC5_TELEMETRY=$PC5_TELEMETRY" -Dcpp_args="-DPC5_TELEMETRY=$PC5_TELEMETRY" \
            --buildtype release --strip --prefix "$stage" --bindir "x$arch" --libdir "x$arch" "$B/vkd3d-build.x$arch")
        ninja -C "$B/vkd3d-build.x$arch" -j"$jobs" install
        find "$stage/x$arch" -type f ! -name '*.dll' -delete
        for dll in d3d12 d3d12core; do
            [[ -f $stage/x$arch/$dll.dll ]] || { echo "no x$arch/$dll.dll" >&2; return 1; }
        done
    done
    tar -C "$out" --sort=name --owner=0 --group=0 --numeric-owner --mtime=2026-10-22 \
        -c "vkd3d-proton-$VKD3D_VERSION" | zstd -q -19 -T0 -o "$out/vkd3d-proton-$VKD3D_VERSION.tar.zst"
    rm -rf "$stage"
    echo "$VKD3D_NAME" > "$out/NAME"
    ls -l "$out"
}

step_zink() {
    src_pw; src_zink; src_venv
    cd "$PW"
    local llvm
    llvm=$(value tools/build_mesa_zink.sh LLVM_MINGW_VERSION)
    # Its compiler, as tools/build_mesa_zink.sh pins it.
    download "$B/downloads/llvm-mingw-$llvm-ubuntu-22.04-x86_64.tar.xz" \
        "https://github.com/mstorsjo/llvm-mingw/releases/download/${llvm%-ucrt}/llvm-mingw-$llvm-ubuntu-22.04-x86_64.tar.xz" \
        "$(value tools/build_mesa_zink.sh LLVM_MINGW_SHA256)"
    # Its own memory note: the release link wants about 8 GiB a job.
    MESON=$B/venv/bin/meson PATH="$B/venv/bin:$PATH" bash tools/build_mesa_zink.sh --work "$B/mesa-zink" \
        --mesa "$B/mesa-zink-source" --llvm-mingw "$B/downloads/llvm-mingw-$llvm-ubuntu-22.04-x86_64.tar.xz" \
        --jobs "${PC5_ZINK_JOBS:-2}" --patches "$here/patches/zink"
    ls "$B/mesa-zink/artifacts"/*-windows
}

step_package() {
    src_pw
    stage "putting the pieces together"
    need title; need hostwine; need wineps5; need zink
    cd "$PW"
    rm -rf "$B/package"
    tools/package_release.sh --title "dist/$TITLE" --wine-ps5 .deps/wine-ps5 \
        --host-wine .deps/wine-host/install/usr \
        --cpu-dll .deps/wine-host/build/dlls/wowprospero/x86_64-windows/wowprospero.dll \
        --native-cpu .deps/wow64native --mesa-zink "$B/mesa-zink/artifacts" \
        --lapy-release build/native/lapy-helper-release.json --out "$B/package"
}

step_app() {
    src_pw; src_forwarder; src_mono; src_mono_source; src_fonts; src_gbe
    need hostwine; need dxvk; need vkd3d
    local app=$release/$TITLE
    [[ -d $B/package/PPSA99995 ]] || { echo "build.sh: package is not built: run tools/build.sh package first" >&2; return 1; }
    stage "copying the package"
    rm -rf "$app" "$release/$TITLE.zip"
    cp -a "$B/package/PPSA99995" "$app"
    # Built from a local FreeType copy (PROSPERO_FREETYPE_TARBALL): SOURCES.txt names it, as PARTS.txt does.
    if [[ -n ${PROSPERO_FREETYPE_TARBALL:-} ]]; then
        python3 - "$app/SOURCES.txt" "$(basename "$PROSPERO_FREETYPE_TARBALL")" \
            "$(sha256sum "$PROSPERO_FREETYPE_TARBALL" | cut -c1-64)" <<'EOF_SOURCES'
import re, sys
path, name, sha = sys.argv[1:]
text = open(path).read()
text, count = re.subn(r"^(FreeType \S+)  \S+\n  SHA-256 [0-9a-f]{64}\n",
                      lambda m: f"{m.group(1)}  from {name}, not the release archive\n  SHA-256 {sha}\n", text, flags=re.M)
if count != 1:
    sys.exit("build.sh: SOURCES.txt has no FreeType lines to correct")
open(path, "w").write(text)
EOF_SOURCES
    fi
    stage "art, the tiles' program, fonts and sounds"
    cp "$here/sce_sys/param.json" "$here/art/icon0.png" "$here/art/pic0.png" "$app/sce_sys/"
    # The home screen's background while PC5's tile is chosen (pic0) and while PC5 starts
    # (pic1): the background at 4K as BC7 in a DDS (tools/make-dds.c), as the shell reads it.
    mkdir -p "$B/art"
    python3 "$here/art/make-art.py" "$B/art" --background-4k "$B/art/background-4k.ppm" >/dev/null
    cc -std=c11 -O2 -o "$B/art/make-dds" "$here/tools/make-dds.c" "$here/title/pc5_dds.c" -lm
    "$B/art/make-dds" "$B/art/background-4k.ppm" "$app/sce_sys/pic0.dds" >/dev/null
    cp "$app/sce_sys/pic0.dds" "$app/sce_sys/pic1.dds"
    # The music the home screen plays while PC5's tile is chosen (ATRAC9), when there is one.
    if [[ -f $here/art/snd0.at9 ]]; then cp "$here/art/snd0.at9" "$app/sce_sys/"; fi
    mkdir -p "$app/pc5"
    bash "$here/tools/pc5-lsfg/local.sh" "$B/pc5-lsfg" "$app"
    stage "building the x64 FidelityFX provider"
    src_vkd3d
    python3 -B "$here/tools/pc5-fsr4/build.py" --out "$B/pc5-fsr4/generated"
    bash "$here/tools/pc5-ffx/build.sh" "$B"
    install -m 755 "$B/pc5-ffx/pc5_fsr4.dll" "$app/pc5/"
    install -m 644 "$here/tools/pc5-fsr4/AMD-LICENSE.md" "$app/LICENSES/AMD-FSR4.md"
    install -m 644 "$here/tools/pc5-lsfg/NOTICE.md" "$app/LICENSES/PC5-scaling.md"
    sed -i '/^ps5-framegen (frame generation in libvulkan.prx)/d' "$app/SOURCES.txt"
    cat "$here/tools/pc5-lsfg/NOTICE.md" >> "$app/SOURCES.txt"
    # The home screen tiles' program, which PC5 copies into each tile (pc5_home.c), and its licence.
    mkdir -p "$app/pc5/forwarder/sce_module" "$app/LICENSES/ps5-forwarder-format"
    cp "$B/ps5-forwarder-format/template/eboot.bin" "$app/pc5/forwarder/"
    cp "$B/ps5-forwarder-format/template/sce_module/libc.prx" "$app/pc5/forwarder/sce_module/"
    chmod 755 "$app/pc5/forwarder/eboot.bin" "$app/pc5/forwarder/sce_module/libc.prx"
    cp "$B/ps5-forwarder-format/LICENSE" "$app/LICENSES/ps5-forwarder-format/LICENSE"
    mkdir -p "$app/LICENSES/qrcodegen"
    cp "$here/title/third_party/qrcodegen/LICENSE" "$app/LICENSES/qrcodegen/LICENSE"
    mkdir -p "$app/LICENSES/dr_mp3"
    cp "$here/title/third_party/dr_mp3.LICENSE" "$app/LICENSES/dr_mp3/LICENSE"
    cp "$here/title/third_party/dr_mp3.NOTICE" "$app/LICENSES/dr_mp3/NOTICE"
    mkdir -p "$app/LICENSES/fribidi" "$app/LICENSES/noto-naskh-arabic"
    cp "$here/third_party/fribidi-1.0.18/COPYING" "$app/LICENSES/fribidi/COPYING"
    cp "$here/third_party/fribidi-1.0.18/PC5-NOTICE" "$app/LICENSES/fribidi/NOTICE"
    cp "$here/fonts/arabic/LICENSE" "$app/LICENSES/noto-naskh-arabic/LICENSE"
    cp "$here/fonts/arabic/NOTICE" "$app/LICENSES/noto-naskh-arabic/NOTICE"
    # PC5's text faces, with the letters of every language in lang/, and Chinese, Japanese and
    # Korean's own (fonts-<code>.bin, only the language in use is loaded); the languages' text,
    # which players may edit (pc5_i18n.h).
    python3 "$here/tools/make-font.py" "$app/pc5/fonts.bin" --lang "$here/lang" --cjk "$B/downloads/DroidSansFallbackFull.ttf" \
        --korean "$B/downloads/NotoSansKR-Regular.otf" "$B/downloads/NotoSansKR-Bold.otf"
    mkdir -p "$app/pc5/lang" "$app/LICENSES/noto-sans-kr"
    cp "$here"/lang/*.po "$app/pc5/lang/"
    cp "$B/downloads/NotoSansCJK-LICENSE" "$app/LICENSES/noto-sans-kr/LICENSE"
    # The startup sounds to choose from, on the controller's speaker when PC5 is opened (pc5_sound.h).
    mkdir -p "$app/pc5/sounds"
    cp "$here"/art/sounds/*.wav "$app/pc5/sounds/"
    # PC5's own pictures: its logo, the controller, the backdrop and the cover a game without one gets (pc5_ui.c).
    mkdir -p "$app/pc5/ui"
    cp "$here"/art/ui/* "$app/pc5/ui/"
    # Mozilla's roots as Debian ships them, for the covers' HTTPS (the console's own come first).
    for root in /usr/share/ca-certificates/mozilla/*.crt; do cat "$root"; echo; done > "$app/pc5/ca-certificates.crt"
    # The same roots for the games, where Wine's crypt32 reads them (prospero-win's Wine patch 0878):
    # without them a game's own HTTPS (an Unreal game's login, its servers) trusts nothing.
    mkdir -p "$app/win/wine/share/wine"
    cp "$app/pc5/ca-certificates.crt" "$app/win/wine/share/wine/ca-certificates.crt"
    python3 "$here/tools/make-prefix.py" --pw "$PW" --wine "$PW/.deps/wine-host/install/usr/bin/wine" \
        --cache-home "$B/downloads/prefix-cache" \
        --cpu-dll "$PW/.deps/wine-host/build/dlls/wowprospero/x86_64-windows/wowprospero.dll" \
        --vkd3d "$B/vkd3d/vkd3d-proton-$VKD3D_VERSION.tar.zst" --dxvk "$B/dxvk" \
        --mono "$B/downloads/wine-mono-$MONO_VERSION-x86.msi" --mono-version "$MONO_VERSION" --out "$app"
    # Alias builtin amd_ags_x64.dll as amd_ags_x64_rne.dll so games with a native proxy
    # amd_ags_x64.dll forwarding to amd_ags_x64_rne.dll (amd_ags_x64_rne=b) use Wine's AGS.
    if [[ -f "$app/win/wine/lib/wine/x86_64-windows/amd_ags_x64.dll" ]]; then
        cp "$app/win/wine/lib/wine/x86_64-windows/amd_ags_x64.dll" \
           "$app/win/wine/lib/wine/x86_64-windows/amd_ags_x64_rne.dll"
    fi
    # The DXVK the template has, which PC5 gives games installed with an earlier one (pc5_game.c).
    # DXVK and VKD3D-Proton by name: a game installed before either changed gets both again.
    # The name PC5 compares with a game's copy (pc5_prefix_dxvk), with a short hash of both
    # patch series: a new patch there reaches games installed before it, without remembering
    # to raise DXVK_NAME or VKD3D_NAME (2.1.4's DXVK patch 0006 didn't reach them).
    printf '%s vkd3d-proton-%s patches-%s\n' "$(cat "$B/dxvk/NAME")" "$(cat "$B/vkd3d/NAME")" \
        "$(printf '%s %s %s %s' "$PC5_TELEMETRY" "$(patches_id dxvk)" "$(patches_id vkd3d-proton)" "$(patches_id dxil-spirv)" | sha256sum | cut -c1-12)" > "$app/pc5/dxvk.txt"
    mkdir -p "$app/LICENSES/dxvk" "$app/LICENSES/wine-mono" "$app/LICENSES/openal-soft"
    cp "$B/dxvk/LICENSE" "$app/LICENSES/dxvk/LICENSE"
    cp "$B/dxvk/openal/COPYING" "$app/LICENSES/openal-soft/COPYING"
    cp "$B/downloads/wine-mono-$MONO_VERSION-COPYING" "$app/LICENSES/wine-mono/COPYING"
    # The fonts, beside Wine's own: Wine loads every font in that folder for every game.
    local fonts=$app/win/wine/share/wine/fonts unpacked=$B/fonts-liberation
    rm -rf "$unpacked" && mkdir -p "$unpacked"
    dpkg-deb -x "$B/downloads/fonts-liberation_$LIBERATION_VERSION-3_all.deb" "$unpacked"
    [[ $(ls "$unpacked"/usr/share/fonts/truetype/liberation/Liberation*.ttf | wc -l) == 12 ]] ||
        { echo "build.sh: fonts-liberation $LIBERATION_VERSION doesn't hold Liberation's 12 fonts" >&2; return 1; }
    cp "$unpacked"/usr/share/fonts/truetype/liberation/Liberation*.ttf "$B/downloads/DroidSansFallbackFull.ttf" "$fonts/"
    rm -rf "$unpacked"
    mkdir -p "$app/LICENSES/liberation-fonts" "$app/LICENSES/droid-sans-fallback"
    cp "$B/downloads/liberation-fonts-$LIBERATION_VERSION-LICENSE" "$app/LICENSES/liberation-fonts/LICENSE"
    cp "$B/downloads/DroidSansFallbackFull-NOTICE" "$app/LICENSES/droid-sans-fallback/NOTICE"
    # The Steam emulator: gbe_fork's regular (not experimental) steam_api DLLs, as its release
    # has them, and its licence.
    stage "the Steam emulator"
    rm -rf "$B/gbe" && mkdir -p "$B/gbe" "$app/pc5/steam" "$app/LICENSES/gbe_fork"
    7z x -y -o"$B/gbe" "$B/downloads/gbe_fork-$GBE_RELEASE-emu-win-release-vs22.7z" \
        release/regular/x64/steam_api64.dll release/regular/x86/steam_api.dll >/dev/null
    cp "$B/gbe/release/regular/x64/steam_api64.dll" "$B/gbe/release/regular/x86/steam_api.dll" "$app/pc5/steam/"
    { echo "$GBE_DLL64_SHA256  $app/pc5/steam/steam_api64.dll"; echo "$GBE_DLL32_SHA256  $app/pc5/steam/steam_api.dll"; } |
        sha256sum --check --status || { echo "build.sh: gbe_fork's DLLs aren't its $GBE_RELEASE release's" >&2; return 1; }
    # PC5's Steam Online proxy DLL (over gbe_fork as steam_api64_gbe.dll) for real Valve auth tickets.
    python3 "$here/tools/steam-online-proxy/gen_def.py" "$app/pc5/steam/steam_api64.dll" "$B/gbe/steam_api64.def"
    x86_64-w64-mingw32-gcc -shared -O2 -Wall -Wextra -Werror \
        "$here/tools/steam-online-proxy/pc5_steam_proxy.c" "$B/gbe/steam_api64.def" \
        -lws2_32 -static-libgcc -o "$app/pc5/steam/steam_api64_online.dll"
    x86_64-w64-mingw32-strip "$app/pc5/steam/steam_api64_online.dll"
    cp "$B/downloads/gbe_fork-$GBE_RELEASE-LICENSE" "$app/LICENSES/gbe_fork/LICENSE"
    rm -rf "$B/gbe"
    # XAudio2 and XACT come from the PS5 Wine build (its FAudio fix) with their debug data in,
    # five times their size: stripped as Wine's own install strips its modules. Wine's
    # builtin mark (the DOS stub's "Wine builtin DLL") stays.
    stage "stripping XAudio2 and XACT"
    local dll format
    while IFS= read -r -d '' dll; do
        format=$(x86_64-w64-mingw32-objdump -f "$dll" | sed -n 's/.*file format //p')
        case $format in
            pei-x86-64) x86_64-w64-mingw32-strip "$dll" ;;
            pei-i386) i686-w64-mingw32-strip "$dll" ;;
            *) echo "build.sh: $dll is $format, not a PE module" >&2; return 1 ;;
        esac
        [[ $(head -c 80 "$dll" | tail -c 16) == "Wine builtin DLL" ]] ||
            { echo "build.sh: $dll lost Wine's builtin mark" >&2; return 1; }
    done < <(find "$app" -type f \( -name 'xaudio2_*.dll' -o -name 'xactengine*.dll' \) -print0)
    # The tiles PC5 makes as apps of their own change the title ID in a copy of lapy.elf
    # (title/pc5_tile.c): it must be where PC5 looks for it.
    python3 "$here/tools/lapy-title.py" "$app/lapy.elf" PPSA99437
    stage "zipping the app"
    python3 "$here/tools/make-app.py" "$app" "$release/$TITLE.zip" --repo "$here" --pw "$PW"
    # Wine Mono's source (300 MB) is released beside the app, as it came: a file of its own.
    ln -f "$B/downloads/wine-mono-$MONO_VERSION-src.tar.xz" "$release/" 2>/dev/null ||
        cp "$B/downloads/wine-mono-$MONO_VERSION-src.tar.xz" "$release/"
}

step_bundle() {
    # Every part at the commit it was built from, as the build fetched it, in one archive.
    step_sources
    need radv
    local stage=$B/bundle/PPSA11018-sources out=$release/$TITLE-sources.tar.xz zink=$PW/tools/build_mesa_zink.sh
    rm -rf "$B/bundle" && mkdir -p "$stage"
    part() { # name repo commit [what]
        mkdir -p "$stage/$1"
        git -C "$2" archive --format=tar "$3" | tar -x -C "$stage/$1"
        printf '%-28s %s at %s\n' "$1/" "${4:-$(git -C "$2" remote get-url origin 2>/dev/null || echo "$2")}" "$3" >> "$stage/PARTS.txt"
    }
    printf 'The source of PC5 (%s) as built: each folder below is one project at the commit used.\n\n' "$TITLE" \
        > "$stage/PARTS.txt"
    if [[ -d $here/.git ]]; then
        part PC5 "$here" HEAD "https://github.com/iStifix/PC5"
    else
        mkdir -p "$stage/PC5"
        tar -C "$here" --exclude=./.build --exclude=./release --exclude=./.pc5-build --exclude=./external \
            --exclude='*.ngp' --exclude='*.[Dd][Ll][Ll]' --exclude='*.zip' --exclude='__pycache__' \
            -cf - . | tar -x -C "$stage/PC5"
        printf '%-28s %s\n' "PC5/" "https://github.com/iStifix/PC5 (this build's own folder)" >> "$stage/PARTS.txt"
    fi
    part prospero-win "$PW" HEAD "prospero-win v0.2.0 with PC5's patch and title/ (git log names them)"
    part wine "$PW/.deps/wine/source" "$(wine_commit)" "$WINE_URL"
    part ps5-native-app-boilerplate "$PW/.deps/ps5-native-app-boilerplate" "$(pin "$PW/tools/build_native.sh" pin)" "$BOILERPLATE_URL"
    part prx-foundation "$B/prx-foundation" "$(pin "$PW/tools/build_wine_ps5.sh" MODULE_EXPORTS_COMMIT)" "$BOILERPLATE_URL"
    part ffmpeg "$PW/.deps/ffmpeg/source" "$(pin "$PW/tools/build_ffmpeg_ps5.sh" FFMPEG_COMMIT)" \
        "$(value "$PW/tools/build_ffmpeg_ps5.sh" FFMPEG_URL) (FFmpeg $(value "$PW/tools/build_ffmpeg_ps5.sh" FFMPEG_VERSION), its LGPL parts built: winedmo.prx and winegstreamer.prx)"
    part ps5-framegen "$B/ps5-framegen" "$(pin "$PW/tools/link_radv_prx.sh" FRAMEGEN_COMMIT)" \
        "$(value "$PW/tools/link_radv_prx.sh" FRAMEGEN_URL) (historical build dependency, superseded by the PC5 LSFG bridge)"
    part PS5_Vulkan "$B/PS5_Vulkan" "$VULKAN_COMMIT" "$VULKAN_URL"
    part PS5_Mesa-radv "$B/PS5_Mesa" "$(pin "$B/PS5_Vulkan/tools/build-radv.sh" mesa_revision)" \
        "$MESA_URL (RADV, built with PC5's patches/radv applied)"
    part PS5_Mesa-zink "$B/mesa-zink-source" "$(pin "$zink" MESA_COMMIT)" "$MESA_URL"
    part PS5_PayloadSDK "$B/PS5_PayloadSDK" "$(pin "$B/PS5_Vulkan/tools/setup-native-dependencies.sh" sdk_revision)" "$SDK_FORK_URL"
    part PS5-Lapy-JB-Daemon "$B/lapy" "$LAPY_COMMIT" "$LAPY_URL"
    part ps5-forwarder-format "$B/ps5-forwarder-format" "$FORWARDER_COMMIT" \
        "$FORWARDER_URL (the home screen tiles' program and psfwd)"
    part QR-Code-generator "$B/qrcodegen" "$QRCODEGEN_COMMIT" "$QRCODEGEN_URL (Report on GitHub's QR codes)"
    part gbe_fork "$B/gbe_fork" "$GBE_COMMIT" \
        "$GBE_SOURCE_URL (tag $GBE_RELEASE; the app's pc5/steam is its release build, unchanged)"
    mkdir -p "$stage/vkd3d-proton"
    tar -C "$B/vkd3d-proton-source" --exclude=.git -cf - . | tar -x -C "$stage/vkd3d-proton"
    printf '%-28s %s at %s (tag v%s), with its submodules and PC5'"'"'s patches/vkd3d-proton applied\n' \
        "vkd3d-proton/" "$VKD3D_SOURCE_URL" "$VKD3D_SOURCE_COMMIT" "$VKD3D_VERSION" >> "$stage/PARTS.txt"
    mkdir -p "$stage/freetype"
    cp -a "$B/freetype-src/." "$stage/freetype/"
    local ft_from="its release archive"
    # A local copy in place of the release archive (PROSPERO_FREETYPE_TARBALL): named as it is.
    [[ -n ${PROSPERO_FREETYPE_TARBALL:-} ]] &&
        ft_from="from $(basename "$PROSPERO_FREETYPE_TARBALL"), SHA-256 $(sha256sum "$PROSPERO_FREETYPE_TARBALL" | cut -c1-64), not the release archive"
    printf '%-28s %s\n' "freetype/" "FreeType $(sed -n 's/^FREETYPE_VERSION=//p' "$PW/tools/build_wine_ps5.sh") ($ft_from; libfreetype.prx was built from it)" >> "$stage/PARTS.txt"
    mkdir -p "$stage/zlib"
    cp -a "$B/PS5_Vulkan/.deps/work/radv-src/subprojects/"zlib-*/. "$stage/zlib/"
    printf '%-28s %s\n' "zlib/" "zlib, the subproject RADV's shader cache was built with" >> "$stage/PARTS.txt"
    cp "$B/downloads/mbedtls-$MBEDTLS_VERSION.tar.bz2" "$stage/"
    printf '%-28s %s (the source of the app'"'"'s pc5/mono, Wine Mono %s: released beside this archive)\n' \
        "wine-mono-$MONO_VERSION-src.tar.xz" "$MONO_SOURCE_URL" "$MONO_VERSION" >> "$stage/PARTS.txt"
    printf '%-28s %s\n' "mbedtls-$MBEDTLS_VERSION.tar.bz2" "$MBEDTLS_URL" >> "$stage/PARTS.txt"
    mkdir -p "$stage/dxvk"
    tar -C "$B/dxvk-source" --exclude=.git -cf - . | tar -x -C "$stage/dxvk"
    printf '%-28s %s at %s (tag v2.6.2-prospero3), with its submodules and PC5'"'"'s patches/dxvk applied\n' \
        "dxvk/" "$DXVK_URL" "$DXVK_COMMIT" >> "$stage/PARTS.txt"
    mkdir -p "$stage/openal-soft"
    tar -C "$B/openal-soft" --exclude=.git -cf - . | tar -x -C "$stage/openal-soft"
    printf '%-28s %s at %s (tag 1.24.3), built as it is\n' "openal-soft/" "$OPENAL_URL" "$OPENAL_COMMIT" >> "$stage/PARTS.txt"
    printf 'PC5/README.md says how to build the app from these with PC5/tools/build.sh.\n' >> "$stage/PARTS.txt"
    rm -f "$out" "$out.part"
    # xz on every CPU, in the 24 MiB blocks it used on two (three times -6's dictionary).
    tar -C "$B/bundle" --sort=name --owner=0 --group=0 --numeric-owner --mtime=2026-10-22 -cf - PPSA11018-sources |
        xz -6 -T0 --block-size=$((24 << 20)) > "$out.part"
    mv "$out.part" "$out"
    rm -rf "$B/bundle"
    ls -l "$out"
}

# ---- keys, paths and the work kept --------------------------------------------------

# The commands of a piece, as its key takes them: the names of its stages are only what its
# line a minute says, so changing them builds nothing again.
commands() { declare -f "$@" | grep -v '^ *stage '; }
# A file's or a folder's id in prospero-win as patched (git's own hash of its content).
pwid() { git -C "$PW" rev-parse "HEAD:$1"; }
# The patches in one of PC5's patch folders.
patches_id() { cat "$here/patches/$1"/*.patch | sha256sum | cut -c1-64; }
key_of() { # piece
    local hash
    case $1 in
    # Zink as GitHub's build has kept it since 1.6: Mesa and llvm-mingw as prospero-win pins them.
    # Since 2.2.6 with PC5's patches/zink on it.
    zink) echo "zink-$(cat "$PW/tools/build_mesa_zink.sh" "$PW/tools/mesa_zink_manifest.py" "$here/patches/zink"/*.patch |
                     sha256sum | cut -c1-16)"; return ;;
    title) hash=$(printf '%s\n' "trace=$PC5_TRACE" "$(git -C "$PW" rev-parse 'HEAD^{tree}')" "$BOILERPLATE_URL" "$LAPY_URL" "$LAPY_COMMIT" \
                  "$MBEDTLS_VERSION" "$(commands step_title need_sdk)" \
                  "$(find "$here/third_party/fribidi-1.0.18" -type f -print0 | sort -z | xargs -0 cat | sha256sum | cut -c1-64)" \
                  "$(sha256sum "$here/tools/build-fribidi.sh" | cut -c1-64)") ;;
    radv) hash=$(printf '%s\n' "trace=$PC5_TRACE" "$VULKAN_COMMIT" "$(patches_id radv)" "$(pwid tools/mesa_zink_requirements.txt)" \
                 "$(commands step_radv radv_revision radv_cache_revision)") ;;
    tools) hash=$(printf '%s\n' "$WINE_URL" "$(pwid wine)" "$(pwid tools)" "$(commands step_tools)") ;;
    hostwine) hash=$(printf '%s\n' "$WINE_URL" "$(pwid wine)" "$(pwid tools)" "$(commands step_hostwine)") ;;
    wineps5) hash=$(printf '%s\n' "$WINE_URL" "$(pwid wine)" "$(pwid tools)" "$(key_of radv)" "$(key_of tools)" \
                    "$(patches_id vulkan-heap)" "$(sha256sum "$here/tools/build-vulkan-heap.sh" | cut -c1-64)" \
                    "$BOILERPLATE_URL" "$(commands step_wineps5 need_sdk need_native_tool)") ;;
    dxvk) hash=$(printf '%s\n' "telemetry=$PC5_TELEMETRY" "$DXVK_URL" "$DXVK_COMMIT" "$DXVK_NAME" "$(patches_id dxvk)" "$OPENAL_URL" "$OPENAL_COMMIT" \
                 "$(pwid tools/mesa_zink_requirements.txt)" "$(commands step_dxvk)") ;;
    vkd3d) hash=$(printf '%s\n' "telemetry=$PC5_TELEMETRY" "$VKD3D_SOURCE_URL" "$VKD3D_SOURCE_COMMIT" "$VKD3D_VERSION" "$VKD3D_NAME" \
                  "$(patches_id vkd3d-proton)" "$(patches_id dxil-spirv)" "$(pwid tools/mesa_zink_requirements.txt)" "$(commands step_vkd3d)") ;;
    *) echo "build.sh: $1 has no key (pieces with one: $KEYED)" >&2; return 2 ;;
    esac
    echo "$1-$(printf '%s\n' "$hash" "$(cat "$here/tools/packages.txt")" | sha256sum | cut -c1-16)"
}
# What a piece leaves for the pieces after it: GitHub's build keeps these under its key.
paths_of() { # piece
    local w=$PW/.deps/wine-ps5
    case $1 in
    title) printf '%s\n' "$PW/dist/$TITLE" "$PW/build/native/lapy-helper-release.json" ;;
    radv) printf '%s\n' "$B/PS5_Vulkan/.deps/native" "$B/PS5_Vulkan/.deps/work/radv-src/subprojects/zlib-*" ;;
    tools) printf '%s\n' "$PW/.deps/wine-tools/build" ;;
    hostwine) printf '%s\n' "$PW/.deps/wine-host/install" "$PW/.deps/wine-host/build/dlls/wowprospero" \
                  "$PW/.deps/wow64native/x86_64-windows" "$PW/.deps/wow64native/x86_64-unix" ;;
    # The modules, and the licence texts packaging takes from Wine's and FreeType's sources.
    wineps5) printf '%s\n' "$w/prx" "$w/pe" "$w/report.json" "$w/source/LICENSE" "$w/source/COPYING.LIB" \
                 "$w/source/AUTHORS" "$w/source/NOTICES.md" "$w/source/libs/*/LICENSE*" "$w/source/libs/*/COPYING*" \
                 "$w/source/libs/*/COPYRIGHT*" "$w/freetype/src/LICENSE.TXT" "$w/freetype/src/docs/FTL.TXT" \
                 "$PW/.deps/wow64native/ps5" ;;
    dxvk) printf '%s\n' "$B/dxvk" ;;
    vkd3d) printf '%s\n' "$B/vkd3d" ;;
    zink) printf '%s\n' "$B/mesa-zink/artifacts" ;;
    *) echo "build.sh: $1 leaves nothing kept (pieces that do: $KEYED)" >&2; return 2 ;;
    esac
}
# What a piece keeps to build again incrementally: Wine's trees and objects, which make
# rebuilds only where a change of the series reaches (the scripts keep a file that is the
# same as before at its old time). Wine's tools too: everything the PS5 Wine generates and
# links depends on them, so a tool made again, even the same, would make it all again.
work_of() { # piece
    case $1 in
    tools) printf '%s\n' "$PW/.deps/wine-tools/source" "$PW/.deps/wine-tools/build" ;;
    hostwine) printf '%s\n' "$PW/.deps/wine-host/source" "$PW/.deps/wine-host/build" ;;
    wineps5) printf '%s\n' "$PW/.deps/wine-ps5/source" "$PW/.deps/wine-ps5/build" "$PW/.deps/wine-ps5/ffmpeg" \
                 "$PW/.deps/wine-ps5/freetype" ;;
    *) ;;
    esac
}
# The compilers installed: work made with others is not built on.
toolchain() {
    { dpkg-query -W -f '${Package} ${Version}\n' 'gcc*' 'g++*' 'binutils*' 'clang*' 'lld*' 'llvm*' 'mingw-w64*' \
        2>/dev/null || true; } | awk 'NF == 2' | sort | sha256sum | cut -c1-16
}
# prospero-win as patched, quietly: the keys read it.
quiet_pw() {
    # A function on the left of || disables errexit for its entire body.
    # Prepare in an independent shell so a failed patch or generator can
    # never publish a cache stamp for a partially applied series.
    local rc
    set +e
    (set -e; src_pw) > "$B/logs/prospero-win.log" 2>&1
    rc=$?
    set -e
    if ((rc)); then tail -25 "$B/logs/prospero-win.log" >&2; exit "$rc"; fi
}

case ${1:-} in
pair)
    [[ $# == 1 ]] || { echo "usage: tools/build.sh pair" >&2; exit 2; }
    exec python3 "$here/tools/build-pair.py" "$release" "$B" ;;
key) shift; quiet_pw; for piece; do key_of "$piece"; done; exit 0 ;;
paths) shift; for piece; do paths_of "$piece"; done; exit 0 ;;
work) shift; for piece; do work_of "$piece"; done; exit 0 ;;
toolchain) toolchain; exit 0 ;;
ci)
    quiet_pw
    for piece in $KEYED; do
        echo "$piece=$(key_of "$piece")"
        printf '%s_paths<<EOF_PATHS\n%s\nEOF_PATHS\n' "$piece" "$(paths_of "$piece")"
        printf '%s_work<<EOF_PATHS\n%s\nEOF_PATHS\n' "$piece" "$(work_of "$piece")"
    done
    echo "version=$(sed -n 's/^#define PC5_VERSION "\(.*\)"/\1/p' "$here/title/pc5.h")"
    exit 0 ;;
esac

# ---- the build ------------------------------------------------------------------------
steps=" ${*:-$STEPS} "
for s in $steps; do [[ " $STEPS " == *" $s "* ]] || { echo "unknown piece: $s (pieces: $STEPS; commands: $COMMANDS)" >&2; exit 2; }; done
want() { [[ $steps == *" $1 "* ]]; }
# The packages, but for fetching and archiving the sources, which need only git, curl and xz.
if [[ $steps != " sources " && $steps != " bundle " && $steps != " sources bundle " ]]; then
    missing=$(for package in $(cat "$here/tools/packages.txt"); do dpkg -s "$package" >/dev/null 2>&1 || echo "$package"; done)
    [[ -z $missing ]] || { echo "build.sh: missing packages: $(echo $missing). Install them with: apt-get install -y \$(cat tools/packages.txt)" >&2; exit 2; }
    # Clang 18 for every PS5 build: the payload SDK otherwise takes the newest LLVM it finds
    # (Debian 13's default is 19), and the boilerplate's wrapper wants 18.
    export LLVM_CONFIG=/usr/lib/llvm-18/bin/llvm-config PS5_CLANG=/usr/lib/llvm-18/bin/clang
    [[ -x $LLVM_CONFIG && -x $PS5_CLANG ]] || { echo "build.sh: no Clang 18 in /usr/lib/llvm-18 (packages clang-18, llvm-18)" >&2; exit 2; }
fi
mkdir -p "$release"

# What a piece is doing now, for its line a minute: the stage it named last (stage), and the
# count its build tool keeps where it keeps one: ninja's own, or the files Wine's make has
# compiled out of the objects its makefile names (the share only when it started from none).
stage() { echo "-- $*"; }
newer() { [[ -f $1 && $(stat -c %Y "$1") -ge $started_at ]]; }
wine_count() { # work dir
    local made total
    made=$(grep -c -- ' -c -o ' "$1/make.log" 2>/dev/null || true)
    total=$(grep -c '^[^ #][^ ]*\.o:' "$1/build/Makefile" 2>/dev/null || true)
    last=$(grep -- ' -c -o ' "$1/make.log" 2>/dev/null | tail -1 | sed -n 's/.* -c -o \([^ ]*\).*/\1/p' | cut -d/ -f1-2)
    if [[ ${fresh_build:-0} == 1 && ${total:-0} -gt 0 ]]; then
        printf 'compiling %6d of %d files (%d%%)  %s' "$made" "$total" $(( made * 100 / total )) "$last"
    else
        printf 'compiling %6d files  %s' "$made" "$last"
    fi
}
ninja_count() { # log...
    local log line
    log=$(ls -t "$@" 2>/dev/null | head -1)
    line=$(grep -ao '^\[[0-9]*/[0-9]*\]' "$log" 2>/dev/null | tail -1 | tr -d '[]')
    [[ -n $line ]] && printf 'ninja %d of %d (%d%%)' "${line%/*}" "${line#*/}" $(( ${line%/*} * 100 / ${line#*/} ))
}
doing() { # piece
    local log=$B/logs/$1.log now w
    now=$(grep -a '^-- ' "$log" 2>/dev/null | tail -1 | cut -c4-)
    case $1 in
    tools|hostwine)
        [[ $1 == tools ]] && w=$PW/.deps/wine-tools || w=$PW/.deps/wine-host
        if [[ $now != "Wine's tools" && $now != "Wine's Windows side" ]]; then :
        elif newer "$w/install.log"; then
            # make install's copies, then (its log quiet) build_host_wine.sh strips the modules.
            if (( $(date +%s) - $(stat -c %Y "$w/install.log") > 20 )); then now="stripping the modules"
            else now="installing  $(grep -c '^tools/install ' "$w/install.log") of $(grep -c "^$(printf '\t')tools/install " "$w/build/Makefile") copies"
            fi
        elif newer "$w/make.log"; then now=$(wine_count "$w")
        elif newer "$w/configure.log"; then now=configuring
        fi ;;
    wineps5)
        w=$PW/.deps/wine-ps5
        if [[ $now == "Wine for the PS5" ]]; then
            if newer "$w/make.log" && ! grep -q '\.prx: built=' "$log"; then now="Wine $(wine_count "$w")"
            elif grep -q '\.prx: built=' "$log"; then now="linking $(grep -a '\.prx: built=' "$log" | tail -1 | cut -d: -f1)"
            elif newer "$w/configure.log"; then now="Wine: configuring"
            elif newer "$w/ffmpeg/make.log"; then now="FFmpeg: compiling $(grep -c '^CC' "$w/ffmpeg/make.log") files"
            fi
        fi ;;
    radv)
        # build-radv.sh builds Mesa's shader compiler for this computer first, then RADV.
        w=$(ls -t "$B"/PS5_Vulkan/.deps/work/*.log 2>/dev/null | head -1)
        if [[ -n $w ]] && newer "$w"; then
            [[ $w == *clc* ]] && now="Mesa's shader compiler (1 of 2)" || now="RADV (2 of 2)"
            now="$now  $(ninja_count "$w")"
        fi ;;
    dxvk|vkd3d|zink) now="${now:-$1}  $(ninja_count "$log")" ;;
    esac
    echo "${now:-starting}"
}
# One piece: its output in its log, a line a minute on screen with what it is doing, and its
# log's end when it fails.
run() { # piece
    local step=$1 started=$SECONDS status=0 pid minutes=0
    started_at=$(date +%s) fresh_build=0
    # Wine for this computer from nothing: its makefile's objects are what it will compile.
    [[ $step != hostwine || -n $(find "$PW/.deps/wine-host/build" -name '*.o' -print -quit 2>/dev/null) ]] || fresh_build=1
    printf '==> %-9s started %s\n' "$step" "$(date +%H:%M)"
    # In a subshell of its own, so a failing command stops the piece (set -e) and a cd stays in it.
    ( set -euo pipefail; "step_$step" ) > "$B/logs/$step.log" 2>&1 &
    pid=$!
    while kill -0 "$pid" 2>/dev/null; do
        sleep 5
        if (( SECONDS - started >= (minutes + 1) * 60 )) && kill -0 "$pid" 2>/dev/null; then
            minutes=$(( (SECONDS - started) / 60 ))
            printf '    %3d min  %s\n' "$minutes" "$(doing "$step" | cut -c1-110)"
        fi
    done
    wait "$pid" || status=$?
    if (( status == 0 )); then
        printf '==> %-9s done (%d min)\n' "$step" $(( (SECONDS - started + 59) / 60 ))
    else
        printf '==> %-9s FAILED, the end of %s/logs/%s.log:\n' "$step" "$B" "$step"
        tail -25 "$B/logs/$step.log"
        exit 1
    fi
}
# Whether a piece was built here from the key it has now, with what it leaves still there.
current() { # piece key
    local path
    [[ $(cat "$B/stamps/$1" 2>/dev/null) == "$2" ]] || return 1
    for path in $(paths_of "$1"); do compgen -G "$path" >/dev/null || return 1; done
}

for s in $STEPS; do
    want "$s" || continue
    if [[ " $KEYED " == *" $s "* ]]; then
        quiet_pw
        key=$(key_of "$s")
        if current "$s" "$key"; then
            printf '==> %-9s up to date (%s)\n' "$s" "$key"
            continue
        fi
        rm -f "$B/stamps/$s"
        run "$s"
        echo "$key" > "$B/stamps/$s"
    else
        run "$s"
    fi
done
for made in "$TITLE.zip" "$TITLE-sources.tar.xz" "wine-mono-$MONO_VERSION-src.tar.xz"; do
    if { [[ $made != "$TITLE-sources.tar.xz" ]] && want app; } || { [[ $made == "$TITLE-sources.tar.xz" ]] && want bundle; }; then
        echo "==> $release/$made: $(du -h "$release/$made" | cut -f1), SHA-256 $(sha256sum "$release/$made" | cut -c1-16)…"
    fi
done
