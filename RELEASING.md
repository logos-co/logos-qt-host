# Releasing

**Versions.**
- The version lives in `VERSION`, which both CMake and `flake.nix` read.
- The first release is **v0.1.0**.
- Tags are `vX.Y.Z` and signed. A tag is made only with the owner's yes.

**Each release names the core revision it was built with.**
1. Run `nix run .#release-info` in the checkout. It prints `flake.lock`'s `logos-core-nim` revision, or `none`
   while core is not an input.
2. Put that line in the tag message and in the release's CHANGELOG entry: `Built with logos-core-nim <revision>`.
   Copy the value from the command's output; never type it.

**The stub vectors.**
1. Before tagging, run `nix run .#regen-vectors -- --release`.
2. It adds the lines of `tests/vectors/format1.txt` for the released platforms (darwin-arm64, linux-x86_64,
   linux-aarch64; windows-x86_64 waits for Smart App Control, G1141) to `tests/vectors/released/format1.txt`, a
   file that is only ever added to. It refuses if a released line is no longer produced.
3. Commit the result before the tag. A check (`checks.<system>.vectors`) holds every later emitter to every
   released line. Another stub layout is format 2 (docs/STUB-FORMAT.md §6), never a change to format 1.

**What the package holds.** `nix build .#lcn-qt-host` (the default) has the libraries, the headers, the
command and the licences, BLAKE3's included, in `share/doc`. The test programs are `.#lcn-qt-host-tests`:
never ship them, since their test adapter has the real adapter's name. A product that ships stubs or the
trusted-native list follows docs/STUB-FORMAT.md §6.1.

**Before a release:**
- `nix flake check` on Linux x86-64 and the Mac.
- The Windows bundle (`nix build .#w1-windows`) on a Windows 11 machine:
  `powershell -ExecutionPolicy Bypass -File run-w1.ps1`.
- `nix run .#apple-checks` on the Mac.
- CI green, once the repository is pushed.

## Where the repository's name appears

The name is provisional (the owner's Q-D). A rename changes only these:
- `flake.nix`: `description`;
- `CMakeLists.txt`: `project(logos-qt-host …)`;
- `README.md`: the title;
- `RELEASING.md`: this list;
- `.github/workflows/ci.yml`: the workflow's name;
- consumers' flake inputs (the port's, Basecamp's).

Libraries, headers and commands are named `lcn_*` and do not change.
