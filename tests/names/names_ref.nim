## names_ref FILE: logos-sdk-common's answers for each candidate of `vs-names list`, in the format
## of `vs-names check` (tests/names/names_dump.c). Built from the common input's own sources.

import std/[os, strutils]
import logos_sdk_common/iface/names

proc main() =
  for line in lines(paramStr(1)):
    let name = parseHexStr(line[1 .. ^1])
    let a = checkModuleName(name)
    let b = checkModuleName(name, system = true)
    stdout.write line & " " & (if a.isOk: "ok" else: "err") & " " &
      (if b.isOk: "ok" else: "err") & " " & (if b.isOk: projectModule(name) else: "-") & "\n"

main()
