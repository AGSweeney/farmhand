# farm-lib.sh - shared by farm-send, farm-status, farm-fetch, farm-crun (sourced, not run).
# Hosts file: $FARM_HOSTS, else farm-hosts.conf next to these scripts. One host per line:
#   NAME  SSH_TARGET  CRUN_PATH  [WRAPPER...]
# WRAPPER (optional, rest of the line) is put in front of the quoted crun command on the host,
# e.g.  su builder -s /bin/sh -c   (run crun as the user that owns the runs).
# A CRUN_PATH ending in .exe is a Windows host (crun.exe; ssh shell cmd.exe or PowerShell): the
# arguments are double-quoted for it instead of POSIX-quoted, and WRAPPER is not supported.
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

# qw STRING: STRING double-quoted for cmd.exe and PowerShell (a Windows host). Refused, as neither
# shell carries them safely inside double quotes: " % $ ` a line break, and a trailing \.
qw() {
    case $1 in
    *[\"%\$\`]*|*'
'*|*\\) echo "argument not allowed for a Windows host: $1" >&2; return 2 ;;
    esac
    printf '"%s"' "$1"
}

# hostLoad NAME: sets H_TARGET H_CRUN H_WRAP H_WIN, or fails
hostLoad() {
    line=$(sed -e 's/#.*//' "$FARM_HOSTS" | awk -v n="$1" 'NF >= 3 && $1 == n { print; exit }')
    [ -n "$line" ] || { echo "unknown host '$1' (hosts: $(hostNames | tr '\n' ' '))" >&2; return 1; }
    set -- $line
    H_TARGET=$2; H_CRUN=$3; shift 3; H_WRAP=$*
    case $(printf '%s' "$H_CRUN" | tr 'A-Z' 'a-z') in *.exe) H_WIN=1 ;; *) H_WIN=0 ;; esac
}

# remote NAME ARGS...: run "crun ARGS..." on the host (stdin is passed through); every argument is
# quoted for the host's shell
remote() {
    hostLoad "$1" || return 2
    shift
    rc=$H_CRUN
    for a in "$@"; do
        if [ "$H_WIN" = 1 ]; then a=$(qw "$a") || return 2; else a=$(q "$a"); fi
        rc="$rc $a"
    done
    [ -n "$H_WRAP" ] && rc="$H_WRAP $(q "$rc")"
    "$FARM_SSH" -o BatchMode=yes -o ConnectTimeout=10 "$H_TARGET" "$rc"
}
