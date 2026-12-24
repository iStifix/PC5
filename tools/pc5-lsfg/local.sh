#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Called only while assembling local titles. No PE is loaded on the host.
set -euo pipefail
umask 077
check() { [[ $(sha256sum < "$1" | cut -d' ' -f1) == "$2" ]]; }
source_hash=91bf76c28891de37b93ebf34c21b4f195da518a0a6f69e9f5dd642e04bb0d540
graph_hash=0d8341ea6857976b2abaf688f0465b159ee604e9548046d01bcb9af3754e0d65

local_path() {
    if [[ $1 =~ ^[a-zA-Z]:[/\\] ]] && command -v wslpath >/dev/null; then
        wslpath -u "$1"
    else
        printf '%s\n' "$1"
    fi
}

# Search known Steam roots, then the libraries recorded by Steam. Paths
# are data only. Never source libraryfolders.vdf or execute the DLL.
steam_dll() {
    local root entry path dll
    local -a roots=("$HOME/.local/share/Steam" "$HOME/.steam/root" "$HOME/.steam/steam"
                    "$HOME/.var/app/com.valvesoftware.Steam/.local/share/Steam"
                    /mnt/[a-z]/{"Program Files (x86)/Steam","Program Files/Steam",Steam,SteamLibrary})
    for root in "${roots[@]}"; do
        [[ -f $root/steamapps/libraryfolders.vdf ]] || continue
        while IFS= read -r entry; do
            path=$(local_path "${entry//\\\\/\\}") || continue
            [[ $path == /* ]] && roots+=("$path")
        done < <(sed -nE 's/^[[:space:]]*"path"[[:space:]]*"([^"]+)".*/\1/p' "$root/steamapps/libraryfolders.vdf")
    done
    for root in "${roots[@]}"; do
        dll="$root/steamapps/common/Lossless Scaling/Lossless.dll"
        if [[ -f $dll && -r $dll ]] && check "$dll" "$source_hash"; then
            realpath -- "$dll"
            return
        fi
    done
    return 0
}

# --find is side-effect free. An explicit incompatible DLL must fail
# immediately instead of being silently replaced by a different copy.
mode=${1:-}
dll=${PC5_LOSSLESS_DLL:-}
if [[ -n ${CI:-} || -n ${GITHUB_ACTIONS:-} || $dll == off ]]; then
    [[ $mode == --find ]] || echo "LSFG: public build, no private resources"
    exit 0
fi
if [[ -n $dll ]]; then
    dll=$(local_path "$dll")
    [[ -f $dll && -r $dll ]] && check "$dll" "$source_hash" ||
        { echo "LSFG requires the original Steam Lossless.dll 3.3.0.0" >&2; exit 1; }
    dll=$(realpath -- "$dll")
else
    dll=$(steam_dll)
fi
if [[ $mode == --find ]]; then
    [[ -z $dll ]] || printf '%s\n' "$dll"
    exit 0
fi
work=$1
app=$2
if [[ -z $dll ]]; then
    echo "LSFG: no compatible local Steam installation"
    exit 0
fi
mkdir -p "$work"
file=$work/lsfg4.ngp
if [[ ! -s $file ]] || ! check "$file" "$graph_hash"; then
    # Obtain only the open-source build tools, before reading any private
    # shader data. Load the scripts only after exact hash verification.
    url=https://raw.githubusercontent.com/Swordpdf/ps5-fgng/d0417f5a06980b3cebbaa4f03237d4f064930f72/docs/builder
    while read -r hash name; do
        if [[ ! -f $work/$name ]] || ! check "$work/$name" "$hash"; then
            curl -q --fail --silent --show-error --max-time 6 --retry 2 --max-filesize 4000000 \
                --remove-on-error "$url/$name" -o "$work/$name"
            check "$work/$name" "$hash" || { echo "LSFG: incorrect builder hash" >&2; exit 1; }
        fi
    done <<'BUILDER'
7ba3b2232d0c54137a93e5e8757675fcfebb99e60350af4a78737e20ad709094 dxbc2glsl.js
59adf06422deda24ea4cbc32c85ba2af96ba1cd56e2811da94939dc14e9eef79 lsfg4-data.js
dc2bc7c9200d9b12fceac6f1f0646842a730ebeff041b5f1c172cd0ca88db8ee ngbuilder.js
BUILDER
    stage=$(mktemp -d "$work/build.XXXXXXXX")
    trap 'rm -f "$stage/graph"; rmdir "$stage"' EXIT
    node --experimental-global-webcrypto "$(dirname "$0")/build.cjs" "$work" "$dll" "$stage/graph"
    check "$stage/graph" "$graph_hash" || { echo "Unexpected LSFG graph, check SPIR-V toolchain" >&2; exit 1; }
    mv "$stage/graph" "$file"
fi
# Keep the original as private data, outside both Wine search paths.
# Only the portable graph is used by the Vulkan runtime.
install -m 600 "$file" "$app/pc5/lsfg4.ngp"
install -m 600 "$dll" "$app/pc5/Lossless.dll"
check "$app/pc5/Lossless.dll" "$source_hash"
check "$app/pc5/lsfg4.ngp" "$graph_hash"
echo "LSFG 4: local-only Steam resources verified. Do not publish this archive."
