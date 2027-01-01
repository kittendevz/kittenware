#!/usr/bin/env bash
set -euo pipefail
script_dir="$(cd -- "$(dirname -- "$(readlink -f -- "${BASH_SOURCE[0]}")")" && pwd)"
installed="${HOME}/.var/app/org.vinegarhq.Sober/data/sober/kittenware-ui"
if [[ -x "${installed}" ]]; then
    exec "${installed}" "$@"
elif [[ -x "${script_dir}/build/kittenware-ui" ]]; then
    exec "${script_dir}/build/kittenware-ui" "$@"
else
    printf 'kittenware UI binary not found; build the module first\n' >&2
    exit 1
fi
