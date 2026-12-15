#!/bin/sh
# MENU-HIDE: 1
# wifi-dual.sh up|down|status
#
# CONCURRENT AP + STA: keep the Android Auto hotspot on wlan0 and add a SECOND interface (wlan1) as a
# normal client of the home network. Then the unit has 10.10.0.1 (phone) and a home address at the same
# time: SSH over home Wi-Fi works while AA runs, and your laptop never leaves the home network.
#
# Why it might work on this car: `iw list` reports
#     #{ AP } <= 2, #{ managed } <= 2, #{ P2P-client, P2P-GO } <= 2, ..., total <= 4, #channels <= 2
# i.e. the driver advertises concurrent AP + managed (BCM4359 supports RSDB). It is still an experiment:
# bcmdhd FullMAC firmware has to allow adding the virtual interface while an AP is up, and that is
# exactly what `up` tries first, with a clear failure if the driver refuses.
#
# RAM-only: /tmp/.ndg_dual_*, one interface, iptables rules removed by `down`. Reboot = nothing.
#
# Credentials: the home network from cmdagent's own /rw_data/cmdagent/wifi.conf (SSID=/PSK=). Nothing is
# copied off the unit and no private file is written to the stick.

W0=wlan0; I=wlan1
AGENT=/rw_data/cmdagent
CONF=$AGENT/wifi.conf
PORT=$(cat "$AGENT/port" 2>/dev/null); [ -n "$PORT" ] || PORT=2222
LOGF=/tmp/.ndg_dual.log
WPACONF=/tmp/.ndg_dual_wpa.conf
WCTL=/run/wpa_supplicant_dual
DHCONF=/tmp/.ndg_dual_udhcpc.sh
IPT=""; for p in /usr/sbin/iptables /sbin/iptables /usr/bin/iptables; do [ -x "$p" ] && { IPT="$p"; break; }; done
BB=""; for b in "$AGENT/busybox" /run/.ndg_aa_bin/busybox /tmp/.ndg_aa_bin/busybox; do [ -x "$b" ] && "$b" udhcpc --help >/dev/null 2>&1 && { BB="$b"; break; }; done

say(){ printf '%s %s\n' "$(cut -d' ' -f1 /proc/uptime 2>/dev/null)" "$*" >>"$LOGF" 2>/dev/null; echo "$*"; }
type_of(){ iw dev "$1" info 2>/dev/null | sed -n 's/.*type \([A-Za-z_]*\).*/\1/p'; }
ip4(){ ip -4 -o addr show dev "$1" 2>/dev/null | sed -n 's/.*inet \([0-9.]*\)\/[0-9]*.*/\1/p' | head -n 1; }
creds(){
  [ -f "$CONF" ] || { say "REFUSED: no $CONF (the home-Wi-Fi client is not installed)"; return 1; }
  SSID=$(sed -n 's/^[[:space:]]*SSID[[:space:]]*=[[:space:]]*//p' "$CONF" | head -1 | sed 's/[[:space:]]*$//; s/^"//; s/"$//')
  PSK=$(sed -n 's/^[[:space:]]*PSK[[:space:]]*=[[:space:]]*//p' "$CONF" | head -1 | sed 's/[[:space:]]*$//; s/^"//; s/"$//')
  [ -n "$SSID" ] || { say "REFUSED: no SSID in $CONF"; return 1; }
}
if_add(){
  iw dev "$W0" interface add "$I" type managed 2>>"$LOGF" && return 0
  say "adding $I on $W0 failed, retrying on the phy"
  iw phy phy0 interface add "$I" type managed 2>>"$LOGF" && return 0
  return 1
}
stop_client(){ # kill only OUR supplicant/udhcpc on the second interface
  for p in /proc/[0-9]*; do
    _p=${p#/proc/}; case "$_p" in "$$"|"$PPID") continue;; esac
    [ -r "/proc/$_p/cmdline" ] || continue
    _c=$({ tr '\0' ' ' <"/proc/$_p/cmdline"; } 2>/dev/null) || continue
    case "$_c" in *"$WPACONF"*|*"udhcpc -i $I"*) kill "$_p" 2>/dev/null;; esac
  done; }
# /tmp/.ndg_dual.log (the supplicant's own error text) is RAM and lost at power-off. On a failure put it on the stick
# next to this payload's log, with the radio state, so the cause can be read without SSH (which is what just failed).
fail_dump(){
  _s=$(cat /tmp/.ndg_session_dir 2>/dev/null)
  [ -n "$_s" ] && [ -d "$_s" ] && [ -w "$_s" ] || { say "no stick session folder for the details"; return 0; }
  { echo "### wifi-dual failure dump  uptime $(cut -d' ' -f1 /proc/uptime 2>/dev/null) s"
    echo "--- $LOGF"; tail -n 60 "$LOGF" 2>/dev/null
    echo "--- iw dev"; iw dev 2>&1
    echo "--- iw phy (first lines)"; iw phy 2>&1 | sed -n '1,40p'
    echo "--- ip -o addr"; ip -o addr 2>&1
    echo "--- wpa_cli status ($I)"; wpa_cli -p "$WCTL" -i "$I" status 2>&1
    echo "--- wpa_supplicant processes"; for p in /proc/[0-9]*; do case "$(tr '\0' ' ' <"$p/cmdline" 2>/dev/null)" in *wpa_supplicant*) echo "${p#/proc/} $(tr '\0' ' ' <"$p/cmdline" 2>/dev/null)";; esac; done
    echo "--- dmesg tail"; dmesg 2>/dev/null | tail -n 40
  } > "$_s/wifi-dual-fail.log" 2>&1; sync 2>/dev/null
  say "details copied to the stick: wifi-dual-fail.log"; }

up(){
  creds || return 1
  # already serving? (the supervisor calls this every few seconds)
  if [ -d "/sys/class/net/$I" ] && [ -n "$(ip4 "$I")" ] && \
     [ "$(wpa_cli -p "$WCTL" -i "$I" status 2>/dev/null | sed -n 's/^wpa_state=//p' | head -1)" = COMPLETED ]; then
    say "already up: $I $(ip4 "$I") (ssid $(wpa_cli -p "$WCTL" -i "$I" status 2>/dev/null | sed -n 's/^ssid=//p' | head -1))"
    return 0
  fi
  if [ -d "/sys/class/net/$I" ]; then say "$I already exists (type $(type_of $I))"
  else if_add || { say "REFUSED: the driver will not create $I while $W0 is '$(type_of $W0)' - AP+STA is not usable here"; return 1; }
       say "$I created (type $(type_of $I))"; fi
  ip link set "$I" up 2>>"$LOGF"
  mkdir -p "$WCTL"; chmod 700 "$WCTL"
  cat > "$WPACONF" <<EOF
ctrl_interface=$WCTL
update_config=0
network={
	ssid="$SSID"
	psk="$PSK"
}
EOF
  chmod 600 "$WPACONF"
  stop_client
  wpa_supplicant -B -i "$I" -c "$WPACONF" -P /tmp/.ndg_dual_wpa.pid >>"$LOGF" 2>&1; wrc=$?
  say "wpa_supplicant on $I started (rc=$wrc)${wrc:+ - see $LOGF}"
  say "associating $I with '$SSID'"
  i=0; st=""
  while [ $i -lt 25 ]; do
    st=$(wpa_cli -p "$WCTL" -i "$I" status 2>/dev/null | sed -n 's/^wpa_state=//p' | head -1)
    [ "$st" = COMPLETED ] && break; sleep 1; i=$((i+1))
  done
  say "assoc after ${i}s: wpa_state=${st:-NO-ANSWER (the supplicant has no control socket on $I)}"
  [ "$st" = COMPLETED ] || { say "FAILED: '$SSID' not associated on $I"; fail_dump; stop_client; return 1; }
  # DHCP WITHOUT a default route: SSH needs the connected route only, and a second default could
  # surprise the unit's own traffic. The address is requested as the one wlan0 had, so the laptop's
  # known address usually still works.
  cat > "$DHCONF" <<EOF
#!/bin/sh
case "\$1" in
  deconfig) ip addr flush dev "\$interface" 2>/dev/null ;;
  bound|renew) ip addr flush dev "\$interface" 2>/dev/null; ip addr add "\$ip/\$mask" dev "\$interface" ;;
esac
EOF
  chmod 755 "$DHCONF"
  # Ask for the address the home client last held, so `hu`/`ssh` keep working without re-discovering it.
  PREV=$(sed -n 's/.*up: \([0-9.]*\)\/[0-9]*.*/\1/p' "$AGENT/wifi-connect.log" 2>/dev/null | tail -n 1)
  if [ -n "$BB" ]; then
    if [ -n "$PREV" ]; then
      say "asking DHCP for the previous home address $PREV"
      "$BB" udhcpc -i "$I" -s "$DHCONF" -r "$PREV" -b -t 8 -T 2 >>"$LOGF" 2>&1
    else
      "$BB" udhcpc -i "$I" -s "$DHCONF" -b -t 8 -T 2 >>"$LOGF" 2>&1
    fi
  else
    say "WARN: no busybox udhcpc; add an address by hand"
  fi
  i=0; a=""
  while [ $i -lt 25 ]; do a=$(ip4 "$I"); [ -n "$a" ] && break; sleep 1; i=$((i+1)); done
  if [ -z "$a" ]; then say "FAILED: associated but no IPv4 on $I"; stop_client; return 1; fi
  if [ -n "$IPT" ]; then
    "$IPT" -C INPUT -i "$I" -p tcp --dport "$PORT" -j ACCEPT 2>/dev/null || \
      "$IPT" -I INPUT 1 -i "$I" -p tcp --dport "$PORT" -j ACCEPT 2>/dev/null
    "$IPT" -C INPUT -i "$I" -p icmp --icmp-type echo-request -j ACCEPT 2>/dev/null || \
      "$IPT" -I INPUT 1 -i "$I" -p icmp --icmp-type echo-request -j ACCEPT 2>/dev/null
  fi
  say "DUAL UP: $W0=$(type_of $W0) $(ip4 $W0)   $I=managed $a   SSH -> ssh -p $PORT root@$a"
  return 0
}

down(){
  stop_client
  [ -f /tmp/.ndg_dual_wpa.pid ] && kill "$(cat /tmp/.ndg_dual_wpa.pid)" 2>/dev/null
  if [ -n "$IPT" ]; then
    while "$IPT" -D INPUT -i "$I" -p tcp --dport "$PORT" -j ACCEPT 2>/dev/null; do :; done
    while "$IPT" -D INPUT -i "$I" -p icmp --icmp-type echo-request -j ACCEPT 2>/dev/null; do :; done
  fi
  [ -d "/sys/class/net/$I" ] && { ip addr flush dev "$I" 2>/dev/null; ip link set "$I" down 2>/dev/null; iw dev "$I" del 2>>"$LOGF"; }
  rm -f "$WPACONF" "$DHCONF" /tmp/.ndg_dual_wpa.pid
  say "dual client down ($I removed)"
}

status(){
  echo "wlan0 : $(type_of $W0) $(ip4 $W0)"
  echo "wlan1 : $( [ -d /sys/class/net/$I ] && { echo "$(type_of $I) $(ip4 $I)"; } || echo 'absent')"
  if [ -d "/sys/class/net/$I" ]; then
    echo "assoc : $(wpa_cli -p "$WCTL" -i "$I" status 2>/dev/null | sed -n 's/^\(wpa_state\|ssid\)=/\1=/p' | tr '\n' ' ')"
  fi
  echo "agent : port $PORT $( [ -f /tmp/.ndg_dual_wpa.pid ] && echo '(dual supplicant running)' )"
  echo "watch : $( [ -f /tmp/.ndg_dual_watch.pid ] && [ -d "/proc/$(cat /tmp/.ndg_dual_watch.pid)" ] && echo 'supervisor running' || echo 'not running' )"
  echo "ssh   : $( [ -n "$(ip4 $I)" ] && echo "ssh -p $PORT root@$(ip4 $I)" || echo 'only on the home client / after wifi-to-ssh' )"
}

# DEFAULT MODE: keep the home link alive for as long as the hotspot is up. Started by wireless-start.sh,
# so every AA start path (boot/early, hub row, wifi-mode aa) gets it. Exits when the hotspot is gone or
# a stop was requested, so `wifi-mode ssh` is never fought.
watch(){
  pidf=/tmp/.ndg_dual_watch.pid
  _o=$(cat "$pidf" 2>/dev/null)
  if [ -n "$_o" ] && [ "$_o" != $$ ] && [ -d "/proc/$_o" ] && \
     { tr '\0' ' ' <"/proc/$_o/cmdline" 2>/dev/null; } | grep -q 'wifi-dual.sh watch'; then
    say "supervisor already running (pid $_o)"; return 0; fi
  echo $$ > "$pidf"
  say "supervisor start (pid $$): keep $I on the home network while $W0 is the AA hotspot"
  fails=0; seen=0; waited=0; settle=-1
  while :; do
    if [ -f /tmp/.ndg_aa_stop ]; then
      [ -d "/sys/class/net/$I" ] && down
      say "stop requested; supervisor exit"; break
    fi
    # type_of needs the interface: without it the result is empty and the AP branch was never taken (the supervisor
    # never brought $I up in any build before 2026-12-14). This loop also starts BEFORE the hotspot exists.
    case "$(type_of "$W0")" in
      AP) if [ $seen = 0 ]; then seen=1; settle=20; say "$W0 is the hotspot: settling ${settle}s before the first attempt"; fi
        if [ $settle -gt 0 ]; then settle=$((settle-5))
        elif [ -d "/sys/class/net/$I" ] && [ -n "$(ip4 "$I")" ]; then :
        else
          up; rc=$?
          if [ $rc -ne 0 ]; then
            fails=$((fails+1))
            if [ $fails -ge 5 ]; then
              say "giving up after 5 failed attempts (home network out of range, or the driver refuses $I) - wifi-to-ssh still works"
              [ -d "/sys/class/net/$I" ] && down   # do not leave the extra interface on the radio for the rest of the drive
              break
            fi
            say "attempt $fails failed; retrying in 25 s"
            sleep 25
          else fails=0; fi
        fi ;;
      *)  if [ $seen = 1 ]; then down; say "hotspot gone; supervisor exit"; break; fi
          waited=$((waited+5))
          [ $waited -ge 600 ] && { say "no hotspot after ${waited}s; supervisor exit"; break; } ;;
    esac
    sleep 5
  done
  rm -f "$pidf"
}

case "${1:-status}" in
  up) up ;;
  down) down ;;
  watch) watch ;;
  toggle) if [ -d "/sys/class/net/$I" ]; then down; else up; fi ;;
  status) status ;;
  *) echo "usage: wifi-dual.sh up|down|watch|toggle|status"; exit 2 ;;
esac
