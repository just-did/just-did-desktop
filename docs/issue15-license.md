# Windows release source and library replacement (Issue #15)
## Release contents and the source channel
Every official release must have the portable ZIP, its SHA-256, a separate
corresponding-source ZIP and its SHA-256, on the SAME publisher-controlled
GitHub Release. Keep these assets available together; an external upstream
URL alone is not a substitute. Do not delete the matching source asset while
the binary is offered. Verify exact source and binary hashes before publishing.
A draft release is created only after both assets pass CI; a missing source
asset is a release failure. The application code remains Apache-2.0.

## Corresponding Qt sources
Qt 6.8.3 prebuilt Windows x64 MSVC SDK is inspected through the SDK's own
SPDX files. The deployed Qt libraries and runtime QML/plugin files must map to
that installation, not an arbitrary DLL on PATH. Official Qt sources must
match the exact SDK build commit, not merely the release version:
* qtbase c07c2d5a527a644d36e7853d55132ae38921682f (official 6.8.3
  archive has this .tag).
* qtdeclarative 2ec235a2235a119887683e55787b93f99dc5f12f (SDK SPDX).
  The official 6.8.3 release archive .tag is
  cd56f4a2653c4aa84067378da61d39f12c5a4a16, DIFFERENT from the SDK.
  Therefore the source asset uses the Qt official mirror archive of
  2ec235a2235a119887683e55787b93f99dc5f12f (verified GitHub commit
  metadata and archive root/hash; the tracked .tag file inside that commit
  still reports cd56f4a). The exact source commit,
  source archive hash, original SDK SBOM and SDK build configuration
  are included, not inferred from a version number. Test-only git submodule
  content is not part of the deployed Qt runtime build.
* qtsvg c75099a75e81df35e7347a65e301bbf1011831a5 (official archive .tag).

The SDK SPDX records include other build-only packages (e.g. Qt tools).
The separate package manifest records actual package contents and identifies
a deployed DLL's SPDX file entry; upstream module SPDX is kept intact for
transitive third-party attribution. The packaged original license texts and
attribution files come from the pinned source archives, including bundled
third-party code in SQLite, PCRE2, FreeType, HarfBuzz, image codecs, etc.
The archives are pinned and verified during packaging; no third-party
component's license is replaced by the JustDid license.

## Replace Qt libraries / build modified Qt
The application is linked dynamically to Qt. There is no JustDid signature
check or licensing lock on replacement Qt libraries. The package uses
qt.conf and does not allow windeployqt to patch Qt binaries. To use a modified
compatible Qt:
1. Close JustDid completely. Work on a copy of the portable directory, leaving
   personal data and the original installation untouched.
2. Unpack the corresponding sources and read the SDK build configuration in
   licenses/qt-sdk-build.json and the original Qt SPDX files. Build the
   matching modules with MSVC x64, using a supported version of MSVC, CMake,
   Python and the Qt configure/build instructions:
   https://doc.qt.io/qt-6.8/windows-building.html
   The exact SDK configurations are recorded; a bit-for-bit reproduction is
   not guaranteed across toolchain versions.
3. Use the resulting matching Qt libraries together with their Qt plugins and
   QML modules. Run the resulting kit's windeployqt on a copy of JustDid.exe
   with its QML source directory and install the compatible plugins/QML assets
   in the same relative package layout. Preserve qt.conf.
4. Start from the modified copy and verify functionality. Debugging or reverse
   engineering necessary to modify the LGPL-covered library is not prohibited
   by JustDid. The manifest is a distribution integrity check, not a runtime
   restriction. Qt license rights are independently governed by LGPL-3.0.

## Mesa and Microsoft
The current Windows Qt SDK opengl32sw.dll has SHA256
b04de4541863bc7d8879040a78889c4849c1b1da2784c4630f734c146c2998ce
and embedded Mesa 11.2.2/LLVM 3.6.2 identification. The official Qt prebuilt
archive opengl32sw-64-mesa_11_2_2-signed_sha256.7z (SHA256
c61f801c1760aa24b02c7a8354323cddf368b86f8f5c34b50b3b224f7d728afd)
is extracted during each package audit with CMake/libarchive; its DLL must
match the installed SDK and deployed DLL byte-for-byte. Qt's v6.8.3
coin/provisioning/common/windows/mesa_llvmpipe.ps1 pins the official archive
SHA1 58f948746696b17a594b2f542e87b0e831b28dc3. The exact Qt 6.8.3 qtdoc source
(doc/src/legal/licenses.qdoc, qt-attribution-llvmpipe) explicitly identifies
this Windows binary and reproduces Brian Paul, Khronos and yohhoy notices
(MIT/Boost). These original license texts are extracted and hash-verified.
Mesa 11.2.2 and LLVM 3.6.2 original upstream source archives and notices,
including LLVM NCSA, additional third-party terms and original per-file
copyright/permission comments, are included as a conservative superset.
The published original upstream archives are **not** represented as the exact
2016 patched build sources of Qt's binary; that recipe/configuration remains
unavailable. For this independently distributed permissively licensed binary,
redistribution obligations identified by the official Qt attribution and
upstream license texts are notice/attribution preservation (including NCSA
binary-distribution conditions), not LGPL-style corresponding-source delivery.
This distinction does not change LGPL obligations for Qt modules themselves.
The package must fail closed if the known official archive, provisioning pin,
DLL, original attribution or upstream reference hashes/notice files differ.
The gate records the unavailable exact patched recipe explicitly; it is not a
legal certification or claim of reproducible software-GL compilation.
The binary is retained for compatibility with older graphics hardware.
https://doc.qt.io/qt-6.8/qt-attribution-llvmpipe.html
https://doc.qt.io/qt-6.8/windows-graphics.html
https://github.com/qt/qt5/blob/v6.8.3/coin/provisioning/common/windows/mesa_llvmpipe.ps1
https://wiki.qt.io/MesaLlvmpipe
https://download.qt.io/development_releases/prebuilt/llvmpipe/windows/

A local test package generated with -LocalAuditOnly remains explicitly marked
UNVERIFIED_LOCAL_TEST; the regular release verifier rejects local-audit/dirty
checkouts even if all component/notice checks pass.

The 64-bit release MSVC DLLs are obtained only from the licensed compiler
installation's VC/Redist/MSVC/<version>/x64/Microsoft.VC143.CRT, and
D3DCompiler from Windows Kits/10/Redist/D3D/x64, never System32 or an
unrelated installed application. Package script verifies Authenticode and
exact copied file SHA-256. Publisher must hold applicable Visual Studio
and Windows SDK redistribution rights; this is not a legal certification.
Consult the original terms linked in THIRD-PARTY-NOTICES.md.

## Verification
scripts/package.ps1 invokes scripts/release_audit.py. It verifies pinned
source archive hashes and SDK source commits, copies license notices,
classifies actual files, and recursively parses both normal and delayed
PE imports of each bundled x64 EXE and DLL; unresolved non-Windows dependencies
and Qt6HttpServer/Qt6WebSockets references or files are rejected. It emits
package-manifest.json and an independent source asset. The manifest also
records static library source provenance. Verify a package and its source
asset independently with:
    python licenses/verify-package.py verify --stage <unpacked-package> --source-zip <matching-source.zip>
The local-audit verifier requires an explicit --local-audit switch.
