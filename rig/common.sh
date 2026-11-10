# common.sh: sourced by the rig scripts after they set R to their own directory. Reads rig.env
# (SWITCH_IP, SB_PORT, FTP_PORT, FTP_USER, FTP_PASS, PC_IP, NXLINK).
[ -f "$R/rig.env" ] || { echo "rig: rig/rig.env is missing" >&2; exit 1; }
. "$R/rig.env"
W=$(cd "$R/../.." && pwd)          # the work folder holding extract/, gen/, build/
NXL=${NXLINK:-nxlink}
sb() { python3 "$R/sb.py" "$@"; }
ftp() { python3 "$R/ftp.py" "$@"; }
# Closes the running title (HOME, X, A), then checks sys-botbase still answers.
# Does nothing on an idle HOME Menu (no title running: getTitleID answers an empty line), where
# the A would start the selected title instead.
close_title() {
  t=$(timeout 20 python3 "$R/sb.py" title 2>/dev/null) || { echo "console not answering" >&2; exit 2; }
  [ -z "$(echo "$t" | tr -d '[:space:]0')" ] && return 0
  sb "click HOME" "sleep 1.5" "click X" "sleep 1" "click A" "sleep 4"
}
# launch_nro <nro>: closes the running title, hbmenu through a title takeover (R held while
# launching), its netloader (Y), sends the NRO as /switch/sm3dl/sm3dl.nro. Retries once.
launch_nro() {
  close_title
  sb "press R" "sleep 0.5" "click A" "sleep 2.5" "click A" "sleep 5" "release R" "sleep 2" "click Y" "sleep 3"
  if "$NXL" -a "$SWITCH_IP" -p sm3dl/sm3dl.nro "$1" 2>&1 | tail -1 | grep -q failed; then
    sb "click B" "sleep 2" "click Y" "sleep 4"
    "$NXL" -a "$SWITCH_IP" -p sm3dl/sm3dl.nro "$1" 2>&1 | tail -1
  fi
}
