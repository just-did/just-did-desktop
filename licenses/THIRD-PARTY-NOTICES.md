# JustDid third-party notices (Windows)
The application code is Apache-2.0. The licenses of bundled components are separate.
This list is not a substitute for the exact package inventory (package-manifest.json)
or the original license files and Qt module SBOMs included in licenses/.

* Qt 6.8.3 QtBase, QtDeclarative and QtSvg: selected shared libraries and QML
  modules under LGPL-3.0; original Qt license texts, attribution records, source
  notices and SDK SPDX documents are supplied. No independent Qt HTTP Server
  or Qt WebSockets module in the package. Qt Network TLS uses the Windows
  Schannel backend, not a bundled OpenSSL DLL.
* Mesa llvmpipe 11.2.2 (Qt's opengl32sw.dll) and LLVM 3.6.2:
  Qt 6.8.3's exact Windows-binary attribution (Brian Paul and Khronos MIT,
  yohhoy Boost 1.0), LLVM 3.6.2 NCSA and additional upstream license/copyright
  notices are supplied verbatim, with upstream reference source archives in
  the source asset. Official archive/provisioning/DLL hashes are required.
  The original 2016 Qt-patched build recipe is unavailable; original Mesa and
  LLVM sources are not asserted as its complete patched sources. These
  permissive redistribution terms require appropriate attribution/notice
  preservation rather than LGPL-style exact corresponding sources. See
  licenses/mesa-llvm-notices/evidence.json for verified provenance and limits.
* yaml-cpp: MIT; minizip-ng: Zlib; zlib: Zlib; qrcodegen (Project Nayuki):
  MIT; llhttp 9.5.0: MIT. See copied license files and static-dependency
  provenance in package-manifest.json.
* CppJieba v5.6.7 and its exact limonp gitlink v1.0.2: MIT. Offline search
  uses only reviewed C++ headers, the main UTF-8 dictionary and HMM model.
  Both original licenses, upstream URLs, precise commit IDs and raw file/
  archive SHA-256 values are provided. The release gate verifies the
  vendored bytes against the pinned upstream archives, and the corresponding
  source asset includes the exact used subset (no unrelated test texts).
  The dictionary/model are shipped in the MIT-licensed upstream distribution;
  earlier independent training-data provenance has not been established.
  See licenses/cppjieba-UPSTREAM.json and package-manifest.json.
* MSVC Runtime and D3DCompiler are Microsoft proprietary redistributables,
  not open-source Qt libraries. They are copied unchanged from the licensed
  Visual Studio x64 release CRT redist and Windows SDK x64 D3D Redist.
  Package metadata identifies actual file versions, hashes and signer.
  Redistribution is conditional on the applicable Microsoft license terms;
  signatures and SDK provenance alone do not establish publisher eligibility.
  See:
  https://learn.microsoft.com/en-us/visualstudio/releases/2022/redistribution
  https://learn.microsoft.com/en-us/cpp/windows/redistributing-visual-cpp-files?view=msvc-170
  https://visualstudio.microsoft.com/license-terms/
  https://learn.microsoft.com/en-us/windows/win32/directx-sdk--august-2009-
