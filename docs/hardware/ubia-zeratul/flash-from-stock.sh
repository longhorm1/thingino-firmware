#!/bin/sh
# Runs on the camera under the STOCK firmware. Writes thingino over the whole
# flash chip. The stock system runs from RAM, that is why this works.
#   sh /media/sd/flash-from-stock.sh check     only looks, changes nothing
#   sh /media/sd/flash-from-stock.sh write     writes; the log is flash.log on the card
#
# On the card: thingino.bin, thingino.bin.md5 (first word: the sum) and the
# stock-backup.bin that backup-stock.sh made.
SD=/media/sd
IMG=$SD/thingino.bin
BAK=$SD/stock-backup.bin
stop() { echo "STOPPED, nothing written: $*"; exit 1; }
size() { set -- $(ls -l "$1"); echo "$5"; }
sum() { set -- $(md5sum "$1"); echo "$1"; }

case "$1" in check | write) ;; *) echo "usage: $0 check|write"; exit 1 ;; esac

grep -q " $SD " /proc/mounts || stop "no SD card on $SD"
ALL=
while read -r dev bytes rest; do
	[ "$bytes" = 01000000 ] && ALL=/dev/${dev%:}
done </proc/mtd
[ -n "$ALL" ] || stop "no 16 MB partition in /proc/mtd, this is another model"
[ -e /dev/watchdog ] || stop "no /dev/watchdog"
[ -f $SD/hold-stock.sh ] || stop "hold-stock.sh is missing on the card"

[ -f $IMG ] && [ -f $IMG.md5 ] || stop "thingino.bin or thingino.bin.md5 is missing"
[ "$(size $IMG)" = 16777216 ] || stop "thingino.bin is not 16777216 bytes long"
read -r want rest <$IMG.md5
[ "$(sum $IMG)" = "$want" ] || stop "thingino.bin is damaged"
[ -f $BAK ] && [ -f $BAK.md5 ] || stop "no backup on the card, run backup-stock.sh first"
[ "$(size $BAK)" = 16777216 ] || stop "stock-backup.bin is not 16777216 bytes long"
read -r want rest <$BAK.md5
[ "$(sum $BAK)" = "$want" ] || stop "stock-backup.bin is damaged"
echo "CHECK OK: image and backup are fine, target $ALL"
[ "$1" = write ] || exit 0

if [ -z "$FLASH_DETACHED" ]; then
	echo "Writing in the background. Do not cut the power. Log: $SD/flash.log"
	FLASH_DETACHED=1 sh "$0" write >$SD/flash.log 2>&1 </dev/null &
	exit 0
fi
trap '' HUP INT TERM

sh $SD/hold-stock.sh || { echo "nothing written"; exit 1; }

# Nothing may write to the chip any more.
umount /system 2>/dev/null
umount /audio 2>/dev/null
if ! umount /config 2>/dev/null && ! mount -o remount,ro /config; then
	echo "/config is still in use, nothing written. Cut the power and start again."
	exit 1
fi

n=1
while [ $n -le 3 ]; do
	echo "writing, try $n"
	if flashcp -v $IMG $ALL; then
		echo "FLASH OK, restarting"
		sync
		sleep 2
		reboot -f
		sleep 60
	fi
	n=$((n + 1))
done
echo "WRITING FAILED. Leave the power on: the system still runs from RAM."
echo "Log in and try by hand: flashcp -v $IMG $ALL"
echo "or go back:             flashcp -v $BAK $ALL"
while :; do sleep 60; done
