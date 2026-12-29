# S59motor: skip the homing run when ubia-head knows where the head stands.
/^stop\(\) \{/ { s = 1 }
/^\tstart_daemon / {
  print "\tcommand -v ubia-head >/dev/null && ubia-head restore \"$steps_pan\" \"$steps_tilt\" && homing=false"
}
s && /^\tif ! stop_daemon/ {
  print "\tcommand -v ubia-head >/dev/null && ubia-head save"
  s = 0
}
{ print }
