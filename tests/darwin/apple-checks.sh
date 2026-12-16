#!/bin/sh
# tests/darwin/apple-checks.sh PKG: the darwin-arm64 stubs read by Apple's own tools, which Nix's
# builds do not have (plan §3.5): codesign --verify --strict, codesign -dvvv, dyld_info, otool and
# nm; and the stubs loaded by a hardened, ad-hoc-signed host with disable-library-validation, the
# form the Qt host will have. PKG is the flake's `lcn-qt-host` package (`nix run .#apple-checks`).
set -eu
pkg=$1
vs=$pkg/bin/lcn-viewstub
t=$pkg/libexec/lcn-tests
tmp=$(mktemp -d)
trap 'chmod -R u+w "$tmp"; rm -rf "$tmp"' EXIT
cd "$tmp"

need() { grep -Eq -- "$1" "$2" || { echo "apple-checks: $2: no \"$1\""; cat "$2"; exit 1; }; }

for m in a__b_ chat_view a_______________________________________________________________; do
  f=lib$m.view.dylib
  "$vs" emit --format 1 --platform darwin-arm64 "$m" -o "$f"
  c=$(printf '%s' "$m" | sed -E 's/_(_|$)/_U\1/g; s/_(_|$)/_U\1/g')
  /usr/bin/codesign --verify --strict --verbose=2 "$f"
  /usr/bin/codesign -dvvv "$f" >"$f.codesign" 2>&1
  need "^Identifier=logos.view.$m\$" "$f.codesign"
  need "CodeDirectory v=20400 .*flags=0x2\(adhoc\)" "$f.codesign"
  need "Hash type=sha256" "$f.codesign"
  /usr/bin/otool -l "$f" >"$f.otool"
  need "name @rpath/lib$m.view.dylib" "$f.otool"
  need "name @rpath/liblcn_qml_adapter.dylib" "$f.otool"
  need "LC_BUILD_VERSION" "$f.otool"
  need "sectname __got" "$f.otool"
  if grep -q LC_RPATH "$f.otool"; then echo "apple-checks: $f has an LC_RPATH"; exit 1; fi
  /usr/bin/nm -m "$f" >"$f.nm"
  for s in name init destroy; do need "external _logos_${c}_MODULE_$s" "$f.nm"; done
  need "undefined.*external _lcn_qml_adapter_init" "$f.nm"
  need "undefined.*external _lcn_qml_adapter_destroy" "$f.nm"
  if [ -x /usr/bin/dyld_info ]; then
    /usr/bin/dyld_info -exports -fixups "$f" >"$f.dyld_info"
    need "_logos_${c}_MODULE_init" "$f.dyld_info"
    need "bind .*_lcn_qml_adapter_init" "$f.dyld_info"
  else
    echo "apple-checks: no /usr/bin/dyld_info here; that part not run"
  fi
  echo "ok $f"
done

# The hardened host: the test host re-signed ad hoc with the hardened runtime and
# disable-library-validation, then the loader cases.
cp "$t/stubhost" stubhost-hardened
chmod u+w stubhost-hardened
cat >ent.plist <<'PLIST'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict><key>com.apple.security.cs.disable-library-validation</key><true/></dict></plist>
PLIST
/usr/bin/codesign -f -s - -o runtime --entitlements ent.plist stubhost-hardened
/usr/bin/codesign -dvvv stubhost-hardened >host.codesign 2>&1
need "flags=0x10002\(adhoc,runtime\)" host.codesign
mkdir adapter stubs
cp "$t/adapter/liblcn_qml_adapter.dylib" adapter/
args=""
for m in $(seq -f 'view_%02g' 1 50); do
  "$vs" emit --format 1 --platform darwin-arm64 "$m" -o "$PWD/stubs/lib$m.view.dylib"
  args="$args $m $PWD/stubs/lib$m.view.dylib"
done
./stubhost-hardened noadapter "$PWD/stubs/libview_01.view.dylib"
# shellcheck disable=SC2086
./stubhost-hardened load "$PWD/adapter/liblcn_qml_adapter.dylib" $args
echo "apple-checks: all held"
