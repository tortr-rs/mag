#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 The Chamesle Project
# winchester's tests (winchester is mag called as winchester, svc or init): a scratch root with services in all four formats, a supervisor started with --standalone
# on it, and checks of what it does. nothing outside the scratch root is touched. ./tests/run.sh [-v]
cd "$(dirname "$0")/.." || exit 1
MAG=$PWD/mag
[ -x "$MAG" ] || { echo "build mag first: ./build.sh" >&2; exit 1; }
T=$(mktemp -d "${TMPDIR:-/tmp}/winchester-test.XXXXXX") || exit 1
mkdir -p "$T/sbin"
ln -s "$MAG" "$T/sbin/winchester"   # mag is winchester when called by that name
ln -s "$MAG" "$T/sbin/svc"
ln -s "$MAG" "$T/sbin/init"
W=$T/sbin/winchester
export WINCHESTER_ROOT=$T WINCHESTER_SOCK=$T/w.sock T
VERBOSE=$1
pass=0 fail=0 DPID=

cleanup() {
	[ -n "$DPID" ] && kill "$DPID" 2>/dev/null && wait "$DPID" 2>/dev/null
	rm -r "$T"
}
trap cleanup EXIT
trap 'exit 1' INT TERM

ok() { pass=$((pass + 1)); [ -n "$VERBOSE" ] && echo "ok   $1"; return 0; }
no() { fail=$((fail + 1)); echo "FAIL $1"; [ -n "$2" ] && printf '%s\n' "$2" | sed 's/^/     /'; return 0; }
check() {   # check name expected actual
	if [ "$2" = "$3" ]; then ok "$1"; else no "$1" "want: $2
got:  $3"; fi
}
has() {     # has name needle haystack
	case "$3" in *"$2"*) ok "$1" ;; *) no "$1" "want to see: $2
in: $3" ;; esac
}
w() { "$W" "$@"; }
state() { w status "$1" 2>&1 | sed -n '1s/^[^:]*: \([a-z]*\).*/\1/p'; }
pidof_svc() { w status "$1" | sed -n '1s/.*pid \([0-9]*\).*/\1/p'; }
waitfor() {  # waitfor service state [tenths]
	n=${3:-50}
	while [ "$n" -gt 0 ]; do [ "$(state "$1")" = "$2" ] && return 0; sleep 0.1; n=$((n - 1)); done
	return 1
}
waitfile() { n=${2:-50}; while [ "$n" -gt 0 ]; do [ -s "$1" ] && return 0; sleep 0.1; n=$((n - 1)); done; return 1; }
events() { tr '\n' ' ' <"$T/ev" | sed 's/ $//'; }
clear_ev() { : >"$T/ev"; }
# the order winchester brought services up in, from its own log, since the last mark_log
mark_log() { LOGMARK=$(wc -l <"$T/daemon.log"); }
startorder() {
	tail -n +$((LOGMARK + 1)) "$T/daemon.log" | sed -n -e 's/^winchester: \([^:]*\): running.*/\1/p' -e 's/^winchester: \([^:]*\): done$/\1/p' | tr '\n' ' ' | sed 's/ $//'
}
first() {  # first name before-this: is name up before before-this
	o=" $(startorder) "
	case "$o" in *" $2 "*) ;; *) no "$3" "$2 never came up: $o"; return ;; esac
	case "${o%% $2 *} " in *" $1 "*) ok "$3" ;; *) no "$3" "order: $o" ;; esac
}

mkdir -p "$T/etc/systemd/system" "$T/usr/lib/systemd/system" "$T/etc/sv" "$T/etc/dinit.d" "$T/etc/init.d" "$T/etc/conf.d" "$T/run" "$T/bin"
: >"$T/ev"
# a service body: note that it started, note when it is told to stop, then wait
cat >"$T/bin/svc" <<'EOF'
#!/bin/sh
echo "start:$1" >>"$T/ev"
trap 'echo "stop:$1" >>"$T/ev"; exit 0' TERM
echo "$1 says hello"
while :; do sleep 1 & wait $!; done
EOF
chmod +x "$T/bin/svc"
S=$T/bin/svc

# ---- systemd
cat >"$T/etc/systemd/system/sa.service" <<EOF
[Unit]
Description=systemd a
[Service]
ExecStart=$S sa
EOF
cat >"$T/usr/lib/systemd/system/sb.service" <<EOF
[Unit]
Description=systemd b, needs a
Requires=sa.service network.target
After=sa.service
[Service]
Type=simple
ExecStart=$S sb
ExecStop=/bin/sh -c 'echo "execstop:sb:\$MAINPID" >>"\$T/ev"'
EOF
# an override in /etc wins over /usr/lib
cat >"$T/usr/lib/systemd/system/sa.service" <<EOF
[Service]
ExecStart=/usr/bin/false
EOF
cat >"$T/etc/systemd/system/oneshot.service" <<EOF
[Service]
Type=oneshot
RemainAfterExit=yes
Environment="GREETING=hello there" PLAIN=yes
EnvironmentFile=-$T/missing.env
EnvironmentFile=$T/one.env
ExecStartPre=-/usr/bin/false
ExecStart=/bin/sh -c 'echo "oneshot:\$GREETING:\$PLAIN:\$FROMFILE" >>"\$T/ev"'
ExecStart=/bin/sh -c 'echo "oneshot:second" >>"\$T/ev"'
ExecStop=/bin/sh -c 'echo "oneshot:stop" >>"\$T/ev"'
EOF
echo 'FROMFILE="from file"' >"$T/one.env"
cat >"$T/etc/systemd/system/badpre.service" <<EOF
[Service]
ExecStartPre=/usr/bin/false
ExecStart=$S badpre
EOF
cat >"$T/etc/systemd/system/split.service" <<EOF
[Service]
Type=oneshot
Environment="ARGS=one two  three" ONE=x\ y
ExecStart=/bin/sh -c 'echo "split:\$#:\$1:\$2:\$3" >>"\$T/ev"' sh \$ARGS
ExecStart=/bin/sh -c 'echo "split:\$#:\$1" >>"\$T/ev"' sh \${ARGS}
EOF
cat >"$T/etc/systemd/system/inst@.service" <<EOF
[Unit]
Description=instance %i of %p
[Service]
ExecStart=$S %n
EOF
mkdir -p "$T/etc/systemd/system/sa.service.d"
cat >"$T/etc/systemd/system/sa.service.d/10-env.conf" <<EOF
[Service]
Environment=DROPIN=yes
EOF
cat >"$T/etc/systemd/system/forky.service" <<EOF
[Service]
Type=forking
PIDFile=$T/run/forky.pid
ExecStart=/bin/sh -c '$S forky </dev/null >/dev/null 2>&1 & echo \$! >$T/run/forky.pid'
EOF
cat >"$T/etc/systemd/system/crashy.service" <<EOF
[Service]
ExecStart=/bin/sh -c 'echo "crash" >>"\$T/ev"; sleep 0.2; exit 3'
Restart=on-failure
RestartSec=100ms
EOF
cat >"$T/etc/systemd/system/clean.service" <<EOF
[Service]
ExecStart=/bin/sh -c 'exit 0'
Restart=on-failure
EOF
cat >"$T/etc/systemd/system/norun.service" <<EOF
[Service]
ExecStart=$T/does/not/exist
EOF
cat >"$T/etc/systemd/system/needsghost.service" <<EOF
[Unit]
Requires=ghost.service
[Service]
ExecStart=$S needsghost
EOF
cat >"$T/etc/systemd/system/cyc1.service" <<EOF
[Unit]
Wants=cyc2.service
After=cyc2.service
[Service]
ExecStart=$S cyc1
EOF
cat >"$T/etc/systemd/system/cyc2.service" <<EOF
[Unit]
Wants=cyc1.service
After=cyc1.service
[Service]
ExecStart=$S cyc2
EOF
cat >"$T/etc/systemd/system/stubborn.service" <<EOF
[Service]
ExecStart=/bin/sh -c 'trap "" TERM; echo "start:stubborn" >>"\$T/ev"; while :; do sleep 1; done'
TimeoutStopSec=1
EOF
cat >"$T/etc/systemd/system/mix.service" <<EOF
[Unit]
Description=systemd unit after a dinit service and an OpenRC one
Requires=dd.service
After=dd.service ob.service
Wants=ob.service
[Service]
ExecStart=$S mix
EOF

# ---- dinit
cat >"$T/etc/dinit.d/d0" <<EOF
# dinit base
type = process
command = $S d0
restart = false
EOF
cat >"$T/etc/dinit.d/dd" <<EOF
type = process
command = $S
command += dd
depends-on = d0
waits-for = dw
logfile = $T/dd.log
stop-timeout = 2
EOF
cat >"$T/etc/dinit.d/dw" <<EOF
type = scripted
command = /bin/sh -c "echo start:dw >>$T/ev"
stop-command = /bin/sh -c "echo stop:dw >>$T/ev"
EOF
cat >"$T/etc/dinit.d/dcrash" <<EOF
type = process
command = /bin/sh -c "echo dcrash >>$T/ev; exit 1"
restart = yes
restart-delay = 0.1
restart-limit-count = 3
restart-limit-interval = 10
EOF
cat >"$T/etc/dinit.d/dbg" <<EOF
type = bgprocess
command = /bin/sh -c "$S dbg </dev/null >/dev/null 2>&1 & echo \$! >$T/run/dbg.pid"
pid-file = $T/run/dbg.pid
EOF
cat >"$T/etc/dinit.d/dmile" <<EOF
type = internal
depends-on = d0
EOF

# ---- runit
mkdir -p "$T/etc/sv/r1/log" "$T/etc/sv/r2" "$T/etc/sv/rdown"
cat >"$T/etc/sv/r1/run" <<EOF
#!/bin/sh
exec $S r1
EOF
cat >"$T/etc/sv/r1/finish" <<EOF
#!/bin/sh
echo "finish:r1:\$1:\$2" >>"\$T/ev"
EOF
cat >"$T/etc/sv/r1/log/run" <<EOF
#!/bin/sh
while read -r l; do echo "logged: \$l"; done >>$T/r1.log
EOF
cat >"$T/etc/sv/r2/run" <<'EOF'
#!/bin/sh
echo "r2 run" >>"$T/ev"
sleep 0.2
exit 7
EOF
cat >"$T/etc/sv/r2/finish" <<'EOF'
#!/bin/sh
echo "finish:r2:$1:$2" >>"$T/ev"
EOF
cat >"$T/etc/sv/rdown/run" <<EOF
#!/bin/sh
exec $S rdown
EOF
touch "$T/etc/sv/rdown/down"
chmod +x "$T/etc/sv/r1/run" "$T/etc/sv/r1/finish" "$T/etc/sv/r1/log/run" "$T/etc/sv/r2/run" "$T/etc/sv/r2/finish" "$T/etc/sv/rdown/run"

# ---- OpenRC
cat >"$T/etc/init.d/oa" <<EOF
#!/sbin/openrc-run
description="openrc a, a background command"
command=$S
command_args="oa"
command_background=yes
pidfile=/run/oa.pid
depend() {
	need r1
	after d0
}
start_pre() {
	echo "start_pre:oa:\$RC_SVCNAME:\$OA_OPT" >>"\$T/ev"
}
EOF
echo 'OA_OPT=from-conf.d' >"$T/etc/conf.d/oa"
cat >"$T/etc/init.d/ob" <<'EOF'
#!/sbin/openrc-run
description="openrc b, with its own start and stop"
depend() {
	use oa
	provide obvirt
}
start() {
	ebegin "Starting ob"
	echo "start:ob" >>"$T/ev"
	eend 0
}
stop() {
	echo "stop:ob" >>"$T/ev"
}
EOF
cat >"$T/etc/init.d/oc" <<EOF
#!/sbin/openrc-run
supervisor=supervise-daemon
command=/bin/sh
command_args_foreground="-c 'echo oc >>$T/ev; exit 1'"
respawn_delay=0
respawn_max=2
respawn_period=10
depend() {
	need obvirt
	need net
}
EOF
cat >"$T/etc/init.d/od" <<EOF
#!/sbin/openrc-run
command=$S
command_args=od
command_background=true
start() {
	checkpath -d -m 0700 "$T/run/od.d"
	default_start
}
EOF
# like eudev's udev: no start(), the command chosen in start_pre
cat >"$T/etc/init.d/oe" <<EOF
#!/sbin/openrc-run
command_args=oe
command_background=yes
start_pre() {
	command=$S
}
EOF
chmod +x "$T/etc/init.d/oa" "$T/etc/init.d/ob" "$T/etc/init.d/oc" "$T/etc/init.d/od" "$T/etc/init.d/oe"

# ---------------------------------------------------------------- offline: parsing

out=$(w show sa)
has "show: /etc beats /usr/lib" "file      $T/etc/systemd/system/sa.service" "$out"
has "show: drop-in read" "env       DROPIN=yes" "$out"
out=$(w show sb)
has "show: Requires keeps services, drops targets" "need      sa
" "$out
"
out=$(w show inst@one)
has "show: template instance" "desc      instance one of inst" "$out"
has "show: %n" "start     $S inst@one.service" "$out"
out=$(w show dd)
has "show: dinit command +=" "start     $S dd" "$out"
has "show: dinit depends-on" "need      d0" "$out"
has "show: dinit waits-for" "want      dw" "$out"
out=$(w show r1)
has "show: runit finish" "finish    $T/etc/sv/r1/finish" "$out"
has "show: runit log/run" "logger    $T/etc/sv/r1/log/run" "$out"
out=$(w show oa)
has "show: openrc need" "need      r1" "$out"
has "show: openrc process kind" "type      process" "$out"
has "show: openrc start_pre" "pre       sh: start_pre" "$out"
out=$(w show ob)
has "show: openrc own start" "type      scripted" "$out"
has "show: openrc provide" "provide   obvirt" "$out"
out=$(w show oc)
has "show: supervise-daemon respawns" "restart   always after 0ms, at most 2 in 10s" "$out"
out=$(w show nosuch 2>&1); check "show: missing service fails" "winchester: nosuch: no such service" "$out"
out=$(w list)
has "list offline: all four formats" "sa                           systemd" "$out"
has "list offline: runit" "r1                           runit" "$out"
has "list offline: dinit" "dd                           dinit" "$out"
has "list offline: openrc" "oa                           openrc" "$out"
out=$(w status sa 2>&1); code=$?
check "status without a supervisor" "4" "$code"

# ---------------------------------------------------------------- the supervisor

"$W" --standalone -n >"$T/daemon.log" 2>&1 &
DPID=$!
n=50; while [ $n -gt 0 ] && ! w ping >/dev/null 2>&1; do sleep 0.1; n=$((n - 1)); done
has "supervisor answers" "winchester" "$(w ping 2>&1)"
has "svc is winchester" "winchester" "$("$T/sbin/svc" ping 2>&1)"
has "mag svc is winchester" "winchester" "$("$MAG" svc ping 2>&1)"
has "mag winchester is winchester" "winchester" "$("$MAG" winchester ping 2>&1)"
check "mag is still mag" "mag $("$MAG" --version | cut -d' ' -f2)" "$("$MAG" --version)"
out=$("$T/sbin/init" 2>&1); code=$?
check "init, not PID 1, will not boot" "1" "$code"
has "  and says so" "init runs as PID 1" "$out"

# systemd: dependency order and fire
mark_log
out=$(w fire sb); code=$?
check "fire sb" "0" "$code"
has "fire sb says fired" "sb: fired" "$out"
waitfile "$T/ev"; sleep 0.3
check "Requires+After: sa before sb" "sa sb" "$(startorder)"
check "sa running" "running" "$(state sa)"
check "sb running" "running" "$(state sb)"
has "status shows the format" "systemd process" "$(w status sb)"
has "service output in its log" "sb says hello" "$(w logs -n 5 sb)"

# cease: what needs it stops first
clear_ev
sbpid=$(pidof_svc sb)
w cease sa >/dev/null
check "cease sa: sb stopped too" "stopped" "$(state sb)"
check "cease sa: sa stopped" "stopped" "$(state sa)"
check "cease order: ExecStop of sb, sb, then sa" "execstop:sb:$sbpid stop:sb stop:sa" "$(events)"

# reload: a new process
w fire sa >/dev/null
p1=$(pidof_svc sa)
w reload sa >/dev/null
p2=$(pidof_svc sa)
[ -n "$p1" ] && [ -n "$p2" ] && [ "$p1" != "$p2" ] && ok "reload: new pid" || no "reload: new pid" "$p1 -> $p2"
check "reload: running again" "running" "$(state sa)"
w restart sa >/dev/null
check "restart is reload" "running" "$(state sa)"

# magdump: kill -9 and cold start, no ExecStop
w fire sb >/dev/null
sleep 0.3
clear_ev
p1=$(pidof_svc sb)
w magdump sb >/dev/null
p2=$(pidof_svc sb)
sleep 0.3
[ -n "$p2" ] && [ "$p1" != "$p2" ] && ok "magdump: new pid" || no "magdump: new pid" "$p1 -> $p2"
kill -0 "$p1" 2>/dev/null && no "magdump: old process dead" || ok "magdump: old process dead"
check "magdump: no stop commands, no TERM" "start:sb" "$(events)"
has "magdump logged" "magdump: killed" "$(cat "$T/var/log/winchester/sb.log")"
check "magdump: no film without a terminal" "" "$(w magdump sb | grep dead)"
film=$(TERM=xterm script -q /dev/null sh -c "/bin/stty cols 80; '$W' magdump sb" </dev/null | tr '\r' '\n')
has "magdump: the film" "sb is dead" "$film"
check "magdump: the name stands still" "1" "$(echo "$film" | sed -n 's/^\(=--=.* \)sb$/\1/p' | awk '{ print length }' | sort -u | wc -l | tr -d ' ')"
has "magdump: no film in a narrow terminal" "0" "$(TERM=xterm script -q /dev/null sh -c "/bin/stty cols 20; '$W' magdump sb" </dev/null | grep -c dead)"
w cease sa >/dev/null

# oneshot, environment, prefixes
clear_ev
out=$(w fire oneshot); check "oneshot fires" "oneshot: done" "$out"
check "oneshot: Environment, EnvironmentFile, '-' prefixes, both ExecStart" "oneshot:hello there:yes:from file oneshot:second" "$(events)"
check "oneshot remains" "done" "$(state oneshot)"
w cease oneshot >/dev/null
check "oneshot ExecStop on cease" "oneshot:hello there:yes:from file oneshot:second oneshot:stop" "$(events)"
clear_ev
w fire split >/dev/null
check "\$VAR splits, \${VAR} does not" "split:3:one:two:three split:1:one two  three" "$(events)"

# failures
out=$(w fire badpre); code=$?
check "failing ExecStartPre fails" "1" "$code"
has "  and says why" "start-pre exited with status 1" "$out"
check "  state failed" "failed" "$(state badpre)"
out=$(w fire norun); code=$?
check "missing binary fails" "1" "$code"
has "  and says why" "No such file" "$out$(cat "$T/var/log/winchester/norun.log")"
out=$(w fire needsghost); code=$?
check "Requires on a missing unit fails" "1" "$code"
has "  and says why" "ghost" "$out"
out=$(w fire nosuch); code=$?
check "fire unknown" "1" "$code"
out=$(w fire ../etc 2>&1); code=$?
check "names cannot climb" "2" "$code"

# template
w fire inst@one >/dev/null
check "template instance runs" "running" "$(state inst@one)"
has "  with %n expanded" "start:inst@one.service" "$(events)"
w cease inst@one >/dev/null

# forking with PIDFile
w fire forky >/dev/null
fp=$(cat "$T/run/forky.pid" 2>/dev/null)
check "forking: main pid from PIDFile" "$fp" "$(pidof_svc forky)"
check "forking: running" "running" "$(state forky)"
w cease forky >/dev/null
sleep 0.2
kill -0 "$fp" 2>/dev/null && no "forking: daemon stopped" || ok "forking: daemon stopped"

# crash restarts, then the limit
clear_ev
w fire crashy >/dev/null
waitfor crashy failed 80 && ok "Restart=on-failure gives up after the burst limit" || no "Restart=on-failure gives up after the burst limit" "$(w status crashy)"
check "  restarted 5 times (6 runs)" "6" "$(grep -c crash "$T/ev")"
has "  says why" "restarting too fast" "$(w status crashy)"
w fire clean >/dev/null; sleep 0.4
check "Restart=on-failure: a clean exit stays down" "stopped" "$(state clean)"
w cease crashy >/dev/null
w fire crashy >/dev/null
waitfor crashy restarting 20 && ok "fire resets the limit" || no "fire resets the limit" "$(w status crashy)"
w cease crashy >/dev/null
check "cease stops a restart loop" "stopped" "$(state crashy)"

# stop timeout: TERM ignored, KILL after TimeoutStopSec
w fire stubborn >/dev/null
sp=$(pidof_svc stubborn)
sleep 0.2
t0=$(date +%s)
w cease stubborn >/dev/null
t1=$(date +%s)
check "TERM-proof service is killed" "stopped" "$(state stubborn)"
[ $((t1 - t0)) -ge 1 ] && [ $((t1 - t0)) -le 4 ] && ok "  after TimeoutStopSec" || no "  after TimeoutStopSec" "$((t1 - t0))s"
has "  logged" "KILL" "$(cat "$T/var/log/winchester/stubborn.log")"

# dependency cycle: both start, no hang
out=$(w fire cyc1); code=$?
check "Wants/After cycle still starts" "0" "$code"
check "  cyc2 too" "running" "$(state cyc2)"
w cease cyc1 cyc2 >/dev/null

# ---- dinit
clear_ev
mark_log
out=$(w fire dd); code=$?
check "dinit: fire dd" "0" "$code"
sleep 0.3
first d0 dd "dinit: d0 (depends-on) before dd"
first dw dd "dinit: dw (waits-for, scripted) before dd"
has "dinit: logfile" "dd says hello" "$(cat "$T/dd.log" 2>/dev/null)"
check "dinit: scripted stays up" "running" "$(state dw)"
clear_ev
w cease d0 >/dev/null
check "dinit: depends-on cascade on cease" "stop:dd stop:d0" "$(events)"
w cease dw >/dev/null
check "dinit: stop-command" "stop:dd stop:d0 stop:dw" "$(events)"
clear_ev
w fire dcrash >/dev/null
waitfor dcrash failed 60 && ok "dinit: restart-limit-count" || no "dinit: restart-limit-count" "$(w status dcrash)"
check "  3 restarts, 4 runs" "4" "$(grep -c dcrash "$T/ev")"
w fire dbg >/dev/null
check "dinit: bgprocess pid-file" "$(cat "$T/run/dbg.pid")" "$(pidof_svc dbg)"
w cease dbg >/dev/null
out=$(w fire dmile)
check "dinit: internal milestone" "dmile: fired" "$out"
check "  pulled in its dependency" "running" "$(state d0)"
w cease d0 >/dev/null
check "  and goes down with it" "stopped" "$(state dmile)"

# ---- runit
clear_ev
w fire r1 >/dev/null
waitfile "$T/r1.log" 30
check "runit: running" "running" "$(state r1)"
has "runit: stdout through log/run" "logged: r1 says hello" "$(cat "$T/r1.log" 2>/dev/null)"
rp1=$(pidof_svc r1)
kill -9 "$rp1"
sleep 1.5
rp2=$(pidof_svc r1)
[ -n "$rp2" ] && [ "$rp1" != "$rp2" ] && ok "runit: restarted after a crash" || no "runit: restarted after a crash" "$rp1 -> $rp2"
has "runit: finish gets exit code and signal" "finish:r1:-1:9" "$(events)"
w cease r1 >/dev/null
has "runit: finish on stop" "finish:r1:0:0" "$(events)"
clear_ev
w fire r2 >/dev/null
sleep 2.6
n=$(grep -c "r2 run" "$T/ev")
[ "$n" -ge 2 ] && [ "$n" -le 4 ] && ok "runit: restarts forever, 1s apart when it dies fast" || no "runit: restarts forever, 1s apart when it dies fast" "$n runs in 2.6s"
has "runit: finish with the exit code" "finish:r2:7:0" "$(events)"
w cease r2 >/dev/null
check "runit: cease" "stopped" "$(state r2)"

# ---- OpenRC
clear_ev
mark_log
out=$(w fire oa); code=$?
check "openrc: fire oa" "0" "$code"
sleep 0.3
ev=$(events)
first r1 oa "openrc: need r1 started first"
has "openrc: start_pre with RC_SVCNAME and conf.d" "start_pre:oa:oa:from-conf.d" "$ev"
has "openrc: command_background runs supervised" "start:oa" "$ev"
w fire ob >/dev/null
check "openrc: own start()" "running" "$(state ob)"
has "openrc: start() ran" "start:ob" "$(events)"
has "openrc: ebegin output in the log" "* Starting ob ..." "$(cat "$T/var/log/winchester/ob.log")"
clear_ev
w cease ob >/dev/null
check "openrc: own stop()" "stop:ob" "$(events)"
clear_ev
out=$(w fire oc)
check "openrc: need through provide (obvirt is ob)" "running" "$(state ob)"
has "openrc: a virtual need nothing provides is let go" "needs 'net', which nothing provides" "$(cat "$T/var/log/winchester/oc.log")"
waitfor oc failed 50 && ok "openrc: supervise-daemon respawn_max" || no "openrc: supervise-daemon respawn_max" "$(w status oc)"
check "  3 runs" "3" "$(grep -c '^oc$' "$T/ev")"
w fire od >/dev/null
check "openrc: start() calling default_start" "running" "$(state od)"
[ -d "$T/run/od.d" ] && ok "openrc: checkpath" || no "openrc: checkpath"
odp=$(pidof_svc od)
[ -n "$odp" ] && ok "  tracks the backgrounded command" || no "  tracks the backgrounded command" "$(w status od)"
w cease od >/dev/null
sleep 0.2
[ -n "$odp" ] && kill -0 "$odp" 2>/dev/null && no "  and stops it" || ok "  and stops it"
clear_ev
w fire oe >/dev/null
check "openrc: the command start_pre sets" "running" "$(state oe)"
waitfile "$T/ev" && has "  is started" "start:oe" "$(events)"
oep=$(pidof_svc oe)
[ -n "$oep" ] && kill -0 "$oep" 2>/dev/null && ok "  and tracked" || no "  and tracked" "$(w status oe)"
w cease oe >/dev/null
sleep 0.2
[ -n "$oep" ] && kill -0 "$oep" 2>/dev/null && no "  and stopped" || ok "  and stopped"

# ---- across formats
clear_ev
w cease ob >/dev/null
mark_log
out=$(w fire mix); code=$?
check "mixed: systemd unit needing dinit, after OpenRC" "0" "$code"
first dd mix "mixed: dinit dd before mix"
first ob mix "mixed: openrc ob (Wants+After) before mix"
w cease d0 >/dev/null
check "mixed: cease d0 takes down dd and mix" "stopped stopped" "$(state dd) $(state mix)"

# status of everything, list
out=$(w status)
has "status lists what was asked for" "oa: running" "$out"
out=$(w list)
has "list from the supervisor" "oa                           openrc   running" "$out"
out=$(w reboot 2>&1); code=$?
check "reboot refused when not init" "1" "$code"

# ---- chamber, and a boot
w unchamber sa >/dev/null 2>&1
out=$(w chamber sb dd r1 rdown nosuch 2>&1); code=$?
check "chamber: unknown name fails" "1" "$code"
has "chamber: chambered" "sb: chambered" "$out"
[ -L "$T/etc/winchester/enabled/sb" ] && ok "chamber: symlink in enabled/" || no "chamber: symlink in enabled/"
w enable oa >/dev/null
w unchamber oa >/dev/null
[ -e "$T/etc/winchester/enabled/oa" ] && no "unchamber" || ok "unchamber"
w exit >/dev/null
wait "$DPID"; code=$?; DPID=
check "exit: supervisor stops cleanly" "0" "$code"
[ -e "$WINCHESTER_SOCK" ] && no "exit: socket removed" || ok "exit: socket removed"
pgrep -f "$T/bin/svc" >/dev/null && no "exit: every service stopped" "$(pgrep -af "$T/bin/svc")" || ok "exit: every service stopped"

clear_ev
mark_log
"$W" --standalone >>"$T/daemon.log" 2>&1 &
DPID=$!
n=50; while [ $n -gt 0 ] && ! w ping >/dev/null 2>&1; do sleep 0.1; n=$((n - 1)); done
waitfor sb running 30; waitfor dd running 30; waitfor r1 running 30
check "boot: chambered services up" "running running running" "$(state sb) $(state dd) $(state r1)"
first sa sb "boot: sa pulled in before sb"
first d0 dd "boot: d0 before dd"
check "boot: runit down file respected" "stopped" "$(state rdown)"
clear_ev
kill -TERM "$DPID"; wait "$DPID"; DPID=
ev=$(events)
has "SIGTERM: stops services" "stop:sb" "$ev"
case "$ev" in *stop:sa*stop:sb*) no "shutdown order: sb before sa" "$ev" ;; *) ok "shutdown order: sb before sa" ;; esac
case "$ev" in *stop:d0*stop:dd*) no "shutdown order: dd before d0" "$ev" ;; *) ok "shutdown order: dd before d0" ;; esac

# ---- PID 1, in a new pid, user, mount and uts namespace (skipped where unshare is not allowed)
if unshare -Upfrmu --mount-proc true 2>/dev/null; then
	mkdir -p "$T/p1/etc/winchester/enabled" "$T/p1/etc/systemd/system" "$T/p1/etc/sysctl.d" "$T/p1/sys" "$T/p1/proc"
	cp "$T/etc/systemd/system/sa.service" "$T/p1/etc/systemd/system/"
	ln -s /x "$T/p1/etc/winchester/enabled/sa"
	echo winchester-test >"$T/p1/etc/hostname"
	mkdir -p "$T/p1/fakesys/kernel"; : >"$T/p1/fakesys/kernel/test_knob"
	echo "kernel.test_knob = 42" >"$T/p1/etc/sysctl.d/50-test.conf"
	cat >"$T/p1/etc/winchester/boot" <<EOF
echo "boot hook as pid \$\$, host \$(cat /proc/sys/kernel/hostname)" >>$T/ev
EOF
	cat >"$T/p1/etc/winchester/shutdown" <<EOF
echo "shutdown hook" >>$T/ev
EOF
	clear_ev
	WINCHESTER_ROOT=$T/p1 WINCHESTER_SOCK=$T/p1/run/winchester.sock WINCHESTER_SYSCTL=$T/p1/fakesys \
		unshare -Upfrmu --mount-proc "$W" >"$T/pid1.log" 2>&1 &
	UPID=$!
	n=60; while [ $n -gt 0 ] && ! grep -q start:sa "$T/ev"; do sleep 0.1; n=$((n - 1)); done
	has "pid1: boot hook ran with the hostname set" "host winchester-test" "$(events)"
	has "pid1: chambered service started" "start:sa" "$(events)"
	check "pid1: sysctl.d applied" "42" "$(cat "$T/p1/fakesys/kernel/test_knob")"
	has "pid1: booting message" "booting" "$(cat "$T/pid1.log")"
	# the supervisor's socket lives in the namespace's own /run (a tmpfs), so ask it from inside: signal it instead
	pid1=$(pgrep -P "$UPID" -f "$W" | head -1)
	[ -z "$pid1" ] && pid1=$(pgrep -n -f "^$W\$")
	kill -USR2 "$pid1" 2>/dev/null
	n=80; while [ $n -gt 0 ] && kill -0 "$UPID" 2>/dev/null; do sleep 0.1; n=$((n - 1)); done
	kill -0 "$UPID" 2>/dev/null && { no "pid1: SIGUSR2 powers off" "$(cat "$T/pid1.log")"; kill -9 "$UPID"; } || ok "pid1: SIGUSR2 powers off"
	wait "$UPID" 2>/dev/null
	ev=$(events)
	has "pid1: services stopped first" "stop:sa" "$ev"
	has "pid1: shutdown hook" "shutdown hook" "$ev"
	has "pid1: says powering off" "powering off" "$(cat "$T/pid1.log")"
else
	echo "skip PID 1 tests: unshare -Upfrmu not allowed here"
fi

# arch-chroot runs what it is given as PID 1 of a new PID namespace: a command there is a command, not a boot
if unshare -Urfp true 2>/dev/null; then
	mkdir -p "$T/ac/etc/init.d"; printf '#!/sbin/openrc-run\ncommand=/bin/true\n' >"$T/ac/etc/init.d/acs"
	out=$(unshare -Urfp env WINCHESTER_ROOT="$T/ac" timeout 10 "$T/sbin/svc" chamber acs 2>&1)
	check "PID 1 in arch-chroot: svc chamber is a command" "acs: chambered" "$out"
	out=$(unshare -Urfp timeout 10 "$MAG" --version 2>&1)
	has "PID 1 in arch-chroot: mag --version is mag" "mag " "$out"
fi

[ -n "$VERBOSE" ] && { echo "--- daemon log"; cat "$T/daemon.log"; }
echo "$pass passed, $fail failed"
[ "$fail" = 0 ]
