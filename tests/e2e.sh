#!/bin/sh
# runs ./recover against a fake phone, extra args go to recover
here=$(cd "$(dirname "$0")" && pwd)
export FAKE=${FAKE:-/tmp/fakephone}
exec 3<&0
# only wipe a dir we made, FAKE=$HOME would be a very bad afternoon
case "$FAKE" in
    *fakephone) ;;
    *) [ ! -e "$FAKE" ] || [ -f "$FAKE/.fakephone" ] || { echo "refusing to wipe $FAKE, no .fakephone marker in it" >&2; exit 1; } ;;
esac
rm -rf "$FAKE" && mkdir -p "$FAKE/bin" && touch "$FAKE/.fakephone" && { [ -z "$NOROOT" ] || touch "$FAKE/noroot"; }
python3 "$here/fakephone.py" setup "$FAKE"

cat > "$FAKE/bin/adb" <<'SH'
#!/bin/sh
[ "$1" = "-s" ] && shift 2
cmd=$1; shift
case "$cmd" in
  devices) printf 'List of devices attached\nFAKE123\tdevice usb:1-1 product:e3q model:SM_S928U1 device:e3q transport_id:1\n'; [ -z "$FAKE_TWO" ] || printf 'OTHER99\tunauthorized usb:1-2\n'; echo ;;
  get-state) echo device ;;
  tcpip) echo "restarting in TCP mode port: $1" ;;
  connect) echo "connected to $1" ;;
  disconnect) echo ok ;;
  shell)
    c=$(printf '%s' "$*" | sed "s#\(^\|[ \"'=(;]\)/sys/#\1$FAKE/sys/#g")
    PATH=$FAKE/bin:$PATH exec sh -c "$c" ;;
esac
SH
cat > "$FAKE/bin/id" <<'SH'
#!/bin/sh
if [ -n "$FAKE_SU" ] || [ ! -f "$FAKE/noroot" ]; then echo 0; else echo 2000; fi
SH
cat > "$FAKE/bin/su" <<'SH'
#!/bin/sh
export FAKE_SU=1
case "$1" in -c) shift; exec sh -c "$1" ;; 0) shift; exec "$@" ;; esac
SH
cat > "$FAKE/bin/getprop" <<'SH'
#!/bin/sh
case "$1" in
  ro.serialno) echo FAKE123 ;; ro.product.marketname) echo "Galaxy S24 Ultra" ;;
  ro.product.manufacturer) echo samsung ;; ro.product.model) echo SM-S928U1 ;;
  ro.build.version.release) echo 14 ;;
esac
SH
cat > "$FAKE/bin/settings" <<'SH'
#!/bin/sh
[ "$1" = put ] && echo "settings $*" >> "$FAKE/cmd.log"
case "$3" in device_name) echo "Test Phone" ;; mode_ringer) echo 2 ;; zen_mode) echo 0 ;; screen_brightness) echo 100 ;; screen_brightness_mode) echo 1 ;; *) echo null ;; esac
SH
cat > "$FAKE/bin/dumpsys" <<'SH'
#!/bin/sh
b=$FAKE/sys/class/power_supply/battery
case "$1" in
  battery) printf 'Current Battery Service state:\n  AC powered: false\n  USB powered: false\n  Wireless powered: false\n  status: 3\n  level: 80\n  temperature: %s\n' "$(cat $b/batt_temp_raw)" ;;
  fingerprint) printf '{"userId":0,"count":%s}\nMax Template: 5\nCurrent operation: %s\nlatest sensor status: IDLE\n' "$(cat $FAKE/fp_count)" "$([ -f $FAKE/enrolling ] && echo EnrollClient || echo null)" ;;
  power) echo "mWakefulness=Awake" ;;
  window) echo "mShowingLockscreen=false" ;;
  thermalservice) printf 'Current temperatures from HAL:\n\tTemperature{mValue=%s, mType=2, mName=battery, mStatus=0}\nCurrent cooling devices from HAL:\n' "$(awk "BEGIN{print $(cat $b/batt_temp_raw)/10}")" ;;
esac
SH
cat > "$FAKE/bin/cmd" <<'SH'
#!/bin/sh
echo "$*" >> "$FAKE/cmd.log"
case "$1 $2" in "media_session volume") echo "volume is 5 in range [0..15]" ;; esac
exit 0
SH
cat > "$FAKE/bin/am" <<'SH'
#!/bin/sh
echo "am $*" >> "$FAKE/cmd.log"
echo "Starting: Intent { act=$3 }"
touch "$FAKE/enrolling"
( sleep 3; echo 3 > "$FAKE/fp_count"; rm -f "$FAKE/enrolling" ) >/dev/null 2>&1 &
SH
cat > "$FAKE/bin/input" <<'SH'
#!/bin/sh
exit 0
SH
cat > "$FAKE/bin/ip" <<'SH'
#!/bin/sh
echo "1: lo    inet 127.0.0.1/8 scope host lo"
echo "2: rmnet0    inet 10.9.8.7/30 scope global rmnet0"
echo "3: wlan0    inet 192.168.1.50/24 brd 192.168.1.255 scope global wlan0"
SH
chmod +x "$FAKE"/bin/*

python3 "$here/fakephone.py" run "$FAKE" &
driver=$!
# if this script dies early the driver must not keep rewriting files forever
trap 'touch "$FAKE/stop"' EXIT INT TERM
PATH=$FAKE/bin:$PATH ${RECOVER:-$here/../recover} "$@" <&3 &
pid=$!
# e2e_int sends ctrl+c after n seconds, e2e_kill murders the adb stream after n seconds
[ -z "$e2e_int" ] || { sleep "$e2e_int"; kill -INT $pid; } &
[ -z "$e2e_kill" ] || { sleep "$e2e_kill"; pkill -9 -f 'SYS[|]'; } &
wait $pid
rc=$?
touch "$FAKE/stop"; wait $driver
echo "recover exit code: $rc"
