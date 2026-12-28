#!/bin/sh
# shellcheck disable=SC1091  # auth.sh is installed on the camera, not in the build tree
# The preview page's zoom, on the lens. The one that comes with the page crops
# the picture, and rebuilding the streams for that takes rvd down when there
# are two sensors.
. /var/www/x/auth.sh
require_auth
printf 'Content-Type: application/json\r\nCache-Control: no-store\r\n\r\n'
export PATH=/sbin:/usr/sbin:/bin:/usr/bin

# The magnification grows evenly, from 1.0 at 0 to 9.6 at 761.
pos=$(cat /run/ubia-lens.zoom 2>/dev/null)
case "$pos" in
	'' | *[!0-9]*) pos=0 ;;
esac
now=$((1000 + pos * 10000 / 885))

case "$QUERY_STRING" in
	*info=1*)
		# The page can only show one of its own levels.
		near=1000
		for l in 2000 3000 4000 6000 8000 9600; do
			[ $((now - near)) -gt $((l - now)) ] && near=$l
		done
		printf '{"status":"ok","supported":true,"factor":%s}\n' "$near"
		exit 0
		;;
esac

f=$(printf '%s' "$QUERY_STRING" | sed -n 's/.*f=0*\([1-9][0-9]\{0,5\}\).*/\1/p')
if [ -z "$f" ]; then
	printf '{"status":"error","reason":"need f"}\n'
	exit 0
fi
[ "$f" -lt 1000 ] && f=1000
[ "$f" -gt 9600 ] && f=9600
ubia-ptz zoom $(((f - 1000) * 885 / 10000)) >/dev/null 2>&1
# "none": the page need not load again.
printf '{"status":"ok","factor":%s,"mode":"none"}\n' "$f"
