#!/system/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Late-start service and control script for AVF Gunyah Fix (SM8650).
# Implements _patchHarmony-style auto-load gate and anti-bootloop marker guard.

MODDIR=${MODDIR:-${0%/*}}
DATA=${DATA:-/data/adb/avf_gunyah_sm8650}
LOG=$DATA/avf.log
AUTO=$DATA/auto
DEBUG=$DATA/debug
NO_KVCALLOC=$DATA/no_kvcalloc
MARK=$DATA/insmod
BLOCK=$DATA/blocked
LOG_MAX=262144

mkdir -p "$DATA"

log() {
    local size
    if [ -f "$LOG" ]; then
        size=$(wc -c < "$LOG" 2>/dev/null)
        [ "${size:-0}" -gt "$LOG_MAX" ] && rm -f "$LOG"
    fi
    printf '%s [%s] %s\n' "$(date '+%m-%d %H:%M:%S')" "${LOG_TAG:-service}" "$*" >> "$LOG"
}

is_loaded() {
    grep -q "^$1 " /proc/modules 2>/dev/null
}

find_ko() {
    local release ver tag f
    release=$(uname -r)
    ver=$(printf '%s' "$release" | sed -n 's/^\([0-9][0-9]*\.[0-9][0-9]*\).*/\1/p')
    tag=$(printf '%s' "$release" | sed -n 's/.*\(android[0-9][0-9]*\).*/\1/p')

    if [ -n "$tag" ] && [ -n "$ver" ] && [ -f "$MODDIR/bin/$tag-$ver/gunyah_qcom_fix.ko" ]; then
        printf '%s\n' "$MODDIR/bin/$tag-$ver/gunyah_qcom_fix.ko"
        return 0
    fi
    for f in "$MODDIR"/bin/*/gunyah_qcom_fix.ko; do
        [ -f "$f" ] || continue
        printf '%s\n' "$f"
        return 0
    done
    return 1
}

debug_param() {
    local p=""
    if [ -f "$DEBUG" ]; then
        p="debug_log=1"
    else
        p="debug_log=0"
    fi
    if [ -f "$NO_KVCALLOC" ]; then
        p="$p fix_large_mem=0"
    else
        p="$p fix_large_mem=1"
    fi
    printf '%s\n' "$p"
}

load_lkm() {
    local mode=$1
    local ko out rc dparam
    LOG_TAG="$mode"

    if is_loaded gunyah_qcom_fix; then
        log "gunyah_qcom_fix already loaded"
        printf 'already loaded\n'
        return 0
    fi

    if [ "$mode" = "boot" ]; then
        [ -f "$AUTO" ] || {
            log "auto-load disabled; skipping boot insmod"
            return 0
        }
    fi

    if [ -f "$BLOCK" ]; then
        log "blocked due to previous insmod crash; clear guard first"
        printf 'blocked\n' >&2
        return 1
    fi

    ko=$(find_ko)
    if [ -z "$ko" ] || [ ! -f "$ko" ]; then
        log "gunyah_qcom_fix.ko not found under $MODDIR/bin"
        printf 'missing gunyah_qcom_fix.ko\n' >&2
        return 1
    fi

    if [ "$mode" = "boot" ]; then
        if [ -f "$MARK" ]; then
            mv -f "$MARK" "$BLOCK"
            sync
            log "previous insmod never returned -> blocked"
            return 1
        fi
        printf '%s\n' "$ko" > "$MARK"
        sync
    fi

    if is_loaded gunyah_qcom; then
        out=$(rmmod gunyah_qcom 2>&1)
        rc=$?
        log "rmmod gunyah_qcom rc=$rc${out:+ out=$out}"
        if [ "$rc" -ne 0 ]; then
            [ "$mode" = "boot" ] && rm -f "$MARK" && sync
            [ -n "$out" ] && printf '%s\n' "$out" >&2
            return "$rc"
        fi
    fi

    dparam=$(debug_param)
    # shellcheck disable=SC2086
    out=$(insmod "$ko" $dparam 2>&1)
    rc=$?
    if [ "$mode" = "boot" ]; then
        rm -f "$MARK"
        sync
    fi
    log "insmod ${ko##*/bin/} $dparam rc=$rc${out:+ out=$out}"
    if [ "$rc" -ne 0 ]; then
        [ -n "$out" ] && printf '%s\n' "$out" >&2
        return "$rc"
    fi

    [ -c /dev/gunyah ] && chmod 0666 /dev/gunyah 2>/dev/null
    printf 'loaded %s (%s)\n' "${ko##*/}" "$dparam"
    return 0
}

unload_lkm() {
    local out rc
    LOG_TAG="manual"
    if ! is_loaded gunyah_qcom_fix; then
        printf 'not loaded\n'
        return 0
    fi
    out=$(rmmod gunyah_qcom_fix 2>&1)
    rc=$?
    log "rmmod gunyah_qcom_fix rc=$rc${out:+ out=$out}"
    [ -n "$out" ] && printf '%s\n' "$out"
    return "$rc"
}

print_status() {
    local ko loaded_fix loaded_stock dev_ok auto_on debug_on kv_on blocked_on
    ko=$(find_ko 2>/dev/null || true)
    is_loaded gunyah_qcom_fix && loaded_fix=1 || loaded_fix=0
    is_loaded gunyah_qcom && loaded_stock=1 || loaded_stock=0
    [ -c /dev/gunyah ] && dev_ok=1 || dev_ok=0
    [ -f "$AUTO" ] && auto_on=1 || auto_on=0
    [ -f "$DEBUG" ] && debug_on=1 || debug_on=0
    [ -f "$NO_KVCALLOC" ] && kv_on=0 || kv_on=1
    [ -f "$BLOCK" ] && blocked_on=1 || blocked_on=0

    printf 'kernel=%s\n' "$(uname -r)"
    printf 'loaded_fix=%s\n' "$loaded_fix"
    printf 'loaded_stock=%s\n' "$loaded_stock"
    printf 'dev_gunyah=%s\n' "$dev_ok"
    printf 'auto=%s\n' "$auto_on"
    printf 'debug=%s\n' "$debug_on"
    printf 'kvcalloc=%s\n' "$kv_on"
    printf 'blocked=%s\n' "$blocked_on"
    printf 'ko_path=%s\n' "$ko"
    printf 'prop_version=%s\n' "$(getprop ro.boot.hypervisor.version)"
    printf 'prop_vm=%s\n' "$(getprop ro.boot.hypervisor.vm.supported)"
    printf 'prop_pvm=%s\n' "$(getprop ro.boot.hypervisor.protected_vm.supported)"
    printf 'selinux=%s\n' "$(getenforce 2>/dev/null || echo unknown)"
}

case "${1:-boot}" in
    boot)
        load_lkm boot
        ;;
    install)
        load_lkm manual
        ;;
    unload)
        unload_lkm
        ;;
    reset)
        LOG_TAG="reset"
        rm -f "$BLOCK" "$MARK"
        log "cleared bootloop guard"
        printf 'guard cleared\n'
        ;;
    status)
        print_status
        ;;
    *)
        printf 'usage: service.sh [boot|install|unload|reset|status]\n' >&2
        exit 2
        ;;
esac
