#!/usr/bin/env bash
set -euo pipefail

readonly app_id="org.vinegarhq.Sober"
dest_dir="${HOME}/.var/app/${app_id}/data/sober"
data_dir="${HOME}/.var/app/${app_id}/data/kittenware"
applications_dir="${XDG_DATA_HOME:-${HOME}/.local/share}/applications"
icons_root="${XDG_DATA_HOME:-${HOME}/.local/share}/icons/hicolor"
pixmaps_dir="${XDG_DATA_HOME:-${HOME}/.local/share}/pixmaps"
bin_dir="${HOME}/.local/bin"

purge=0
for arg in "$@"; do
    case "${arg}" in
        --purge) purge=1 ;;
        --help|-h)
            cat <<'EOF'
Usage: ./uninstall.sh [--purge]

Removes installed kittenware binaries and the desktop entry.
Pass --purge to also delete saved scripts, settings, logs, and workspace data.
EOF
            exit 0
            ;;
        *)
            printf 'Unknown option: %s\n' "${arg}" >&2
            exit 2
            ;;
    esac
done

rm -f \
    "${dest_dir}/libroblox_module.so" \
    "${dest_dir}/kittenware-ui" \
    "${dest_dir}/kittenware-mcp" \
    "${dest_dir}/decompiler-linux" \
    "${dest_dir}/Tovek-LICENSE.txt" \
    "${dest_dir}/LICENSE" \
    "${dest_dir}/THIRD_PARTY_NOTICES.md" \
    "${applications_dir}/kittenware.desktop" \
    "${icons_root}/48x48/apps/kittenware.png" \
    "${icons_root}/64x64/apps/kittenware.png" \
    "${icons_root}/128x128/apps/kittenware.png" \
    "${icons_root}/256x256/apps/kittenware.png" \
    "${icons_root}/512x512/apps/kittenware.png" \
    "${pixmaps_dir}/kittenware.png" \
    "${bin_dir}/kittenware"

if [[ "${purge}" == "1" ]]; then
    rm -rf "${data_dir}"
    printf 'Removed kittenware and purged %s\n' "${data_dir}"
else
    printf 'Removed kittenware binaries and desktop entry (data kept in %s)\n' "${data_dir}"
fi
