## Computes the exact 32-byte `schema_root` and `schema_subtree_root` for a CDDL configuration
## schema declaration using `logos-sdk-common` (SPEC CONFIG §6 l.203-206, G1182).
## Usage: config_roots_ref <cddl-path> <root-declaration>

import std/[os, strutils]
import logos_sdk_common/commitment
import logos_sdk_common/contracts/rc_types
import logos_sdk_common/hash
import logos_sdk_common/iface/accept

proc hexBytes(xs: openArray[byte]): string =
  result = newStringOfCap(xs.len * 2)
  for b in xs:
    result.add(toHex(int(b), 2).toLowerAscii())

if paramCount() != 2:
  stderr.writeLine("usage: config_roots_ref <cddl-path> <root-declaration>")
  quit(2)

let
  docPath = paramStr(1)
  rootName = paramStr(2)
  doc = readFile(docPath)

let setRes = acceptContractSet(doc)
if setRes.isErr:
  stderr.writeLine("config_roots_ref: acceptContractSet failed: " & setRes.error)
  quit(1)

let m = setRes.get.primary.model
let declOpt = m.find(rootName)
if declOpt.isNone:
  stderr.writeLine("config_roots_ref: declaration not found: " & rootName)
  quit(1)

let
  sRoot = schemaRoot(m)
  subRoot = declarationRoot(m, declOpt.get)

echo "commitment_model=", CommitmentModelId
echo "hash_profile=", HashProfileId
echo "hash_suite=", HashSuiteId
echo "schema_root=", hexBytes(sRoot)
echo "schema_subtree_root=", hexBytes(subRoot)
echo "rc_schema_root=", hexBytes(rcSchema().root)
