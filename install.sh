#!/usr/bin/env bash
set -euo pipefail

readonly app_id="org.vinegarhq.Sober"
script_dir="$(cd -- "$(dirname -- "$(readlink -f -- "${BASH_SOURCE[0]}")")" && pwd)"
readonly script_dir
build_dir="${BUILD_DIR:-${script_dir}/build}"
readonly dest_dir="${HOME}/.var/app/${app_id}/data/sober"
readonly data_dir="${HOME}/.var/app/${app_id}/data/kittenware"
readonly data_home="${XDG_DATA_HOME:-${HOME}/.local/share}"
readonly applications_dir="${data_home}/applications"
readonly icons_root="${data_home}/icons/hicolor"
readonly pixmaps_dir="${data_home}/pixmaps"
readonly bin_dir="${HOME}/.local/bin"

do_build=1
for arg in "$@"; do
    case "${arg}" in
        --no-build) do_build=0 ;;
        --help|-h)
            cat <<'EOF'
Usage: ./install.sh [--no-build]

Builds (unless --no-build or prebuilt files are present) and installs kittenware into Sober's directory:
  ~/.var/app/org.vinegarhq.Sober/data/sober/
It also installs the kittenware launcher, desktop entry and icon.
EOF
            exit 0
            ;;
        *)
            printf 'Unknown option: %s\n' "${arg}" >&2
            exit 2
            ;;
    esac
done

if [[ -f "${script_dir}/libroblox_module.so" && -f "${script_dir}/kittenware-ui" ]]; then
    build_dir="${script_dir}"
    do_build=0
    printf '[install] using prebuilt binaries from %s\n' "${script_dir}"
fi

if [[ "${do_build}" == "1" ]]; then
    if ! command -v cmake >/dev/null 2>&1; then
        printf 'cmake is required to build kittenware\n' >&2
        exit 1
    fi
    cmake -S "${script_dir}/Module" -B "${build_dir}" -DCMAKE_BUILD_TYPE=Release
    cmake --build "${build_dir}" -j"$(nproc)"
fi

install_file()
{
    local src="$1" dst="$2" mode="$3"
    if [[ -f "${src}" ]]; then
        install -D -m "${mode}" "${src}" "${dst}"
    else
        return 1
    fi
}

install_file "${build_dir}/libroblox_module.so" "${dest_dir}/libroblox_module.so" 0755 \
    || { printf 'Missing %s; build first\n' "${build_dir}/libroblox_module.so" >&2; exit 1; }
install_file "${build_dir}/kittenware-ui" "${dest_dir}/kittenware-ui" 0755 \
    || { printf 'Missing %s; build first\n' "${build_dir}/kittenware-ui" >&2; exit 1; }
install_file "${build_dir}/kittenware-mcp" "${dest_dir}/kittenware-mcp" 0755 \
    || printf '[install] warning: kittenware-mcp not built; MCP bridge not installed\n' >&2
install_file "${build_dir}/decompiler-linux" "${dest_dir}/decompiler-linux" 0755 \
    || printf '[install] warning: decompiler-linux not available; decompile() will not work\n' >&2
install_file "${build_dir}/Tovek-LICENSE.txt" "${dest_dir}/Tovek-LICENSE.txt" 0644 || true

install -D -m 0755 "${script_dir}/sober-launch.sh" "${bin_dir}/kittenware"
install -D -m 0644 "${script_dir}/kittenware.desktop" "${applications_dir}/kittenware.desktop"
for size in 48 64 128 256 512; do
    src_icon="${script_dir}/assets/kittenware.png"
    if [[ "${size}" != "512" && -f "${script_dir}/assets/kittenware-${size}.png" ]]; then
        src_icon="${script_dir}/assets/kittenware-${size}.png"
    fi
    install -D -m 0644 "${src_icon}" "${icons_root}/${size}x${size}/apps/kittenware.png"
done
install -D -m 0644 "${script_dir}/assets/kittenware.png" "${pixmaps_dir}/kittenware.png"
install -D -m 0644 "${script_dir}/LICENSE" "${dest_dir}/LICENSE"
install -D -m 0644 "${script_dir}/THIRD_PARTY_NOTICES.md" "${dest_dir}/THIRD_PARTY_NOTICES.md"
if command -v gtk-update-icon-cache >/dev/null 2>&1; then
    gtk-update-icon-cache -q -t -f "${icons_root}" >/dev/null 2>&1 || true
fi
if command -v update-desktop-database >/dev/null 2>&1; then
    update-desktop-database -q "${applications_dir}" >/dev/null 2>&1 || true
fi
if command -v kbuildsycoca6 >/dev/null 2>&1; then
    kbuildsycoca6 --noincremental >/dev/null 2>&1 || true
fi

install -d -m 0755 \
    "${data_dir}" \
    "${data_dir}/Scripts" \
    "${data_dir}/Workspace" \
    "${data_dir}/autoexec" \
    "${data_dir}/settings"

printf 'Installed kittenware to %s\n' "${dest_dir}"
printf 'Run kittenware (or use the desktop entry) to launch Roblox with kittenware.\n'
