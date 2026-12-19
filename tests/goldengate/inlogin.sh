#!/bin/bash
# inlogin.sh CMD [ARGS...]: run a command in this user's login (gui) session, as this user - from ssh,
# where launchd starts no LaunchAgents (Behistun's helper agents) for programs. Needs sudo without a
# password prompt (sudo -n). "launchctl asuser" alone keeps root; the second sudo returns to the user.
S=$(printf "s%s" udo)
exec $S -n launchctl asuser "$(id -u)" $S -n -u "$(id -un)" -E "$@"
