#!/usr/bin/env bash
# inf2: the port's command line for launchers and assistants. "./inf2.sh help" lists the commands; AGENTS.md and
# docs/CLI.md explain them. The work is in tools/inf2.py; this finds a Python for it: PORT_PYTHON, the port's own
# (tools-cache/python, made by setup), else the system's python3. On a system with none, "install" and "update" get the
# port's own first (37 MB), as setup does; the other commands say so and stop.
here="$(cd "$(dirname "$(readlink -f "$0")")" && pwd)"
fail() {   # fail <exit code> <error> <message> <help>
    printf '{"schema":1,"type":"result","command":"","ok":false,"exit_code":%s,"error":"%s","message":"%s","help":"%s","data":{}}\n' "$@"
    exit "$1"
}
[ -f "$here/tools/inf2.py" ] || fail 70 port-files-missing "tools/inf2.py is missing from this folder." "Unpack the port's release zip into this folder again."
py="${PORT_PYTHON:-$here/tools-cache/python/bin/python3}"
[ -x "$py" ] || py="$(command -v python3 || true)"
if [ -z "$py" ]; then
    case " $* " in
        *" install "*|*" update "*)
            mkdir -p "$here/tools-cache/dl"
            ( . "$here/tools/libc_headers.sh" && . "$here/tools/buildenv.sh" && be_python "$here/tools-cache" "$here/tools-cache/dl" ) >&2 ||
                fail 90 python-missing "This system has no python3, and the port's own could not be downloaded." "Check the internet connection, or install python3."
            py="$here/tools-cache/python/bin/python3" ;;
        *) fail 90 python-missing "This system has no python3." "Install python3, or run ./inf2.sh install first: it gets the port's own Python." ;;
    esac
fi
export INF2_BASH="$BASH"
exec "$py" -I "$here/tools/inf2.py" "$@"
