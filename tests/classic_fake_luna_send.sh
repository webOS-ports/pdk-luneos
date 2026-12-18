#!/bin/sh
# Stands in for /usr/bin/luna-send in tests/test_classic_host.sh: notes how it
# was called and, for a subscription, stays as the phone's does. Nothing but
# the shell itself is run for that, so a memory checker following the host's
# children has only this to follow.
{
    echo "args $*"
    echo "ld ${LD_BIND_NOW:-none}"
} > "$XDG_RUNTIME_DIR/luna-send.$$"
case "$1" in
-i) exec sleep 600 ;;
esac
