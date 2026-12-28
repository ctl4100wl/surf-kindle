#!/bin/sh
# Surf Browser launcher for Jailbroken Kindle Paperwhite 5 (5.19.x armhf)

SURF_DIR="/mnt/us/extensions/surf"
SURF_BIN="${SURF_DIR}/bin/surf-kindle"
SURF_DATA="${SURF_DIR}/data"
SURF_LOG="${SURF_DIR}/surf.log"

mkdir -p "${SURF_DATA}"

# Prevent duplicate instances
if pidof surf-kindle >/dev/null 2>&1; then
    exit 0
fi

# Keep Wi-Fi awake while browsing
lipc-set-prop com.lab126.powerd preventScreenSaver 1 >/dev/null 2>&1 || true

# Expose Kindle's built-in Xorg display for svkbd-mobile-intl
export DISPLAY=:0

# Pause Kindle UI drawing while Surf owns the framebuffer + EVIOCGRAB touch
killall -STOP cvm >/dev/null 2>&1 || true

# Run Surf Browser (exit code 42 = Update from PC & auto-relaunch!)
while true; do
    "${SURF_BIN}" "${SURF_DATA}" >"${SURF_LOG}" 2>&1
    RC=$?
    if [ "${RC}" -eq 42 ]; then
        if command -v fbink >/dev/null 2>&1; then
            fbink -c -f -q >/dev/null 2>&1 || true
        fi
        "${SURF_DIR}/update.sh" >>"${SURF_LOG}" 2>&1
        sleep 1
        continue
    fi
    break
done

# Restore Kindle environment cleanly on exit
killall -CONT cvm >/dev/null 2>&1 || true
lipc-set-prop com.lab126.powerd preventScreenSaver 0 >/dev/null 2>&1 || true

# Trigger a clean Kindle UI refresh after returning
if command -v fbink >/dev/null 2>&1; then
    fbink -f -q -s >/dev/null 2>&1 || true
fi
