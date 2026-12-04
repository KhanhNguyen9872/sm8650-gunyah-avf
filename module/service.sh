#!/system/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Late-start service: replaces stock gunyah_qcom with SM8650 SCM VMID fix LKM.
# Includes _patchHarmony-style anti-bootloop guard (insmod marker -> blocked).

MODDIR=${MODDIR:-${0%/*}}
DATA=/data/adb/avf_gunyah_sm8650
LOG=$DATA/avf.log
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
    printf '%s [service] %s\n' "$(date '+%m-%d %H:%M:%S')" "$*" >> "$LOG"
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

load_lkm() {
    local mode=$1
    local ko out rc

    if is_loaded gunyah_qcom_fix; then
        log "[$mode] gunyah_qcom_fix already loaded"
        return 0
    fi

    ko=$(find_ko)
    if [ -z "$ko" ] || [ ! -f "$ko" ]; then
        log "[$mode] gunyah_qcom_fix.ko not found under $MODDIR/bin"
        return 1
    fi

    if [ "$mode" = "boot" ]; then
        if [ -f "$BLOCK" ]; then
            log "[boot] blocked due to previous crash; run 'sh $MODDIR/service.sh reset' to re-enable"
            return 0
        fi
        if [ -f "$MARK" ]; then
            mv -f "$MARK" "$BLOCK"
            sync
            log "[boot] previous insmod never returned -> blocked"
            return 0
        fi
        printf '%s\n' "$ko" > "$MARK"
        sync
    fi

    if is_loaded gunyah_qcom; then
        out=$(rmmod gunyah_qcom 2>&1)
        rc=$?
        log "[$mode] rmmod gunyah_qcom rc=$rc${out:+ out=$out}"
        if [ "$rc" -ne 0 ]; then
            [ "$mode" = "boot" ] && rm -f "$MARK" && sync
            return "$rc"
        fi
    fi

    out=$(insmod "$ko" debug_log=1 2>&1)
    rc=$?
    if [ "$mode" = "boot" ]; then
        rm -f "$MARK"
        sync
    fi
    log "[$mode] insmod $ko rc=$rc${out:+ out=$out}"

    [ -c /dev/gunyah ] && chmod 0666 /dev/gunyah 2>/dev/null
    return "$rc"
}

case "${1:-boot}" in
    boot)
        load_lkm boot
        ;;
    install)
        load_lkm manual
        ;;
    reset)
        rm -f "$BLOCK" "$MARK"
        log "[reset] cleared bootloop guard"
        ;;
    *)
        printf 'usage: service.sh [boot|install|reset]\n' >&2
        exit 2
        ;;
esac
