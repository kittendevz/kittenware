#!/usr/bin/env bash
set -euo pipefail

root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
tmp="$(mktemp -d)"
trap 'rm -rf "${tmp}"' EXIT

pkg="${tmp}/pkg"
home="${tmp}/home"
mkdir -p "${pkg}/assets" "${home}"
cp "${root}/build/libroblox_module.so" "${root}/build/kittenware-ui" \
   "${root}/build/kittenware-mcp" "${root}/build/decompiler-linux" \
   "${root}/build/Tovek-LICENSE.txt" "${pkg}/"
cp "${root}/install.sh" "${root}/sober-launch.sh" "${root}/kittenware.desktop" \
   "${root}/LICENSE" "${root}/THIRD_PARTY_NOTICES.md" "${pkg}/"
cp "${root}/assets/kittenware.png" "${root}/assets/kittenware-48.png" \
   "${root}/assets/kittenware-64.png" "${root}/assets/kittenware-128.png" \
   "${root}/assets/kittenware-256.png" "${pkg}/assets/"
chmod +x "${pkg}/install.sh" "${pkg}/sober-launch.sh"

HOME="${home}" XDG_DATA_HOME="${home}/.local/share" "${pkg}/install.sh" >/dev/null
test -x "${home}/.local/bin/kittenware"
test -x "${home}/.var/app/org.vinegarhq.Sober/data/sober/libroblox_module.so"
test -f "${home}/.local/share/applications/kittenware.desktop"
for size in 48 64 128 256 512; do
    test -f "${home}/.local/share/icons/hicolor/${size}x${size}/apps/kittenware.png"
done

HOME="${home}" XDG_DATA_HOME="${home}/.local/share" "${pkg}/install.sh" --no-build >/dev/null
HOME="${home}" XDG_DATA_HOME="${home}/.local/share" "${root}/uninstall.sh" >/dev/null
test ! -e "${home}/.local/bin/kittenware"
test ! -e "${home}/.var/app/org.vinegarhq.Sober/data/sober/libroblox_module.so"
test ! -e "${home}/.local/share/applications/kittenware.desktop"
echo "install smoke ok"
