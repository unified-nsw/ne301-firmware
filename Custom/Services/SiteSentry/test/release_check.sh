#!/bin/bash
# SiteSentry fork (us-v4.3.1-20): every version string in a release agrees.
#
# 9019 reported health.fw_version "us-v4.3.1-18": its App.bin held "us-v4.3.1-18" and
# "us-v4.3.1-19" and six copies of "4.3.1.9018", because objects that include ss_version.h and
# version.h were not rebuilt (an analysis compile had overwritten the build's dependency files).
# Releases are now built from clean (make clean, then make pkg VERSION_BUILD=...) and this check
# must pass before a package is handed over.
#
# usage: release_check.sh <build number> <ne301_App.bin> [<ne301_App_signed_..._pkg.bin> ...]
# Checks:
#  1. Custom/Services/SiteSentry/ss_version.h is us-v4.3.1-<n> and the build number is 9000 + n
#  2. the App binary holds exactly one SiteSentry release name, and it is ss_version.h's
#  3. the App binary holds exactly one app version (4.3.1.<build>), and it is this build's
#  4. each package's file name carries 4.3.1.<build> (the web package keeps its own number)
set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../../.." && pwd)
build=${1:?build number}
app=${2:?App binary}
shift 2
fails=0
ok()  { echo "  ok    $*"; }
bad() { echo "  FAIL  $*"; fails=$((fails + 1)); }

ver=$(sed -n 's/^#define SITESENTRY_FW_VERSION "\(.*\)"/\1/p' "$root/Custom/Services/SiteSentry/ss_version.h")
n=${ver##*-}
base=${ver#us-v}; base=${base%-*}
echo "== Release version check: $ver, build $build =="
if [[ "$ver" =~ ^us-v[0-9]+\.[0-9]+\.[0-9]+-[0-9]+$ ]]; then ok "ss_version.h says $ver"; else bad "ss_version.h: '$ver' is not us-v<version>-<n>"; fi
if [ "$build" = "$((9000 + n))" ]; then ok "build $build is 9000 + $n"; else bad "build $build is not 9000 + $n (ss_version.h $ver)"; fi

if [ ! -f "$app" ]; then
    bad "no App binary $app"
else
    names=$(LC_ALL=C grep -aoE 'us-v[0-9]+\.[0-9]+\.[0-9]+-[0-9]+' "$app" | sort -u | tr '\n' ' ')
    if [ "$names" = "$ver " ]; then ok "the App binary names only $ver"; else bad "the App binary names: ${names:-nothing} (want $ver only)"; fi
    vers=$(LC_ALL=C grep -aoE "${base//./\\.}\.[0-9]{4}" "$app" | sort -u | tr '\n' ' ')
    if [ "$vers" = "$base.$build " ]; then ok "the App binary's app version is $base.$build only"; else bad "the App binary's app versions: ${vers:-none} (want $base.$build only)"; fi
fi
for p in "$@"; do
    f=$(basename "$p")
    case "$f" in
        *Web*) ok "$f: web package, its own number" ;;
        *"v$base.$build"_pkg.bin) [ -f "$p" ] && ok "$f carries $base.$build" || bad "no package $p" ;;
        *) bad "$f does not carry $base.$build" ;;
    esac
done
if [ $fails -ne 0 ]; then echo "$fails release checks failed"; exit 1; fi
echo "All release version checks passed"
