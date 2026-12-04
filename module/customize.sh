#!/system/bin/sh
# SPDX-License-Identifier: GPL-2.0-only

SKIPUNZIP=0

ui_print "- AVF Gunyah Unlocker (SM8650 / android14-6.1)"
ui_print "- Kernel: $(uname -r)"

if [ ! -c /dev/gunyah ]; then
    ui_print "! Warning: /dev/gunyah not found right now"
fi

KREL=$(uname -r)
KVER=$(printf '%s' "$KREL" | sed -n 's/^\([0-9][0-9]*\.[0-9][0-9]*\).*/\1/p')
KTAG=$(printf '%s' "$KREL" | sed -n 's/.*\(android[0-9][0-9]*\).*/\1/p')

ui_print "- Detected KMI: ${KTAG:-unknown}-${KVER:-unknown}"

if [ -f "$MODPATH/bin/${KTAG}-${KVER}/gunyah_qcom_fix.ko" ]; then
    ui_print "- Matched LKM: bin/${KTAG}-${KVER}/gunyah_qcom_fix.ko"
elif [ -f "$MODPATH/bin/android14-6.1/gunyah_qcom_fix.ko" ]; then
    ui_print "- Using default LKM: bin/android14-6.1/gunyah_qcom_fix.ko"
else
    ui_print "! Warning: gunyah_qcom_fix.ko not bundled yet (props + sepolicy only)"
fi

mkdir -p /data/adb/avf_gunyah_sm8650
rm -f /data/adb/avf_gunyah_sm8650/blocked /data/adb/avf_gunyah_sm8650/insmod

set_perm_recursive "$MODPATH" 0 0 0755 0644
set_perm "$MODPATH/post-fs-data.sh" 0 0 0755
set_perm "$MODPATH/service.sh" 0 0 0755
set_perm "$MODPATH/uninstall.sh" 0 0 0755
set_perm "$MODPATH/test_avf.sh" 0 0 0755

ui_print "- Done. Reboot to activate AVF + gunyah_qcom_fix."
