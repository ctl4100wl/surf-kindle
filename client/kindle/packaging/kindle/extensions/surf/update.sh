#!/bin/sh
# Surf Kindle PW5 Wi-Fi Auto-Updater
# Pulls edited/rebuilt files from your PC's Node.js updater server (port 18090)
# and atomically overwrites only files whose SHA-256 changed.

SURF_DIR="/mnt/us/extensions/surf"
CONF_FILE="${SURF_DIR}/data/surf_pw5.conf"
PORT="${2:-18090}"
HOST="${1:-}"

# Read PC IP from paired surf_pw5.conf if not passed explicitly
if [ -z "${HOST}" ] && [ -f "${CONF_FILE}" ]; then
    HOST="$(grep '^host=' "${CONF_FILE}" | head -n 1 | cut -d'=' -f2 | tr -d '\r\n')"
fi

if [ -z "${HOST}" ]; then
    echo "Surf Updater: No PC IP configured yet."
    echo "Pair Surf Browser first (or pass IP to update.sh)."
    exit 1
fi

BASE_URL="http://${HOST}:${PORT}"
TMP_MANIFEST="/tmp/surf_manifest.txt"

log_msg() {
    echo "$1"
    if command -v fbink >/dev/null 2>&1; then
        fbink -q -y 2 -m "$1" >/dev/null 2>&1 || true
    fi
}

fetch_url() {
    URL="$1"
    OUT="$2"
    if command -v curl >/dev/null 2>&1; then
        curl -fsSL --connect-timeout 6 --max-time 30 -o "${OUT}" "${URL}"
    else
        wget -q -T 15 -O "${OUT}" "${URL}"
    fi
}

log_msg "Surf Updater: Checking ${BASE_URL} ..."

if ! fetch_url "${BASE_URL}/manifest.txt" "${TMP_MANIFEST}"; then
    log_msg "Surf Updater: Cannot reach ${BASE_URL} (is node updater-server/server.js running?)"
    rm -f "${TMP_MANIFEST}"
    exit 1
fi

UPDATED=0
FAILED=0

while IFS='|' read -r REMOTE_SHA IS_EXEC REL_PATH; do
    [ -z "${REL_PATH}" ] && continue
    DST="/mnt/us/${REL_PATH}"
    DST_DIR="$(dirname "${DST}")"
    mkdir -p "${DST_DIR}"

    LOCAL_SHA=""
    if [ -f "${DST}" ]; then
        LOCAL_SHA="$(sha256sum "${DST}" 2>/dev/null | awk '{print $1}')"
    fi

    if [ "${LOCAL_SHA}" = "${REMOTE_SHA}" ]; then
        continue
    fi

    # URL-encode spaces in path (e.g. "Surf Browser.sh")
    ENC_PATH="$(echo "${REL_PATH}" | sed 's/ /%20/g')"
    TMP_FILE="${DST}.upd.tmp"

    log_msg "Updating: ${REL_PATH} ..."
    if fetch_url "${BASE_URL}/files/${ENC_PATH}" "${TMP_FILE}"; then
        GOT_SHA="$(sha256sum "${TMP_FILE}" 2>/dev/null | awk '{print $1}')"
        if [ "${GOT_SHA}" = "${REMOTE_SHA}" ]; then
            if [ "${IS_EXEC}" = "1" ] || echo "${REL_PATH}" | grep -q '/bin/'; then
                chmod 755 "${TMP_FILE}"
            fi
            mv -f "${TMP_FILE}" "${DST}"
            UPDATED=$((UPDATED + 1))
        else
            log_msg "Checksum mismatch for ${REL_PATH}!"
            rm -f "${TMP_FILE}"
            FAILED=$((FAILED + 1))
        fi
    else
        log_msg "Download failed: ${REL_PATH}"
        rm -f "${TMP_FILE}"
        FAILED=$((FAILED + 1))
    fi
done < "${TMP_MANIFEST}"

rm -f "${TMP_MANIFEST}"

if [ "${FAILED}" -gt 0 ]; then
    log_msg "Surf Updater: ${UPDATED} updated, ${FAILED} failed."
    exit 1
fi

if [ "${UPDATED}" -eq 0 ]; then
    log_msg "Surf Updater: Already up to date!"
else
    log_msg "Surf Updater: Updated ${UPDATED} file(s) successfully!"
fi
exit 0
