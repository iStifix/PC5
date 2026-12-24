#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Local entry point. All build and ZIP verification logic stays in tools/build.sh pair.
set -euo pipefail
root=$(cd -- "$(dirname -- "$0")" && pwd -P)
user_dir=$PWD
fail() { printf 'PC5 — %s\n' "$*" >&2; exit 2; }
linux_path() {
    local path=$1
    if [[ $path =~ ^[A-Za-z]:[/\\] ]]; then
        command -v wslpath >/dev/null || fail 'Укажите путь Linux.'
        path=$(wslpath -u "$path") || fail 'Не удалось преобразовать путь Windows.'
    fi
    [[ $path == /* ]] || path="$user_dir/$path"
    realpath -m -- "$path"
}

check=0
install_deps=0
mode=ask
dll=${PC5_LOSSLESS_DLL:-}
if [[ -n $dll ]]; then mode=path; fi
while (($#)); do
    case "$1" in
        --check) check=1 ;;
        --install-deps) install_deps=1 ;;
        --without-lsfg) mode=skip ;;
        --auto) mode=auto ;;
        --dll)
            (($# >= 2)) && [[ -n $2 ]] || fail 'После --dll укажите путь к своей Lossless.dll.'
            shift; dll=$1; mode=path ;;
        -h|--help)
            echo 'bash build-pc5.sh [--check] [--install-deps] [--without-lsfg | --auto | --dll PATH]'
            echo 'Без параметров запускается меню. Параметр --check только проверяет окружение.'
            exit 0 ;;
        *) fail "Неизвестный параметр $1. Справка доступна через --help." ;;
    esac
    shift
done

cd "$root"
[[ -s tools/build.sh && -f tools/build-pair.py && -s tools/packages.txt ]] ||
    fail 'Откройте полный каталог исходников PC5.'
if grep -q $'\r$' tools/build.sh; then
    fail 'В исходниках обнаружены переводы строк Windows. Извлеките ZIP исходников или используйте git -c core.autocrlf=false clone.'
fi
[[ -r /etc/os-release ]] || fail 'Запустите в Ubuntu 24.04 или Debian 13.'
os=$(. /etc/os-release; printf '%s-%s' "$ID" "$VERSION_ID")
[[ $(uname -m) == x86_64 && ( $os == ubuntu-24.04 || $os == debian-13 ) ]] ||
    fail 'Мастер рассчитан на Ubuntu 24.04 или Debian 13 x86-64. На других системах используйте tools/build.sh pair через Docker.'
printf '\nPC5 — сборка Release и Debug (%s)\n\n' "$os"

# Never mount, format or modify a disk image here. A previously mounted
# PC5 ext4 volume can be located by its backing file without a user name.
default_cache() {
    local image="$root/.pc5-build/wsl.ext4" backing mount device
    if [[ -f $image ]]; then
        for backing in /sys/class/block/loop*/loop/backing_file; do
            [[ -r $backing && $(<"$backing") -ef $image ]] || continue
            device=${backing%/loop/backing_file}
            mount=$(findmnt -nro TARGET -t ext4 -S "/dev/${device##*/}" | head -n 1) || continue
            [[ -n $mount ]] || continue
            printf '%b/cache\n' "$mount"
            return
        done
        echo 'Образ .pc5-build/wsl.ext4 не подключён. Мастер не изменяет образы дисков.' >&2
        echo 'Подключите свой образ или укажите PC5_BUILD_DIR для другого кэша Linux.' >&2
        return 2
    fi
    case $(stat -f -c %T -- "$root") in
        9p|v9fs|drvfs|ntfs*|fuseblk|exfat|vfat|cifs|smb*|fuse.*)
            printf '%s/pc5/%s\n' "$HOME/.cache" "$(printf '%s' "$root" | sha256sum | cut -c1-16)" ;;
        *) printf '%s/.build\n' "$root" ;;
    esac
}
if [[ -z ${PC5_BUILD_DIR:-} ]]; then PC5_BUILD_DIR=$(default_cache); fi
PC5_BUILD_DIR=$(linux_path "$PC5_BUILD_DIR")
PC5_RELEASE=$(linux_path "${PC5_RELEASE:-$root/release}")
[[ $PC5_BUILD_DIR != / && $PC5_BUILD_DIR != "$root" && $PC5_BUILD_DIR != "$PC5_RELEASE" ]] ||
    fail 'Задайте отдельный рабочий каталог PC5_BUILD_DIR.'
[[ $PC5_BUILD_DIR != *[[:space:]]* ]] || fail 'Для PC5_BUILD_DIR укажите каталог Linux без пробелов.'
probe=$PC5_BUILD_DIR
while [[ ! -d $probe ]]; do probe=$(dirname -- "$probe"); done
case $(stat -f -c %T -- "$probe") in
    9p|v9fs|drvfs|ntfs*|fuseblk|exfat|vfat|cifs|smb*|fuse.*)
        fail 'Рабочий каталог PC5_BUILD_DIR должен располагаться в файловой системе Linux, например в домашнем каталоге WSL.' ;;
esac
[[ -w $probe ]] || fail "Нет доступа на запись к $probe."
printf 'Кэш сборки  %s\n' "$PC5_BUILD_DIR"
printf 'Свободно    %s\n' "$(df -h --output=avail "$probe" | tail -1 | tr -d ' ')"
printf 'Архивы      %s\n\n' "$PC5_RELEASE"

if [[ -n ${CI:-} || -n ${GITHUB_ACTIONS:-} || $dll == off && $mode == path ]]; then mode=skip; fi
if [[ $mode == ask && ( $check == 1 || ! -t 0 ) ]]; then mode=auto; fi
if [[ $mode == ask || $mode == auto ]]; then
    dll=$(PC5_LOSSLESS_DLL= bash tools/pc5-lsfg/local.sh --find)
fi
if [[ $mode == ask ]]; then
    [[ -z $dll ]] || printf 'Найдена совместимая Steam DLL\n%s\n\n' "$dll"
    echo '1   Использовать найденную DLL или указать путь вручную'
    echo '2   Выбрать другую Lossless.dll'
    echo '3   Собрать без файлов Lossless Scaling'
    echo '0   Выход'
    while :; do
        read -r -p 'Ваш выбор [1/2/3/0]  ' choice || exit 2
        case "$choice" in
            0) exit 0 ;;
            3) mode=skip; break ;;
            1) [[ -z $dll ]] || break ;;&
            1|2)
                read -r -p 'Вставьте путь к Lossless.dll или перетащите файл в окно  ' dll || exit 2
                dll=${dll%$'\r'}
                dll=${dll%\"}; dll=${dll#\"}
                dll=${dll%\'}; dll=${dll#\'}
                [[ -n $dll ]] && break ;;
        esac
    done
fi
if [[ $mode == skip || -z $dll ]]; then
    PC5_LOSSLESS_DLL=off
    echo 'Сборка без приватных файлов Lossless Scaling.'
else
    dll=$(linux_path "$dll")
    PC5_LOSSLESS_DLL=$(PC5_LOSSLESS_DLL="$dll" bash tools/pc5-lsfg/local.sh --find) ||
        fail 'Проверьте путь к оригинальной Lossless.dll из Steam. Поддерживается версия 3.3.0.0.'
    printf 'Личная сборка с %s\nНе публикуйте эти архивы.\n' "$PC5_LOSSLESS_DLL"
fi
export PC5_BUILD_DIR PC5_RELEASE PC5_LOSSLESS_DLL
export PYTHONDONTWRITEBYTECODE=1

missing=()
mapfile -t packages < <(tr -s '[:space:]' '\n' < tools/packages.txt)
for name in "${packages[@]}"; do
    [[ -z $name ]] && continue
    [[ $(dpkg-query -W -f='${db:Status-Status}' "$name" 2>/dev/null || :) == installed ]] || missing+=("$name")
done
if [[ $PC5_LOSSLESS_DLL != off ]] && ! command -v node >/dev/null; then missing+=(nodejs); fi
if ((${#missing[@]})); then
    printf 'Нужно установить пакеты Linux\n%s\n' "${missing[*]}"
    if (( !check && !install_deps )) && [[ -t 0 ]]; then
        read -r -p 'Установить недостающие пакеты через apt-get? [д/N]  ' choice || exit 2
        case $choice in [дДyY]|да|yes) install_deps=1 ;; esac
    fi
    (( install_deps && !check )) || fail 'Для установки запустите мастер с --install-deps.'
    elevate=()
    if (( EUID )); then elevate=(sudo); fi
    "${elevate[@]}" apt-get -o Acquire::http::Timeout=6 -o Acquire::https::Timeout=6 update
    "${elevate[@]}" apt-get -o Acquire::http::Timeout=6 -o Acquire::https::Timeout=6 install -y -- "${missing[@]}"
fi
if ((check)); then echo 'Проверка завершена. Сборка не запускалась.'; exit 0; fi
mkdir -p -- "$PC5_BUILD_DIR" "$PC5_RELEASE"
exec 9>"$PC5_BUILD_DIR/.pc5-pair.lock"
flock -n 9 || fail 'Этот каталог уже используется другим запуском мастера.'
printf '\nПервая сборка может занять несколько часов. Подробные журналы в %s/logs\n' "$PC5_BUILD_DIR"
if ! bash tools/build.sh pair; then
    fail "Сборка не завершена. Последние журналы находятся в $PC5_BUILD_DIR/logs."
fi
if command -v wslpath >/dev/null; then PC5_RELEASE=$(wslpath -w "$PC5_RELEASE"); fi
printf '\nГотово. В папке %s находятся оба ZIP и их SHA-256.\n' "$PC5_RELEASE"
printf '  PPSA11018-Release.zip\n  PPSA11018-Debug.zip\n'
