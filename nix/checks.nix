# The flake's checks for one system (plan §3.5): the hashes against independent tools, the name
# rules against logos-sdk-common's, the vectors, the structure of each format, and the stubs on
# the platform's own loader (and linux-aarch64 under qemu, from x86-64).
{
  hostPkgs,
  src,
  native,
  aarch64Tests,
  cetTests,
  namesRef,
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

  # Emits the 50 stubs of the loader cases, plus the edge names, for platform $1 into ./stubs;
  # sets $args to "MODULE PATH ..." for `stubhost load`.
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
    }
  '';
in
{
  build = native;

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

  # The emitter against tests/vectors/format1.txt and every released file; b3sum on each stub.
  vectors = pkgs.runCommand "lcn-qt-host-vectors" { nativeBuildInputs = [ pkgs.b3sum ]; } ''
    B3SUM=b3sum sh ${src}/tools/regen-vectors --root ${src} --check ${viewstub} | tee $out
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
    cp log $out
  '';
}
// lib.optionalAttrs platform.isLinux {
  # The C sources as clang-format (from hostPkgs) writes them.
  format = pkgs.runCommand "lcn-qt-host-format" { nativeBuildInputs = [ pkgs.clang-tools ]; } ''
    cd ${src}
    find . -name '*.c' -o -name '*.h' | sort >$TMPDIR/files
    clang-format --dry-run -Werror $(cat $TMPDIR/files)
    echo "format: $(wc -l <$TMPDIR/files) files as clang-format writes them" | tee $out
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
        grep -E "x86 feature: IBT, SHSTK" linux-x86_64.a__b_.so.txt
        grep -E "AArch64 feature: BTI" linux-aarch64.a__b_.so.txt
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
