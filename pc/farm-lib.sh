# farm-lib.sh - shared by farm-send, farm-status, farm-fetch, farm-crun (sourced, not run).
# Hosts file: $FARM_HOSTS, else farm-hosts.conf next to these scripts. One host per line:
#   NAME  SSH_TARGET  CRUN_PATH  [WRAPPER...]
# WRAPPER (optional, rest of the line) is put in front of the quoted crun command on the host,
# e.g.  su builder -s /bin/sh -c   (run crun as the user that owns the runs).
# ssh program: $FARM_SSH (default ssh). Every call uses BatchMode, so a missing key fails fast.
FARM_DIR=$(cd "$(dirname "$0")" && pwd)
FARM_HOSTS=${FARM_HOSTS:-$FARM_DIR/farm-hosts.conf}
FARM_SSH=${FARM_SSH:-ssh}

die() { echo "$*" >&2; exit 2; }
[ -r "$FARM_HOSTS" ] || die "no hosts file: $FARM_HOSTS (copy farm-hosts.conf.example and edit it)"

# q STRING: STRING quoted for a POSIX shell
q() { printf "'%s'" "$(printf '%s' "$1" | sed "s/'/'\\''/g")"; }

# hostNames: every host name in the hosts file
hostNames() { sed -e 's/#.*//' "$FARM_HOSTS" | awk 'NF >= 3 { print $1 }'; }

# hostLoad NAME: sets H_TARGET H_CRUN H_WRAP, or fails
hostLoad() {
    line=$(sed -e 's/#.*//' "$FARM_HOSTS" | awk -v n="$1" 'NF >= 3 && $1 == n { print; exit }')
    [ -n "$line" ] || { echo "unknown host '$1' (hosts: $(hostNames | tr '\n' ' '))" >&2; return 1; }
    set -- $line
    H_TARGET=$2; H_CRUN=$3; shift 3; H_WRAP=$*
}

# remote NAME CRUN_ARGS_STRING: run "crun ARGS" on the host (stdin is passed through)
remote() {
    hostLoad "$1" || return 2
    rc="$H_CRUN $2"
    [ -n "$H_WRAP" ] && rc="$H_WRAP $(q "$rc")"
    "$FARM_SSH" -o BatchMode=yes -o ConnectTimeout=10 "$H_TARGET" "$rc"
}

# qargs ARGS...: every argument quoted, space separated
qargs() { s=; for a in "$@"; do s="$s $(q "$a")"; done; printf '%s' "$s"; }
