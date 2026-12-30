#!/bin/sh
# Runs on the camera under the STOCK firmware. Stops its programs and keeps the
# camera from restarting meanwhile. Lasts until the next restart, changes
# nothing in the flash chip. The two other scripts call this by themselves.
#   sh /media/sd/hold-stock.sh
PID=/tmp/ubia-hold.pid

[ -s $PID ] && kill -0 "$(cat $PID)" 2>/dev/null && exit 0

# The stock watchdog program restarts the camera when the others are gone, so
# it goes first, and the hardware watchdog gets its food from here.
killall -9 ubia_watchdog 2>/dev/null
n=0
while :; do
	(
		trap '' HUP INT
		i=0
		while :; do
			printf w
			# "still alive" for the power controller, which otherwise
			# may cut the power after about 5 minutes
			[ $((i % 10)) = 0 ] && printf '\173\004\342\142' >/dev/ttyS2 2>/dev/null
			i=$((i + 1))
			sleep 1
		done
	) >/dev/watchdog 2>/dev/null &
	echo $! >$PID
	sleep 1
	kill -0 "$(cat $PID)" 2>/dev/null && break
	n=$((n + 1))
	if [ $n -ge 10 ]; then
		echo "Cannot take over the watchdog. Cut the power and start again."
		exit 1
	fi
done
killall -9 ubia_t40 ubia_first 2>/dev/null
sleep 1
echo "HOLDING: the stock programs are stopped, the camera stays on"
