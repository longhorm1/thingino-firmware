#!/bin/sh
# shellcheck disable=SC1091
. /var/www/x/auth.sh
require_auth
exec /usr/sbin/ubia-recordings
