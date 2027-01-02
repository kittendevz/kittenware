#!/usr/bin/env bash

set -euo pipefail

readonly app_id="org.vinegarhq.Sober"
script_dir="$(cd -- "$(dirname -- "$(readlink -f -- "${BASH_SOURCE[0]}")")" && pwd)"
readonly script_dir
base_home="${KITTENWARE_BASE_HOME:-${HOME}}"

module=""
module_set=0
new_instance=0
log_mode=0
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
            module_set=1
            shift 2
            ;;
        # launching new instances is too messy to add right now
        # --new-instance) new_instance=1; shift ;;
        --probe) extra_env+=(--env=KITTENWARE_OVERLAY_PROBE=1); shift ;;
        --trace) extra_env+=(--env=KITTENWARE_PROBE_TRACE=1); shift ;;
        --steps) extra_env+=(--env=KITTENWARE_PROBE_STEPS=1); shift ;;
        --no-port) extra_env+=(--env=KITTENWARE_NO_PORT=1); shift ;;
        --no-input) extra_env+=(--env=KITTENWARE_NO_INPUT=1); shift ;;
        --log) log_mode=1; shift ;;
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

base_app_dir="${base_home}/.var/app/${app_id}"
base_sober_dir="${base_app_dir}/data/sober"

instance_id="${KITTENWARE_NEW_INSTANCE_ID:-}"
if [[ ! "${instance_id}" =~ ^[A-Za-z0-9_-]{1,48}$ ]]; then
    instance_id="$(od -An -N6 -tx1 /dev/urandom 2>/dev/null | tr -d ' \n')"
fi
if [[ -z "${instance_id}" ]]; then
    instance_id="$(printf '%x%x' "$$" "$(date +%s)")"
fi

profile_home=""
profile_id=""
profile_env=()
if [[ "${new_instance}" == "1" ]]; then
    profile_root="${KITTENWARE_PROFILE_ROOT:-${base_home}/.local/share/kittenware/profiles}"
    profile_id="${KITTENWARE_PROFILE_ID:-p-${instance_id}}"
    if [[ ! "${profile_id}" =~ ^[A-Za-z0-9_-]{1,48}$ ]]; then
        profile_id="p-${instance_id}"
    fi
    mkdir -p "${profile_root}"
    chmod 700 "${profile_root}"
    profile_home="${profile_root}/${profile_id}"
    mkdir -p "${profile_home}"
    chmod 700 "${profile_home}"
    export HOME="${profile_home}"
    profile_env+=(--env=KITTENWARE_PROFILE_ID="${profile_id}")
    profile_env+=(--env=KITTENWARE_PROFILE_HOME="${profile_home}")
    if [[ -d "${base_home}/.local/share/flatpak" ]]; then
        export FLATPAK_USER_DIR="${base_home}/.local/share/flatpak"
    fi
fi

destination_dir="${HOME}/.var/app/${app_id}/data/sober"
destination_module="${destination_dir}/libroblox_module.so"
destination_ui="${destination_dir}/kittenware-ui"

if [[ "${new_instance}" == "1" ]]; then
    mkdir -p "${HOME}/.var/app/${app_id}/data" "${HOME}/.var/app/${app_id}/config"
    seeded_marker="${profile_home}/.kittenware-seeded"
    if [[ ! -f "${seeded_marker}" ]]; then
        if [[ ! -d "${base_sober_dir}" ]]; then
            printf '[kittenware] base Sober profile not found: %s\n' "${base_sober_dir}" >&2
            exit 1
        fi
        mkdir -p "${destination_dir}" "${destination_dir}/../kittenware/Scripts" \
            "${destination_dir}/../kittenware/Workspace" "${destination_dir}/../kittenware/autoexec" \
            "${destination_dir}/../kittenware/settings"
        cp -a --reflink=auto "${base_sober_dir}/." "${destination_dir}/"
        if [[ -d "${base_app_dir}/data/sober_services" ]]; then
            mkdir -p "${HOME}/.var/app/${app_id}/data/sober_services"
            cp -a --reflink=auto "${base_app_dir}/data/sober_services/." \
                "${HOME}/.var/app/${app_id}/data/sober_services/"
        fi
        if [[ -d "${base_app_dir}/config/sober" ]]; then
            mkdir -p "${HOME}/.var/app/${app_id}/config/sober"
            cp -a --reflink=auto "${base_app_dir}/config/sober/." \
                "${HOME}/.var/app/${app_id}/config/sober/"
        fi
        base_kittenware="${base_app_dir}/data/kittenware"
        profile_kittenware="${HOME}/.var/app/${app_id}/data/kittenware"
        for subdir in autoexec settings; do
            if [[ -d "${base_kittenware}/${subdir}" ]]; then
                cp -a --reflink=auto "${base_kittenware}/${subdir}/." "${profile_kittenware}/${subdir}/"
            fi
        done
        chmod 700 "${profile_kittenware}"
        touch "${seeded_marker}"
    fi
fi

if [[ "${log_mode}" == "1" ]]; then
    mkdir -p "${HOME}/.var/app/${app_id}/data/kittenware/settings"
    touch "${HOME}/.var/app/${app_id}/data/kittenware/settings/logs.on"
    extra_env+=(--env=KITTENWARE_LOG_STDERR=1)
fi

if [[ "${module_set}" == "0" ]]; then
    default_module="${script_dir}/build/libroblox_module.so"
    if [[ ! -f "${default_module}" && -f "${script_dir}/Module/build/libroblox_module.so" ]]; then
        default_module="${script_dir}/Module/build/libroblox_module.so"
    fi
    if [[ ! -f "${default_module}" && "${new_instance}" == "1" && -f "${base_sober_dir}/libroblox_module.so" ]]; then
        default_module="${base_sober_dir}/libroblox_module.so"
    fi
    if [[ ! -f "${default_module}" && -f "${destination_module}" ]]; then
        default_module="${destination_module}"
    fi
    module="${default_module}"
fi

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

if [[ "${new_instance}" != "1" ]]; then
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

if [[ "${new_instance}" != "1" ]]; then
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
fi

printf '[kittenware] preloading /var/data/sober/libroblox_module.so\n' >&2
exec flatpak run --die-with-parent \
    --env=LD_PRELOAD=/var/data/sober/libroblox_module.so \
    --env=KITTENWARE_INSTANCE_ID="${instance_id}" \
    --env=KITTENWARE_SOBER_PID="$$" \
    "${profile_env[@]}" \
    "${extra_env[@]}" \
    "${app_id}" "${launch_args[@]}"
