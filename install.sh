#!/bin/bash
# Checks what 32Silicon needs, builds it from this folder and installs the app.
set -euo pipefail

usage() {
    cat <<'TEXT'
Usage: ./install.sh [options]

Checks what the build needs, builds 32Silicon.app and copies it to your Applications folder.

  --check        only say what is missing, change nothing
  --build-only   build the app and leave it in build/32Silicon.app
  --to FOLDER    install into FOLDER instead of /Applications
  --help         show this text
TEXT
}

check_only=0 build_only=0 folder=
while [ $# -gt 0 ]; do
    case $1 in
        --check) check_only=1 ;;
        --build-only) build_only=1 ;;
        --to) [ $# -gt 1 ] || { usage >&2; exit 2; }; folder=$2; shift ;;
        -h|--help) usage; exit 0 ;;
        *) usage >&2; exit 2 ;;
    esac
    shift
done

if [ -t 1 ]; then bold=$'\033[1m' green=$'\033[32m' red=$'\033[31m' plain=$'\033[0m'; else bold= green= red= plain=; fi
step() { printf '\n%s%s%s\n' "$bold" "$1" "$plain"; }
good() { printf '  %sok%s       %s\n' "$green" "$plain" "$1"; }
bad()  { printf '  %smissing%s  %s\n' "$red" "$plain" "$1"; missing=1; }
stop() { printf '\n%s%s%s\n' "$red" "$1" "$plain" >&2; exit 1; }

PATH=/usr/bin:/bin:/usr/sbin:/sbin:$PATH
cd "$(dirname "${BASH_SOURCE[0]}")"
[ -f tools/build_app.py ] || stop "Run install.sh from the 32Silicon folder it came in."
missing=0

step "Checking this Mac"
[ "$(uname -s)" = Darwin ] || stop "32Silicon only runs on macOS."
version=$(sw_vers -productVersion)
major=${version%%.*}
[ "$(sysctl -n hw.optional.arm64 2>/dev/null || echo 0)" = 1 ] && chip="Apple silicon" || chip="Intel"
if [ "$major" -ge 14 ]; then good "macOS $version, $chip"; else bad "macOS 14 or later to build (this Mac has $version)"; fi

need_mb=1000
free_mb=$(df -m . | awk 'NR==2 {print $4}')
if [ -d build/arm64/shader ]; then need_mb=300; fi
if [ "$free_mb" -ge "$need_mb" ]; then good "$((free_mb / 1024)) GB free"; else bad "$need_mb MB of free space (there are $free_mb MB)"; fi

have_tools() { xcode-select -p >/dev/null 2>&1 && xcrun --find clang >/dev/null 2>&1; }
if have_tools; then
    good "Xcode Command Line Tools"
elif [ "$check_only" = 1 ]; then
    bad "Xcode Command Line Tools (install.sh can install them)"
else
    printf '  %smissing%s  Xcode Command Line Tools\n' "$red" "$plain"
    echo "           macOS now asks to install them. Choose Install; this window waits."
    xcode-select --install >/dev/null 2>&1 || true
    waited=0
    until have_tools; do
        sleep 10
        waited=$((waited + 10))
        [ "$waited" -lt 5400 ] || stop "The Command Line Tools are still missing. Install them, then run install.sh again."
    done
    good "Xcode Command Line Tools"
fi

if have_tools; then
    if ! said=$(xcrun clang --version 2>&1); then
        case $said in
            *license*) bad "agreement to Xcode's licence: run  sudo xcodebuild -license accept" ;;
            *) bad "a working clang: $said" ;;
        esac
    fi
    sdk=$(xcrun --sdk macosx --show-sdk-version 2>/dev/null || echo 0)
    if [ "${sdk%%.*}" -ge 14 ]; then good "macOS $sdk SDK"; else bad "macOS 14 SDK or later (found $sdk): update the Command Line Tools in Software Update"; fi
    sdk_path=$(xcrun --sdk macosx --show-sdk-path 2>/dev/null || true)
    if ! printf '#include <algorithm>\n' | xcrun clang++ -isysroot "$sdk_path" -stdlib++-isystem "$sdk_path/usr/include/c++/v1" \
        -x c++ -fsyntax-only - >/dev/null 2>&1; then
        bad "C++ headers: the developer tools in $(xcode-select -p) are incomplete. Delete them and run install.sh again to get new ones"
    fi
    for tool in swiftc git lipo codesign; do xcrun --find "$tool" >/dev/null 2>&1 || bad "$tool"; done
    if python3 -c 'import sys; sys.exit(sys.version_info < (3, 9))' >/dev/null 2>&1; then
        good "Python $(python3 -c 'import platform; print(platform.python_version())')"
    else
        bad "Python 3.9 or later"
    fi
fi

fetched=1
for project in libstdcxx libunwind llvm llvm-22 libffi glslang SPIRV-Cross FFmpeg; do [ -d "vendor/$project/.git" ] || fetched=0; done
for project in Python Python-2.7 OpenSSL-0.9.7 OpenSSL-0.9.8; do [ -d "vendor/$project" ] || fetched=0; done
if [ "$fetched" = 1 ]; then
    good "sources of the libraries it uses"
elif curl -fsI --max-time 20 https://github.com >/dev/null 2>&1 && curl -fsI --max-time 20 https://www.python.org >/dev/null 2>&1; then
    good "connection to GitHub and python.org"
else
    bad "a connection to github.com and www.python.org, to download the libraries it uses"
fi

[ "$missing" = 0 ] || stop "Something is missing, see above. Nothing was changed."
if [ "$check_only" = 1 ]; then printf '\nEverything is there. Run ./install.sh to build.\n'; exit 0; fi

step "Building"
echo "  The first build downloads about 100 MB and takes a few minutes."
mkdir -p build
log=$PWD/build/install.log
started=$SECONDS
python3 tools/build_app.py >"$log" 2>&1 &
build=$!
trap 'kill "$build" 2>/dev/null || true' INT TERM
while kill -0 "$build" 2>/dev/null; do
    [ ! -t 1 ] || printf '\r  %d:%02d' $(((SECONDS - started) / 60)) $(((SECONDS - started) % 60))
    sleep 1
done
[ ! -t 1 ] || printf '\r'
if ! wait "$build"; then
    tail -n 25 "$log" >&2
    stop "The build failed. The full log is $log"
fi
good "build/32Silicon.app, in $(((SECONDS - started) / 60)) min $(((SECONDS - started) % 60)) s"
if [ "$build_only" = 1 ]; then exit 0; fi

step "Installing"
if [ -z "$folder" ]; then
    folder=/Applications
    [ -w "$folder" ] || folder=$HOME/Applications
fi
mkdir -p "$folder"
app=$folder/32Silicon.app
if [ -e "$app" ]; then
    id=$(/usr/libexec/PlistBuddy -c 'Print :CFBundleIdentifier' "$app/Contents/Info.plist" 2>/dev/null || true)
    [ "$id" = local.32silicon.app ] || stop "$app is something else. Move it away, or use --to FOLDER."
    if pgrep -f "$app/Contents/MacOS/32Silicon" >/dev/null; then stop "32Silicon is open. Quit it and run install.sh again."; fi
fi
rm -rf "$app.new"
ditto build/32Silicon.app "$app.new"
rm -rf "$app"
mv "$app.new" "$app"
good "$app"
printf '\nOpen 32Silicon and drop a 32-bit app on it, or choose Steam Games.\n'
