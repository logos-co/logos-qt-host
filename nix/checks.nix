# The flake's checks for one system (plan §3.5): the hashes against independent tools, the name
# rules against logos-sdk-common's, the vectors, the structure of each format, and the stubs on
# the platform's own loader (and linux-aarch64 under qemu, from x86-64).
{
  hostPkgs,
  src,
  native,
  release,
  aarch64Tests,
  cetTests,
  sanTests,
  fuzzList,
  tidy,
  namesRef,
  windowsBundle,
}:
let
  inherit (hostPkgs) lib;
  pkgs = hostPkgs;
  platform = pkgs.stdenv.hostPlatform;
  tests = "${native}/libexec/lcn-tests";
  viewstub = "${native}/bin/lcn-viewstub";
  stubPlatform =
    if platform.isDarwin then
      "darwin-arm64"
    else if platform.isx86_64 then
      "linux-x86_64"
    else
      "linux-aarch64";
  ext = if platform.isDarwin then "dylib" else "so";

  # Emits the 50 stubs of the loader cases, plus the edge names, for platform $1 into ./stubs, and a
  # second copy of view_01 in ./again (the same module from two files); sets $args to
  # "MODULE PATH ..." for `stubhost load`.
  emitStubs = ''
    emit_stubs() {
      mkdir -p stubs
      args=""
      for m in $(seq -f 'view_%02g' 1 50) a__b_ a_______________________________________________________________ \
        abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyzabcdefghijkl; do
        f=$PWD/stubs/lib$m.view.$2
        ${viewstub} emit --format 1 --platform "$1" "$m" -o "$f"
        args="$args $m $f"
      done
      mkdir -p again
      cp stubs/libview_01.view.$2 again/
      args="$args view_01 $PWD/again/libview_01.view.$2"
    }
  '';
in
{
  build = native;

  # The default package: libraries, headers, the command and the licences; no test program, so
  # nothing in it is named like the real adapter.
  package = pkgs.runCommand "lcn-qt-host-package" { } ''
    for f in lib/liblcn_viewstub.a lib/liblcn_stubcheck.a bin/lcn-viewstub include/lcn/viewstub.h \
      include/lcn/stubcheck.h include/lcn/qml_adapter.h; do
      [ -e ${release}/$f ] || { echo "missing $f"; exit 1; }
    done
    ls ${release}/share/doc/*/LICENSE-MIT ${release}/share/doc/*/BLAKE3-LICENSE_A2 ${release}/share/doc/*/THIRD-PARTY.md
    if [ -e ${release}/libexec ] || find ${release} -name '*lcn_qml_adapter*.so' -o -name '*lcn_qml_adapter*.dylib' | grep -q .; then
      echo "the package holds test programs"; exit 1
    fi
    echo "package: libraries, headers, command and licences; no test program" | tee $out
  '';

  # The emitter's own SHA-256 and BLAKE3 against coreutils' sha256sum and b3sum.
  hashes =
    pkgs.runCommand "lcn-qt-host-hashes"
      {
        nativeBuildInputs = [
          pkgs.b3sum
          pkgs.coreutils
        ];
      }
      ''
        mkdir t
        for n in 0 1 3 55 56 63 64 65 119 120 127 128 1023 1024 1025 2047 2048 2049 4095 4096 4097 \
          16384 65535 65536 65537 200000; do
          { seq 1 1000000 || true; } | head -c $n >t/seq$n
          { yes 'logos view stub' || true; } | head -c $n >t/yes$n
        done
        for p in darwin-arm64 linux-x86_64 linux-aarch64 windows-x86_64; do
          ${viewstub} emit --format 1 --platform $p a__b_ -o t/stub-$p
        done
        k=0
        for f in t/*; do
          s=$(${tests}/vs-hash sha256 $f)
          [ "$s" = "$(sha256sum $f | cut -d' ' -f1)" ] || { echo "SHA-256 differs on $f"; exit 1; }
          b=$(${tests}/vs-hash blake3 $f)
          [ "$b" = "$(b3sum --no-names $f)" ] || { echo "BLAKE3 differs on $f"; exit 1; }
          k=$((k + 1))
        done
        echo "hashes: $k files, SHA-256 and BLAKE3 agree with sha256sum and b3sum" | tee $out
      '';

  # RUNTIME l.284-285, INTERFACE l.252 and l.666-670: the emitter's copy against common's, on
  # every string of 1 to 6 characters over {a, 0, _, A} and the edges.
  names = pkgs.runCommand "lcn-qt-host-names" { } ''
    ${tests}/vs-names list >list
    n=$(wc -l <list)
    [ "$n" -ge 5460 ] || { echo "only $n candidates"; exit 1; }
    ${tests}/vs-names check list >c.txt
    ${namesRef}/bin/names_ref list >nim.txt
    diff -u nim.txt c.txt
    ok=$(grep -c ' ok ok ' c.txt || true)
    sys=$(grep -c ' err ok ' c.txt || true)
    echo "names: $n candidates agree with logos-sdk-common ($ok valid, $sys valid only as system names)" | tee $out
  '';

  # [SPEC CONFIG §6 l.203-206, G1182, Q2-R1] Verify the embedded `qt_view.config` 32-byte
  # `schema_root` and `schema_subtree_root` in `host/src/QtViewConfigRoots.hpp` match
  # `logos-sdk-common`'s recomputation from `schema/qt_view_config.cddl` (never hand-typed).
  qt-host-config-roots = pkgs.runCommand "lcn-qt-host-config-roots" { } ''
    ${namesRef}/bin/config_roots_ref ${src}/schema/qt_view_config.cddl qt_view.config >want.txt
    wantModel=$(sed -n 's/^commitment_model=//p' want.txt)
    wantProfile=$(sed -n 's/^hash_profile=//p' want.txt)
    wantSuite=$(sed -n 's/^hash_suite=//p' want.txt)
    wantSchema=$(sed -n 's/^schema_root=//p' want.txt)
    wantSubtree=$(sed -n 's/^schema_subtree_root=//p' want.txt)
    wantRcSchema=$(sed -n 's/^rc_schema_root=//p' want.txt)
    [ -n "$wantModel" ] || { echo "missing commitment_model"; exit 1; }
    [ -n "$wantProfile" ] || { echo "missing hash_profile"; exit 1; }
    [ -n "$wantSuite" ] || { echo "missing hash_suite"; exit 1; }
    [ ''${#wantSchema} -eq 64 ] || { echo "bad schema_root hex: $wantSchema"; exit 1; }
    [ ''${#wantSubtree} -eq 64 ] || { echo "bad schema_subtree_root hex: $wantSubtree"; exit 1; }
    [ ''${#wantRcSchema} -eq 64 ] || { echo "bad rc_schema_root hex: $wantRcSchema"; exit 1; }
    hdr=${src}/host/src/QtViewConfigRoots.hpp
    grep -Fq "\"$wantModel\"" "$hdr" || { echo "commitment_model mismatch in QtViewConfigRoots.hpp (want $wantModel)"; exit 1; }
    grep -Fq "\"$wantProfile\"" "$hdr" || { echo "hash_profile mismatch in QtViewConfigRoots.hpp (want $wantProfile)"; exit 1; }
    grep -Fq "\"$wantSuite\"" "$hdr" || { echo "hash_suite mismatch in QtViewConfigRoots.hpp (want $wantSuite)"; exit 1; }
    grep -Fq "\"$wantSchema\"" "$hdr" || { echo "schema_root mismatch in QtViewConfigRoots.hpp (want $wantSchema)"; exit 1; }
    grep -Fq "\"$wantSubtree\"" "$hdr" || { echo "schema_subtree_root mismatch in QtViewConfigRoots.hpp (want $wantSubtree)"; exit 1; }
    grep -Fq "\"$wantRcSchema\"" "$hdr" || { echo "rc_schema_root mismatch in QtViewConfigRoots.hpp (want $wantRcSchema)"; exit 1; }
    # Verify the 32-byte C++ arrays match the hex strings byte-for-byte too.
    gotSchema=$(awk '/kQtViewConfigSchemaRoot =/,/};/' "$hdr" | grep -oE '0x[0-9a-f]{2}' | sed 's/0x//' | tr -d '\n')
    gotSubtree=$(awk '/kQtViewConfigSubtreeRoot =/,/};/' "$hdr" | grep -oE '0x[0-9a-f]{2}' | sed 's/0x//' | tr -d '\n')
    gotRcSchema=$(awk '/kExpectedRuntimeControlSchemaRoot =/,/};/' "$hdr" | grep -oE '0x[0-9a-f]{2}' | sed 's/0x//' | tr -d '\n')
    [ "$gotSchema" = "$wantSchema" ] || { echo "kQtViewConfigSchemaRoot bytes ($gotSchema) != $wantSchema"; exit 1; }
    [ "$gotSubtree" = "$wantSubtree" ] || { echo "kQtViewConfigSubtreeRoot bytes ($gotSubtree) != $wantSubtree"; exit 1; }
    [ "$gotRcSchema" = "$wantRcSchema" ] || { echo "kExpectedRuntimeControlSchemaRoot bytes ($gotRcSchema) != $wantRcSchema"; exit 1; }
    echo "qt-host-config-roots: model=$wantModel profile=$wantProfile suite=$wantSuite schema_root=$wantSchema schema_subtree_root=$wantSubtree rc_schema_root=$wantRcSchema match schema/qt_view_config.cddl and logos.runtime_control" | tee $out
  '';

  # The emitter against tests/vectors/format1.txt and every released file; b3sum on each stub.
  # Then a release in a scratch copy: windows-x86_64 is left out, the file's name gives the format,
  # and a misnamed released file or a changed released line is refused.
  vectors = pkgs.runCommand "lcn-qt-host-vectors" { nativeBuildInputs = [ pkgs.b3sum ]; } ''
    B3SUM=b3sum sh ${src}/tools/regen-vectors --root ${src} --check ${viewstub} | tee $out
    rv() { sh ${src}/tools/regen-vectors --root $r "$@" ${viewstub}; }
    r=$TMPDIR/rel
    mkdir -p $r/tests
    cp -r ${src}/tests/vectors $r/tests/
    chmod -R u+w $r
    rel=$r/tests/vectors/released/format1.txt
    rm -rf $r/tests/vectors/released
    rv --release >/dev/null
    if grep -q '^windows-x86_64 ' $rel; then echo "--release froze windows-x86_64"; exit 1; fi
    want=$(grep -v '^#' ${src}/tests/vectors/format1.txt | grep -vc '^windows-x86_64 ')
    [ "$(grep -vc '^#' $rel)" = "$want" ] || { echo "--release did not freeze the $want released lines"; exit 1; }
    rv --check >$TMPDIR/o
    grep -qx 'released: format1.txt holds' $TMPDIR/o
    for bad in v1.txt 1.txt format.txt; do
      cp $rel $r/tests/vectors/released/$bad
      if rv --check >/dev/null 2>$TMPDIR/e; then echo "a released file named $bad passed"; exit 1; fi
      grep -q 'named format<N>.txt' $TMPDIR/e
      rm $r/tests/vectors/released/$bad
    done
    sed -i '2s/ [0-9a-f]*$/ 0000000000000000000000000000000000000000000000000000000000000000/' $rel
    if rv --check >/dev/null 2>$TMPDIR/e; then echo "a changed released line passed"; exit 1; fi
    grep -q '^regen-vectors: released format 1 .* changed$' $TMPDIR/e
    echo "released: $want lines frozen without windows-x86_64; held under the format of the file's name; a misnamed file and a changed line refused" | tee -a $out
  '';

  # The check [G1152]: the units (test build); the list's names against common's, through the
  # emitter's rules (column 3 of vs-names, itself held to common by `names`); the check on real
  # files; and the shipped library, which has no path loader.
  stubcheck = pkgs.runCommandCC "lcn-qt-host-stubcheck" { nativeBuildInputs = [ pkgs.b3sum ]; } ''
    ${tests}/sc-units
    ${tests}/vs-names list >list
    ${tests}/vs-names check list | cut -d' ' -f1,3 >want
    ${tests}/sc-tool names list >got
    diff -u want got
    echo "list names: $(wc -l <list) candidates, the list accepts exactly the valid system names"

    # A stub: yes, with no list; under another name: no; a plain library: no, until listed.
    # refused CMD...: exit 1 exactly, and the answer starts with "no:" (a crash is not a refusal).
    refused() {
      rc=0; o=$("$@") || rc=$?
      [ $rc = 1 ] && [ "''${o#no: }" != "$o" ] || { echo "not refused (exit $rc): $* -> $o"; exit 1; }
      echo "$o"
    }
    ${viewstub} emit --format 1 --platform ${stubPlatform} chat_view -o chat.stub
    ${tests}/sc-tool check chat_view chat.stub | grep -qx 'yes: stub'
    refused ${tests}/sc-tool check chat_vie chat.stub
    p=${tests}/adapter/libplain.${ext}
    refused ${tests}/sc-tool check wallet $p >no.txt
    grep -q "^no: wallet: digest $(b3sum --no-names $p) is not on the trusted-native list (0 entries) and is not a view stub (format 1 for ${stubPlatform} is [0-9a-f]\{64\})$" no.txt
    echo "wallet $(b3sum --no-names $p)" >tn.list
    ${tests}/sc-tool check wallet $p tn.list | grep -qx 'yes: trusted-native'
    refused ${tests}/sc-tool check chat $p tn.list
    for p2 in ${lib.concatStringsSep " " (lib.remove stubPlatform [ "darwin-arm64" "linux-x86_64" "linux-aarch64" "windows-x86_64" ])}; do
      ${viewstub} emit --format 1 --platform $p2 chat_view -o $p2.stub
      refused ${tests}/sc-tool check chat_view $p2.stub
    done
    echo "check: a stub yes, another name or platform no, a listed library yes and unlisted no"

    # The shipped library: no path loader or parser (only the test build has them).
    nm -g ${native}/lib/liblcn_stubcheck.a >syms
    grep -q 'T _*lcn_sc_check' syms
    grep -q 'T _*lcn_tn_distinct_modules' syms
    grep -q 'T _*lcn_em_load_beside_program' syms
    if grep -E 'lcn_(tn|em)_(load_path|parse)' syms; then
      echo "the shipped library has a test entry point"; exit 1
    fi
    echo "shipped library: no path loader" | tee $out
  '';

  # The list beside the program [G1153], with the shipped library: missing, valid, malformed, a
  # folder or a FIFO in its place, a link to the program elsewhere, and arguments and an
  # environment that would point elsewhere.
  beside = pkgs.runCommand "lcn-qt-host-beside" { } ''
    set -u
    b=${tests}/sc-beside
    run() { HOME=$PWD/decoy TRUSTED_NATIVE_LIST=$PWD/decoy/trusted-native.list "$1" --list decoy/trusted-native.list; }
    # loads PROGRAM WANT: the program prints exactly WANT. fails PROGRAM PATTERN: it exits 1 with an
    # error matching PATTERN.
    loads() { o=$(run "$1") || { echo "$1: $o"; exit 1; }; [ "$o" = "$2" ] || { echo "$1: $o, not $2"; exit 1; }; }
    fails() { if o=$(run "$1"); then echo "$1 loaded: $o"; exit 1; fi; echo "$o" | grep -q "$2" || { echo "$1: $o"; exit 1; }; }
    mkdir decoy && printf 'decoy 0000000000000000000000000000000000000000000000000000000000000000\n' >decoy/trusted-native.list
    ${if platform.isDarwin then ''
      d=$PWD/X.app/Contents
      mkdir -p $d/MacOS $d/Resources
      cp $b $d/MacOS/sc-beside
      p=$d/MacOS/sc-beside
      l=$d/Resources/trusted-native.list
      # Inside a bundle, a list beside the program itself is not read.
      printf 'not a list\n' >$d/MacOS/trusted-native.list
      # Outside a bundle, the program's own folder.
      mkdir plain && cp $b plain/sc-beside
      printf 'a 0000000000000000000000000000000000000000000000000000000000000000\n' >plain/trusted-native.list
      loads plain/sc-beside "entries: 1"
    '' else ''
      mkdir bin
      cp $b bin/sc-beside
      p=$PWD/bin/sc-beside
      l=$PWD/bin/trusted-native.list
    ''}
    loads $p "entries: 0"
    printf '# two\nwallet 0000000000000000000000000000000000000000000000000000000000000000\nlogos_x 1111111111111111111111111111111111111111111111111111111111111111\n' >$l
    loads $p "entries: 2"
    # Through a link elsewhere: the program's real location decides.
    mkdir elsewhere && ln -s $p elsewhere/sc-beside
    printf 'not a list\n' >elsewhere/trusted-native.list
    loads elsewhere/sc-beside "entries: 2"
    printf 'wallet 00\n' >$l
    fails $p '^error: .*line 1'
    rm $l && mkdir $l
    fails $p '^error: .*not a regular file'
    rmdir $l && mkfifo $l
    fails $p '^error: .*not a regular file'
    rm $l && head -c 1048577 /dev/zero | tr '\0' '\n' >$l
    fails $p '^error: .*not a regular file of at most'
    # A link in the list's place is followed: the program's folder is the publisher's.
    rm $l && mkdir target && printf 'one 0000000000000000000000000000000000000000000000000000000000000000\n' >target/l
    ln -s $PWD/target/l $l
    loads $p "entries: 1"
    # A link to nothing in its place is a broken install, not a missing list.
    rm $l && ln -s $PWD/target/gone $l
    fails $p '^error: .*a link to nothing'
    # A file the program cannot read.
    rm $l && printf 'one 0000000000000000000000000000000000000000000000000000000000000000\n' >$l && chmod 000 $l
    if [ -r $l ]; then
      echo "unreadable file: not run (the builder reads mode 000 files)"
    else
      fails $p '^error: .*Permission denied'
    fi
    echo "beside: missing, valid, through a link to the program, malformed, a folder, a FIFO, too large, a link in its place, a link to nothing, unreadable: as documented" | tee $out
  '';

  # The stubs on this platform's own loader: 50 and the edge names loaded at once, a stub refused
  # with no adapter in the process, and the ordinary library.
  loader = pkgs.runCommand "lcn-qt-host-loader-${stubPlatform}" { } ''
    ${emitStubs}
    emit_stubs ${stubPlatform} ${ext}
    mkdir adapter
    cp ${tests}/adapter/liblcn_qml_adapter.${ext} adapter/
    ${tests}/stubhost noadapter $PWD/stubs/libview_01.view.${ext}
    ${tests}/stubhost load $PWD/adapter/liblcn_qml_adapter.${ext} $args | tee log
    ${tests}/stubhost plain ${tests}/adapter/libplain.${ext}
    ${lib.optionalString (platform.isLinux && platform.isAarch64) ''
      # BTI on a native kernel: enforced where the CPU has it; 77 where it does not.
      rc=0; ${tests}/stubhost bti $PWD/adapter/liblcn_qml_adapter.so view_01 $PWD/stubs/libview_01.view.so | tee -a log || rc=$?
      [ $rc = 0 ] || [ $rc = 77 ] || exit 1
    ''}
    cp log $out
  '';
}
// lib.optionalAttrs (tidy != null) { inherit tidy; }
// lib.optionalAttrs (sanTests != null) {
  # ASan and UBSan (plan §5): the units ran in the build; here the name tests, the check on real
  # files, malformed lists, and the loader with 53 stubs, all under the sanitizers.
  sanitizers = pkgs.runCommand "lcn-qt-host-sanitizers" { } ''
    t=${sanTests}/libexec/lcn-tests
    export ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1
    $t/vs-units
    $t/sc-units
    $t/vs-names list >list
    $t/vs-names check list >/dev/null
    $t/sc-tool names list >/dev/null
    ${viewstub} emit --format 1 --platform linux-x86_64 chat_view -o chat.stub
    $t/sc-tool check chat_view chat.stub
    # Malformed and valid lists through the file loader: an answer ("entries:" or "error:") and no
    # sanitizer report, whatever the exit code (UBSan's is 1 too).
    for l in "" "x" "wallet 00\n" "w\0x\n" "# c\n\nwallet 0000000000000000000000000000000000000000000000000000000000000000\n"; do
      printf "$l" >l
      $t/sc-tool parse l >o 2>e || true
      grep -Eq '^(entries|error): ' o || { echo "no answer for list '$l'"; cat o e; exit 1; }
      if grep -Eq 'runtime error|AddressSanitizer|LeakSanitizer' e; then cat e; exit 1; fi
    done
    ${emitStubs}
    emit_stubs linux-x86_64 so
    mkdir adapter
    cp $t/adapter/liblcn_qml_adapter.so adapter/
    $t/stubhost noadapter $PWD/stubs/libview_01.view.so
    $t/stubhost load $PWD/adapter/liblcn_qml_adapter.so $args | tail -1
    echo "sanitizers: ASan and UBSan quiet on the units, names, check, lists and loader" | tee $out
  '';
}
// lib.optionalAttrs (fuzzList != null) {
  # libFuzzer on the list's parser and the check (plan §5), 60 seconds from a small corpus.
  fuzz = pkgs.runCommand "lcn-qt-host-fuzz" { } ''
    mkdir corpus
    printf 'wallet 00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff\n' >corpus/one
    printf '# c\n\nlogos_x ffeeddccbbaa99887766554433221100ffeeddccbbaa99887766554433221100\na__b_ 00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff\n' >corpus/two
    printf 'chat_view' >corpus/name
    ${fuzzList}/bin/fuzz-list -seed=1 -max_total_time=60 -max_len=4096 -print_final_stats=1 corpus 2>&1 | tail -15 >log
    grep -q 'stat::number_of_executed_units' log
    cat log
    echo "fuzz: 60 s, no crash, leak or sanitizer report" | tee -a log
    cp log $out
  '';
}
// lib.optionalAttrs platform.isLinux {
  # The C sources as clang-format (from hostPkgs) writes them.
  # And the guard's C++ (guard/include, guard/src) as guard/.clang-format has it.
  format = pkgs.runCommand "lcn-qt-host-format" { nativeBuildInputs = [ pkgs.clang-tools ]; } ''
    cd ${src}
    { find . -path ./guard -prune -o -path ./host/src -prune -o -path ./embed -prune -o -path ./view-kit -prune -o -path ./view-kit-qml -prune -o \( -name '*.c' -o -name '*.h' \) -print
      find guard/include guard/src host/src embed/include embed/src view-kit/include view-kit/src view-kit/cli view-kit-qml/include view-kit-qml/src \( -name '*.cpp' -o -name '*.hpp' -o -name '*.h' \) -print; } | sort >$TMPDIR/files
    find include/lcn/qt include/logos/qt/view -name '*.hpp' -print | sort >$TMPDIR/cpp_headers
    clang-format --dry-run -Werror $(cat $TMPDIR/files)
    clang-format --style=file:guard/.clang-format --dry-run -Werror $(cat $TMPDIR/cpp_headers)
    total=$(( $(wc -l <$TMPDIR/files) + $(wc -l <$TMPDIR/cpp_headers) ))
    echo "format: $total files as clang-format writes them" | tee $out
  '';

  # Both ELF formats read by independent tools (binutils, elfutils).
  elf-structure =
    pkgs.runCommand "lcn-qt-host-elf-structure"
      {
        nativeBuildInputs = [
          pkgs.binutils-unwrapped
          pkgs.elfutils
        ];
      }
      ''
        for p in linux-x86_64 linux-aarch64; do
          for m in a__b_ chat_view; do
            f=$p.$m.so
            ${viewstub} emit --format 1 --platform $p $m -o $f
            eu-elflint --gnu-ld $f
            readelf -W -h -l -S -d -r --dyn-syms -n $f >$f.txt
            nm -D $f >>$f.txt
            printf 'x%s\n' "$(printf %s $m | od -An -tx1 | tr -d ' \n')" >name.txt
            c=$(${tests}/vs-names check name.txt | cut -d' ' -f4)
            for want in "GNU_RELRO" "GNU_STACK .* RW " "GNU_PROPERTY" "(SONAME).*lib$m.view.so" \
              "(NEEDED).*liblcn_qml_adapter.so" "(FLAGS).*BIND_NOW" "(FLAGS_1).*NOW" \
              "T logos_''${c}_MODULE_init" "T logos_''${c}_MODULE_destroy" "T logos_''${c}_MODULE_name" \
              "U lcn_qml_adapter_init" "U lcn_qml_adapter_destroy"; do
              grep -Eq -- "$want" $f.txt || { echo "$f: no \"$want\""; cat $f.txt; exit 1; }
            done
            if grep -q 'RUNPATH\|RPATH\|TEXTREL' $f.txt; then echo "$f: a run path or text relocation"; exit 1; fi
            if grep -Eq 'GNU_STACK .* RWE ' $f.txt; then echo "$f: executable stack"; exit 1; fi
          done
        done
        # RELRO ends on a page boundary: 0x1000 on x86-64, 0x10000 on aarch64 (G1147, G1148).
        for p in linux-x86_64:4096 linux-aarch64:65536; do
          f=''${p%%:*}.a__b_.so.txt
          end=$(awk '$1 == "GNU_RELRO" { printf "%d", strtonum($3) + strtonum($6) }' $f)
          [ -n "$end" ] && [ $((end % ''${p##*:})) = 0 ] || { echo "$f: RELRO ends at $end"; exit 1; }
          echo "''${p%%:*}: RELRO ends at $(printf 0x%x $end)"
        done
        grep -E "x86 feature: IBT, SHSTK" linux-x86_64.a__b_.so.txt
        grep -E "AArch64 feature: BTI, GCS" linux-aarch64.a__b_.so.txt
        grep -E "LOAD .* 0x10000$" linux-aarch64.a__b_.so.txt
        grep -E "LOAD .* 0x1000$" linux-x86_64.a__b_.so.txt
        cat *.txt >$out
      '';

  # The PE stub read by LLVM's reader (plan §3.2, G1149).
  pe-structure = pkgs.runCommand "lcn-qt-host-pe-structure" { nativeBuildInputs = [ pkgs.llvm ]; } ''
    for m in a__b_ chat_view; do
      f=lib$m.view.dll
      ${viewstub} emit --format 1 --platform windows-x86_64 $m -o $f
      llvm-readobj --file-headers --sections --coff-exports --coff-imports --coff-debug-directory \
        --coff-basereloc $f >$f.txt
      for want in "IMAGE_FILE_DLL" "IMAGE_FILE_EXECUTABLE_IMAGE" "IMAGE_FILE_LARGE_ADDRESS_AWARE" \
        "IMAGE_DLL_CHARACTERISTICS_DYNAMIC_BASE" "IMAGE_DLL_CHARACTERISTICS_HIGH_ENTROPY_VA" \
        "IMAGE_DLL_CHARACTERISTICS_NX_COMPAT" "Name: lcn_qml_adapter.dll" "Symbol: lcn_qml_adapter_init" \
        "Symbol: lcn_qml_adapter_destroy" "MODULE_init" "MODULE_destroy" "MODULE_name" \
        "Type: ExtendedDLLCharacteristics"; do
        grep -q -- "$want" $f.txt || { echo "$f: no \"$want\""; cat $f.txt; exit 1; }
      done
      if grep -q "IMAGE_FILE_RELOCS_STRIPPED" $f.txt; then echo "$f: RELOCS_STRIPPED is set"; exit 1; fi
      if grep -q "AddressOfEntryPoint: 0x[1-9]" $f.txt; then echo "$f: an entry point"; exit 1; fi
    done
    cat *.txt >$out
  '';
}
// lib.optionalAttrs (cetTests != null) {
  # x86-64 with a shadow stack (plan §3.3): the host, the adapter and the stubs all marked, glibc
  # asked to turn it on. Where the CPU and kernel have no user shadow stack, recorded as not run.
  loader-shstk = pkgs.runCommand "lcn-qt-host-loader-shstk" { } ''
    ${emitStubs}
    emit_stubs linux-x86_64 so
    t=${cetTests}/libexec/lcn-tests
    mkdir adapter
    cp $t/adapter/liblcn_qml_adapter.so adapter/
    GLIBC_TUNABLES=glibc.cpu.x86_shstk=on:glibc.cpu.x86_ibt=on \
      $t/stubhost load $PWD/adapter/liblcn_qml_adapter.so $args | tee log
    if grep -qw user_shstk /proc/cpuinfo; then
      grep -q 'x86_Thread_features:.*shstk' log || { echo "the shadow stack was not on"; exit 1; }
      echo "shadow stack: on, every call held" | tee -a log
    else
      echo "shadow stack: this CPU or kernel has none; not run" | tee -a log
    fi
    cp log $out
  '';
}
// lib.optionalAttrs (windowsBundle != null && platform.system == "x86_64-linux") {
  # [G1158] W1's programs and libraries import only Windows' own libraries, the UCRT (every one of
  # them), and DLLs of the bundle: never msvcrt.dll, and no compiler runtime W1 would not have.
  # x86-64 Linux only: elsewhere it would build the same cross toolchain again to read the same files.
  w1-imports = pkgs.runCommand "lcn-qt-host-w1-imports" { nativeBuildInputs = [ pkgs.llvm ]; } ''
    b=${windowsBundle}
    windows=" kernel32.dll user32.dll gdi32.dll shell32.dll ole32.dll "
    bundled=" $(find $b -name '*.dll' -printf '%f\n' | tr 'A-Z' 'a-z' | tr '\n' ' ') "
    # Prints the file's imports, or why it is refused (and fails).
    imports_of() {
      local imports d
      imports=$(llvm-readobj --coff-imports $1 | sed -n 's/^  Name: //p' | tr 'A-Z' 'a-z')
      [ -n "$imports" ] || { echo "$1: no imports read"; return 1; }
      echo "$imports" | grep -q '^api-ms-win-crt-runtime-l1-1-0[.]dll$' || { echo "$1: not on the UCRT"; return 1; }
      for d in $imports; do
        case $d in
          msvcrt.dll) echo "$1: imports msvcrt.dll"; return 1 ;;
          api-ms-win-crt-*.dll) ;;
          *) case "$windows$bundled" in
               *" $d "*) ;;
               *) echo "$1: imports $d, which is neither Windows' own nor in the bundle"; return 1 ;;
             esac ;;
        esac
      done
      echo "$(basename $1): $(echo $imports | tr '\n' ' ')"
    }
    n=0
    for f in $(find $b -name '*.exe' -o -name '*.dll' | sort); do
      imports_of $f >>log || { cat log; exit 1; }
      n=$((n + 1))
    done
    [ $n -eq 10 ] || { echo "w1-imports: $n files, expected 10"; exit 1; }
    # The refusals work: a view stub imports only the adapter, nothing of the UCRT; and with no
    # library counted as Windows' own, stubwin.exe's first one is foreign.
    ${viewstub} emit --format 1 --platform windows-x86_64 a__b_ -o stub.dll
    if imports_of stub.dll >refused; then echo "a stub was not refused"; exit 1; fi
    grep -q 'not on the UCRT' refused || { cat refused; exit 1; }
    if windows=" " imports_of $b/bin/stubwin.exe >refused; then echo "a foreign DLL was not refused"; exit 1; fi
    grep -q "imports gdi32.dll, which is neither Windows' own nor in the bundle" refused || { cat refused; exit 1; }
    echo "w1-imports: $n files, on the UCRT, no msvcrt.dll, nothing outside Windows and the bundle; a stub and a foreign DLL refused" | tee -a log
    cp log $out
  '';
}
// lib.optionalAttrs (aarch64Tests != null) {
  # linux-aarch64 under qemu from x86-64: the units, the loader cases, and BTI enforced
  # (`-cpu max`: the stub's code mapped PROT_BTI, a call past `bti c` must trap).
  loader-aarch64-qemu = pkgs.runCommand "lcn-qt-host-loader-aarch64-qemu" { nativeBuildInputs = [ pkgs.qemu-user ]; } ''
    q="qemu-aarch64 -cpu max"
    a=${aarch64Tests}/libexec/lcn-tests
    $q $a/vs-units
    ${emitStubs}
    emit_stubs linux-aarch64 so
    mkdir adapter
    cp $a/adapter/liblcn_qml_adapter.so adapter/
    $q $a/stubhost noadapter $PWD/stubs/libview_01.view.so
    $q $a/stubhost load $PWD/adapter/liblcn_qml_adapter.so $args | tee log
    $q $a/stubhost plain $a/adapter/libplain.so
    $q $a/stubhost bti $PWD/adapter/liblcn_qml_adapter.so view_02 $PWD/stubs/libview_02.view.so | tee -a log
    echo "64 KiB pages: not run (qemu-user gives the guest 4 KiB pages; elf-structure checks p_align 0x10000)" | tee -a log
    cp log $out
  '';
}
