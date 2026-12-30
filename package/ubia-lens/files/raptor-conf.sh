#!/bin/sh
# Settings of the UBIA Zeratul in raptor.conf that have no symbol in
# thingino-raptor-config. Runs at build time: raptor-conf.sh <raptor.conf>
set -e
CONF=$1

# rset <section> <key> <value>: replace the line, commented out or not, or add it
rset() {
	tmp=$CONF.tmp
	awk -v sec="[$1]" -v key="$2" -v val="$3" '
		function put() { if (inside && !done) { print key " = " val; done = 1 } }
		/^(# *)?\[/ { put(); inside = ($1 == sec) }
		inside && !done && $0 ~ "^[# ]*" key " *=" { put(); next }
		{ print }
		END { put(); if (!done) print "\n" sec "\n" key " = " val }
	' "$CONF" >"$tmp"
	cat "$tmp" >"$CONF"
	rm -f "$tmp"
}

# ubia-light reads the filter commands of ric from this pipe; the camera has
# one coil pair for day and one for night, for both lenses at once.
rset ircut ircut_dev /run/ubia-ircut
rset ircut gpio_irled 90
rset ircut gpio_irled2 14
rset ircut ir940 true
rset ircut mode auto

# Memory is short with two lenses.
grep -q '^\[sensor1_stream0\]' "$CONF" && rset sensor1_stream0 jpeg false
exit 0
