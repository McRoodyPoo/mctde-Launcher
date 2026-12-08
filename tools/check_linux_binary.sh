#!/usr/bin/env bash
# Refuses Linux launcher binaries that won't start on the oldest distros README-LINUX.md promises.
#
#   tools/check_linux_binary.sh bin/mctde-launcher bin/mctde-launcher-cli
#
# A binary needs the newest glibc / libstdc++ / Qt symbol versions of the machine that built it, so
# one built on a rolling distro dies elsewhere with "symbol lookup error" or "version not found".
# Release binaries come from tools/build_linux_release.sh (Ubuntu 22.04); this checks the result.
set -euo pipefail

MAX_GLIBC=2.34      # README-LINUX.md: "glibc 2.34+"
MAX_GLIBCXX=3.4.30  # GCC 12's libstdc++ (Ubuntu 22.04, Debian 12)
MAX_QT=6.2          # Ubuntu 22.04's Qt

[[ $# -gt 0 ]] || { echo "usage: $0 <binary>..." >&2; exit 2; }
bad=0
# newest <version table> <regex>: the highest dotted version matching the regex, or nothing.
newest() { grep -oE "$2" <<<"$1" | grep -oE '[0-9]+(\.[0-9]+)*$' | sort -uV | tail -1 || true; }
for f in "$@"; do
    [[ -f $f ]] || { echo "$f: not found" >&2; exit 1; }
    versions=$(readelf -W -V "$f")
    line="$f:"
    # Qt's tag is "Qt_6.<minor>"; plain "Qt_6" is on every Qt symbol and says nothing.
    for spec in 'glibc|GLIBC_[0-9.]+|'$MAX_GLIBC 'libstdc++|GLIBCXX_[0-9.]+|'$MAX_GLIBCXX 'Qt|Qt_[0-9]+\.[0-9]+|'$MAX_QT; do
        IFS='|' read -r name regex max <<<"$spec"
        need=$(newest "$versions" "\b$regex")
        if [[ -z $need ]]; then
            # Without the tag, the Qt minor a windowed binary was built against can't be checked.
            if [[ $name == Qt ]] && grep -q 'libQt6Core' <<<"$(readelf -W -d "$f")"; then
                echo "$f links Qt but has no Qt version tag (built with QT_NO_VERSION_TAGGING?)." >&2
                bad=1
            fi
            continue
        fi
        line+=" $name $need"
        if [[ $(printf '%s\n' "$need" "$max" | sort -V | tail -1) != "$max" ]]; then
            echo "$f needs $name $need; the oldest supported distros only have $max." >&2
            bad=1
        fi
    done
    echo "$line"
done
if [[ $bad != 0 ]]; then
    echo "Build release binaries with tools/build_linux_release.sh, not on this machine's own Qt." >&2
    exit 1
fi
