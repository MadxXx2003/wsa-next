#!/system/bin/sh
# Start the PC/SC HIDL HAL after Magisk has mounted this module.
# A normal Magisk module's system/vendor/etc/init files are mounted too late
# for init to parse them, so this script is the primary startup path.

TAG="NFC-PCSC"
BIN="/vendor/bin/hw/android.hardware.nfc@1.2-service.pcsc"
PIDFILE="/data/adb/nfc-pcsc-hal.pid"
LOGFILE="/data/adb/nfc-pcsc-hal.log"
EXEC_CONTEXT="u:object_r:hal_nfc_default_exec:s0"

# Keep the Android NFC framework package enabled and recover its boot receiver
# if system_server did not deliver BOOT_COMPLETED or the NFC process crashed.
# This is deliberately separate from the HAL: Android init/package manager own
# the framework process; the HAL never launches an app from its Binder thread.
(
    while [ "$(getprop sys.boot_completed)" != "1" ]; do sleep 2; done

    /system/bin/pm enable --user 0 com.android.nfc >/dev/null 2>&1
    log_msg i "NFC framework watchdog active."

    while true; do
        if ! /system/bin/pidof com.android.nfc >/dev/null 2>&1; then
            log_msg w "com.android.nfc is not running; requesting its BOOT_COMPLETED receiver."
            /system/bin/am broadcast --user 0 \\
                -a android.intent.action.BOOT_COMPLETED \\
                -p com.android.nfc >/dev/null 2>&1
            sleep 15
        else
            sleep 5
        fi
    done
) </dev/null >/dev/null 2>&1 &


log_msg() {
    /system/bin/log -t "$TAG" -p "$1" "$2" 2>/dev/null
}

# If the init fragment was available early on a particular ROM, do not launch
# a second copy.
if [ "$(getprop init.svc.nfc-pcsc)" = "running" ]; then
    log_msg i "HAL is already running under init."
    exit 0
fi

if [ -r "$PIDFILE" ]; then
    old_pid="$(cat "$PIDFILE" 2>/dev/null)"
    if [ -n "$old_pid" ] && kill -0 "$old_pid" 2>/dev/null; then
        log_msg i "HAL already running with PID $old_pid."
        exit 0
    fi
    rm -f "$PIDFILE"
fi

# Wait briefly for Magisk's magic mount to become visible.
attempt=0
while [ ! -x "$BIN" ] && [ "$attempt" -lt 30 ]; do
    sleep 1
    attempt=$((attempt + 1))
done
if [ ! -x "$BIN" ]; then
    log_msg e "HAL binary is missing or not executable: $BIN"
    exit 1
fi

# The ROM already defines hal_nfc_default_exec and the init -> hal_nfc_default
# transition. Label the module's executable with that existing entrypoint type;
# sepolicy.rule adds the equivalent transition for the Magisk service domain.
if ! chcon "$EXEC_CONTEXT" "$BIN" 2>/dev/null; then
    log_msg e "Could not label HAL executable as $EXEC_CONTEXT."
    exit 1
fi

actual_context="$(ls -Z "$BIN" 2>/dev/null | awk '{print $1}')"
if [ "$actual_context" != "$EXEC_CONTEXT" ]; then
    log_msg e "Unexpected HAL executable context: $actual_context"
    exit 1
fi

script_context="$(id -Z 2>/dev/null)"
log_msg i "Starting HAL; launcher context=$script_context executable context=$actual_context"

# Redirect all standard streams so the daemon survives the end of service.sh.
"$BIN" </dev/null >/dev/null 2>&1 &
hal_pid=$!
echo "$hal_pid" > "$PIDFILE"

sleep 1
if kill -0 "$hal_pid" 2>/dev/null; then
    log_msg i "HAL process started with PID $hal_pid."
else
    rm -f "$PIDFILE"
    log_msg e "HAL exited during startup; inspect logcat for HIDL/SELinux errors."
    exit 1
fi

exit 0
