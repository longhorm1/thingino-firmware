#!/bin/sh
# Runs on the camera under the STOCK firmware. Copies the whole flash chip to
# the SD card and checks the copy. Changes nothing in the flash chip.
#   sh /media/sd/backup-stock.sh
SD=/media/sd
OUT=$SD/stock-backup.bin
stop() { echo "STOPPED: $*"; exit 1; }

grep -q " $SD " /proc/mounts || stop "no SD card on $SD"

# the partition that spans all of the 16 MB
ALL=
while read -r dev size rest; do
	[ "$size" = 01000000 ] && ALL=/dev/${dev%:}
done </proc/mtd
[ -n "$ALL" ] || stop "no 16 MB partition in /proc/mtd, this is another model"

[ -f $SD/hold-stock.sh ] || stop "hold-stock.sh is missing on the card"
sh $SD/hold-stock.sh || exit 1

echo "copying $ALL, takes a few minutes"
dd if=$ALL of=$OUT bs=65536 || stop "copying failed"
sync
echo "checking"
set -- $(md5sum $ALL); a=$1
set -- $(md5sum $OUT); b=$1
[ -n "$a" ] && [ "$a" = "$b" ] || stop "the copy differs, run it again"
echo "$b  stock-backup.bin" >$OUT.md5
sync
echo "BACKUP OK  $b"
echo "Now copy stock-backup.bin and stock-backup.bin.md5 to your computer."
