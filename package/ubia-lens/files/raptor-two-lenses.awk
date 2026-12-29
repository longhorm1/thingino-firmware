/^case "\$1" in/ && !d {
  d=1
  print "# With two lenses the ISP driver survives only one start of rvd per boot (the"
  print "# second one oopses in csi_video_s_stream), so a restart has to be a reboot."
  print "# A crash reboots at most 3 times a day, and never within 5 minutes of boot."
  print "ubia_reboot() {"
  print "\tgrep -q '^\\[sensor1\\]' \"$CONF\" || return 0"
  print "\tif [ -n \"$S31RAPTOR_WATCH\" ]; then"
  print "\t\tread -r up _ </proc/uptime"
  print "\t\tday=$(date +%F)"
  print "\t\tlast= n=0"
  print "\t\t[ -f /etc/ubia-video-reboots ] && read -r last n </etc/ubia-video-reboots"
  print "\t\t[ \"$last\" = \"$day\" ] || n=0"
  print "\t\tif [ \"${up%.*}\" -lt 300 ] || [ \"$n\" -ge 3 ]; then"
  print "\t\t\tlogger -t raptor \"two lenses: video is down, not rebooting again\""
  print "\t\t\texit 1"
  print "\t\tfi"
  print "\t\techo \"$day $((n + 1))\" >/etc/ubia-video-reboots"
  print "\tfi"
  print "\tlogger -t raptor \"two lenses: rebooting the camera to restart the video\""
  print "\tsetsid sh -c 'sleep 1; killall rmr; sleep 2; sync; reboot; sleep 45; sync; reboot -f' </dev/null >/dev/null 2>&1 3>&- 4>&- 5>&- 6>&- 7>&- 8>&- 9>&- &"
  print "\texit 0"
  print "}"
  print ""
}
{ print }
/^\trestart\)/ { print "\t\tubia_reboot" }
