#!/usr/bin/env bash

set -euo pipefail

readonly app_id="org.vinegarhq.Sober"
script_dir="$(cd -- "$(dirname -- "$(readlink -f -- "${BASH_SOURCE[0]}")")" && pwd)"
readonly script_dir
readonly destination_dir="${HOME}/.var/app/${app_id}/data/sober"
readonly destination_module="${destination_dir}/libroblox_module.so"
readonly destination_ui="${destination_dir}/kittenware-ui"
default_module="${script_dir}/build/libroblox_module.so"
if [[ ! -f "${default_module}" && -f "${script_dir}/Module/build/libroblox_module.so" ]]; then
    default_module="${script_dir}/Module/build/libroblox_module.so"
fi
if [[ ! -f "${default_module}" && -f "${destination_module}" ]]; then
    default_module="${destination_module}"
fi
readonly default_module

module="${KITTENWARE_MODULE:-${default_module}}"
launch_args=()
extra_env=()

while (($#)); do
    case "$1" in
        --module)
            if (($# < 2)); then
                printf '[kittenware] --module requires a path\n' >&2
                exit 2
            fi
            module="$2"
            shift 2
            ;;
        --probe) extra_env+=(--env=KITTENWARE_OVERLAY_PROBE=1); shift ;;
        --trace) extra_env+=(--env=KITTENWARE_PROBE_TRACE=1); shift ;;
        --steps) extra_env+=(--env=KITTENWARE_PROBE_STEPS=1); shift ;;
        --no-port) extra_env+=(--env=KITTENWARE_NO_PORT=1); shift ;;
        --no-input) extra_env+=(--env=KITTENWARE_NO_INPUT=1); shift ;;
        --log)
            mkdir -p "${HOME}/.var/app/org.vinegarhq.Sober/data/kittenware/settings"
            touch "${HOME}/.var/app/org.vinegarhq.Sober/data/kittenware/settings/logs.on"
            extra_env+=(--env=KITTENWARE_LOG_STDERR=1); shift ;;
        --seh-test) extra_env+=(--env=KITTENWARE_SEH_SELFTEST=1); shift ;;
        --)
            shift
            launch_args=("$@")
            break
            ;;
        *)
            launch_args+=("$1")
            shift
            ;;
    esac
done

if [[ ! -f "${module}" ]]; then
    printf '[kittenware] module not found: %s\n' "${module}" >&2
    printf '[kittenware] build it with:\n' >&2
    printf '  cmake -S "%s/Module" -B "%s/build" -DCMAKE_BUILD_TYPE=Release\n' "${script_dir}" "${script_dir}" >&2
    printf '  cmake --build "%s/build" -j"$(nproc)"\n' "${script_dir}" >&2
    exit 1
fi

if [[ "$(head -c 4 "${module}" | od -An -tx1 | tr -d ' \n')" != '7f454c46' ]]; then
    printf '[kittenware] module is not an ELF file: %s\n' "${module}" >&2
    exit 1
fi

if ! flatpak info "${app_id}" >/dev/null 2>&1; then
    printf '[kittenware] Flatpak application not installed: %s\n' "${app_id}" >&2
    exit 1
fi

if [[ "${module}" != "${destination_module}" ]]; then
    install -D -m 0755 "${module}" "${destination_module}"
fi

ui_app="$(dirname "${module}")/kittenware-ui"
if [[ -f "${ui_app}" && "${ui_app}" != "${destination_ui}" ]]; then
    install -m 0755 "${ui_app}" "${destination_ui}"
fi
if [[ ! -x "${destination_ui}" ]]; then
    ui_app="${script_dir}/build/kittenware-ui"
    if [[ -f "${ui_app}" ]]; then
        install -m 0755 "${ui_app}" "${destination_ui}"
    else
        printf '[kittenware] kittenware-ui not found; UI window will not start automatically\n' >&2
    fi
fi

mcp_app="$(dirname "${module}")/kittenware-mcp"
if [[ -f "${mcp_app}" && "${mcp_app}" != "${destination_dir}/kittenware-mcp" ]]; then
    install -m 0755 "${mcp_app}" "${destination_dir}/kittenware-mcp"
fi

decompiler="$(dirname "${module}")/decompiler-linux"
if [[ -f "${decompiler}" && "${decompiler}" != "${destination_dir}/decompiler-linux" ]]; then
    install -m 0755 "${decompiler}" "${destination_dir}/decompiler-linux"
fi
if [[ ! -x "${destination_dir}/decompiler-linux" ]]; then
    printf '[kittenware] decompiler-linux not found, decompile() will not work\n' >&2
fi

instance_id="$(od -An -N6 -tx1 /dev/urandom 2>/dev/null | tr -d ' \n')"
if [[ -z "${instance_id}" ]]; then
    instance_id="$(printf '%x%x' "$$" "$(date +%s)")"
fi

if [[ -x "${destination_ui}" ]]; then
    # The UI is a separate host application process (not a second Sober
    # instance).  Restart any previous helper so a rebuilt binary is used.
    pkill -x kittenware-ui >/dev/null 2>&1 || true
    sleep 0.1
    if command -v setsid >/dev/null 2>&1; then
        KITTENWARE_INSTANCE_ID="${instance_id}" KITTENWARE_SOBER_PID="$$" \
            setsid "${destination_ui}" --hidden >/dev/null 2>&1 < /dev/null &
    else
        KITTENWARE_INSTANCE_ID="${instance_id}" KITTENWARE_SOBER_PID="$$" \
            nohup "${destination_ui}" --hidden >/dev/null 2>&1 < /dev/null &
    fi
fi

printf '[kittenware] preloading /var/data/sober/libroblox_module.so\n' >&2
exec flatpak run --die-with-parent \
    --env=LD_PRELOAD=/var/data/sober/libroblox_module.so \
    --env=KITTENWARE_INSTANCE_ID="${instance_id}" \
    --env=KITTENWARE_SOBER_PID="$$" \
    "${extra_env[@]}" \
    "${app_id}" "${launch_args[@]}"
