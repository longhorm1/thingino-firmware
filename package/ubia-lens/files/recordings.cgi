#!/bin/sh
# shellcheck disable=SC1091
. /var/www/x/auth.sh
require_auth
# Watching must not cost what is being recorded.
exec nice -n 10 /usr/sbin/ubia-recordings
