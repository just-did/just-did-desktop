# Windows portable package. Keep ASCII-only for Windows PowerShell 5.1.
# powershell -ExecutionPolicy Bypass -File scripts/package.ps1 [-Version 1.1.1] [-RunTests]
param(
    [string]$Version,
    [switch]$RunTests,
    [string]$BuildDir = (Join-Path $PSScriptRoot '..\build\portable'),
    [string]$DistDir = (Join-Path $PSScriptRoot '..\dist'),
    [string]$QtRoot,
    [string]$SourceCache = (Join-Path $PSScriptRoot '..\build\i15-license-cache'),
    [switch]$LocalAuditOnly,
    [switch]$UseExistingBuild
)

$ErrorActionPreference = 'Stop'
if ($UseExistingBuild -and -not $LocalAuditOnly) { throw 'Existing-build packaging is only allowed for explicitly local audit packages.' }
$repo = Split-Path -Parent $PSScriptRoot
$BuildDir = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($BuildDir)
$DistDir = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($DistDir)
$qmlSource = Join-Path $repo 'src\ui\qml'

# -Version is a local file name override. Never rewrite app.rc or the source tree.
if (-not $PSBoundParameters.ContainsKey('Version')) {
    $cmakeLists = Get-Content -LiteralPath (Join-Path $repo 'CMakeLists.txt') -Raw
    if ($cmakeLists -notmatch '(?im)^\s*project\s*\(\s*JustDid\s+VERSION\s+([0-9]+\.[0-9]+\.[0-9]+)(?=\s|\))') {
        throw 'Cannot determine the JustDid project version.'
    }
    $Version = $Matches[1]
}
if ($Version -notmatch '\A[A-Za-z0-9][A-Za-z0-9.+_-]{0,79}\z' -or $Version.Contains('..') -or $Version.EndsWith('.')) {
    throw 'Invalid package version. Use a file name component such as 1.1.1.'
}
$packageName = "JustDid_v$Version"
$suffix = if ($LocalAuditOnly) { '_UNVERIFIED_LOCAL_TEST' } else { '' }
$zip = Join-Path $DistDir ($packageName + $suffix + '_portable.zip')
$sourceName = $packageName + $suffix + '_corresponding-source.zip'
$sourceZip = Join-Path $DistDir $sourceName
if ((Test-Path -LiteralPath $zip) -or (Test-Path -LiteralPath $sourceZip)) {
    throw 'Output exists; use a new DistDir or explicit local package Version. Existing release assets were not overwritten.'
}
$SourceCache = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($SourceCache)
[void][IO.Directory]::CreateDirectory($SourceCache)
$python = (Get-Command python.exe -CommandType Application -ErrorAction Stop | Select-Object -First 1).Source

function Assert-File([string]$Path) {
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf) -or (Get-Item -LiteralPath $Path).Length -eq 0) {
        throw "Required file missing or empty: $Path"
    }
}

function Find-QtDeploymentTool {
    if ($QtRoot) { return (Join-Path $QtRoot 'bin\windeployqt.exe') }
    if ($env:JUSTDID_WINDEPLOYQT) { return $env:JUSTDID_WINDEPLOYQT }
    foreach ($kit in @($env:QT_ROOT_DIR, $env:Qt6_ROOT)) {
        if ($kit) { return (Join-Path $kit 'bin\windeployqt.exe') }
    }
    # Prefer official kits over unrelated copies on PATH (e.g. Anaconda).
    foreach ($base in @('C:\Qt', 'D:\Qt', 'C:\Qt6', 'D:\Qt6')) {
        if (-not (Test-Path -LiteralPath $base)) { continue }
        $kits = Get-ChildItem -LiteralPath $base -Directory |
            Where-Object { $_.Name -match '^6\.\d+(\.\d+)?$' } |
            Sort-Object { [version]$_.Name } -Descending
        foreach ($kit in $kits) {
            $tool = Join-Path $kit.FullName 'msvc2022_64\bin\windeployqt.exe'
            if (Test-Path -LiteralPath $tool) { return $tool }
        }
    }
    return (Get-Command windeployqt.exe -CommandType Application -ErrorAction Stop).Source
}

$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
Assert-File $vswhere
$vs = & $vswhere -latest -version '[17.0,18.0)' -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if ($LASTEXITCODE -ne 0 -or -not $vs) { throw 'Visual Studio 2022 with MSVC x64 tools is required.' }
$cmake = $env:JUSTDID_CMAKE
if (-not $cmake) {
    $cmake = Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
    if (-not (Test-Path -LiteralPath $cmake)) {
        $cmake = (Get-Command cmake.exe -CommandType Application -ErrorAction Stop).Source
    }
}
Assert-File $cmake
$deploy = Find-QtDeploymentTool
Assert-File $deploy
$qtBin = Split-Path -Parent (Resolve-Path -LiteralPath $deploy).Path
$QtRoot = Split-Path -Parent $qtBin
Assert-File (Join-Path $QtRoot 'lib\cmake\Qt6\Qt6Config.cmake')
$qtVersion = & (Join-Path $qtBin 'qtpaths.exe') --qt-version
if ($LASTEXITCODE -ne 0 -or $qtVersion.Trim() -ne '6.8.3') { throw 'Release source pin requires Qt 6.8.3.' }

# Use only Microsoft's x64 release Redist directory, never System32 or DebugCRT.
$redist = Get-ChildItem -LiteralPath (Join-Path $vs 'VC\Redist\MSVC') -Directory |
    Where-Object { $_.Name -match '^\d+\.\d+\.\d+(\.\d+)?$' } |
    Sort-Object { [version]$_.Name } -Descending |
    ForEach-Object { Join-Path $_.FullName 'x64\Microsoft.VC143.CRT' } |
    Where-Object { Test-Path -LiteralPath (Join-Path $_ 'msvcp140.dll') } |
    Select-Object -First 1
if (-not $redist) { throw 'Missing VC143 x64 release redistributable files.' }
$d3d = Join-Path (Get-Item Env:'ProgramFiles(x86)').Value 'Windows Kits\10\Redist\D3D\x64\d3dcompiler_47.dll'
Assert-File $d3d
function Assert-MicrosoftRedist([string]$Path) {
    $signature = Get-AuthenticodeSignature -LiteralPath $Path
    if ($signature.Status -ne 'Valid' -or !$signature.SignerCertificate -or
        $signature.SignerCertificate.Subject -notmatch 'O=Microsoft Corporation') {
        throw "Cannot verify Microsoft-signed Redist binary: $Path"
    }
}
Assert-MicrosoftRedist $d3d

$oldPath = $env:PATH
$oldPolicy = $env:CMAKE_POLICY_VERSION_MINIMUM
$work = $null
try {
    $env:PATH = "$qtBin;$oldPath"
    # yaml-cpp 0.8.0 declares CMake 3.4; CMake 4 requires at least 3.5.
    if (-not $oldPolicy) { $env:CMAKE_POLICY_VERSION_MINIMUM = '3.5' }
    $prefix = $QtRoot.Replace('\', '/')
    Write-Host "Configure: $BuildDir (Qt: $prefix)"
    if ($UseExistingBuild) {
        $cachePath = Join-Path $BuildDir 'CMakeCache.txt'
        Assert-File $cachePath
        $configuredHome = Get-Content -LiteralPath $cachePath -Encoding UTF8 | Where-Object { $_ -like 'CMAKE_HOME_DIRECTORY:INTERNAL=*' }
        if ($configuredHome -ne ('CMAKE_HOME_DIRECTORY:INTERNAL=' + $repo.Replace('\', '/'))) { throw 'Existing build does not belong to this repository.' }
        Write-Host 'Local audit: using existing Release executable; no build was run.'
    } else {
    # minizip-ng otherwise follows zlib/master or finds a machine-specific DLL.
    # Pin the upstream v1.4 commit for portable builds.
    $options = @(
        '-G', 'Visual Studio 17 2022', '-A', 'x64',
        "-DCMAKE_PREFIX_PATH=$prefix", "-DQt6_DIR=$prefix/lib/cmake/Qt6",
        '-DBUILD_SHARED_LIBS=OFF', '-DYAML_CPP_BUILD_TOOLS=OFF', '-DYAML_CPP_BUILD_TESTS=OFF',
        '-DMZ_FORCE_FETCH_LIBS=ON', '-DZLIB_TAG=99623ef7097352da7993ba614161fd6a311e046e', '-DZLIB_BUILD_TESTING=OFF'
    )
    $cachePath = Join-Path $BuildDir 'CMakeCache.txt'
    if (Test-Path -LiteralPath $cachePath) {
        # Some VS-bundled CMake versions crash on a second explicit configure.
        # Reuse matching generated projects only; never erase a caller's cache.
        $cache = @{}
        foreach ($line in Get-Content -LiteralPath $cachePath -Encoding UTF8) {
            if ($line -match '^(\w+):\w+=(.*)$') { $cache[$Matches[1]] = $Matches[2] }
        }
        $expected = @{
            CMAKE_HOME_DIRECTORY = $repo.Replace('\', '/')
            CMAKE_CACHEFILE_DIR = $BuildDir.TrimEnd('\').Replace('\', '/')
            CMAKE_GENERATOR = 'Visual Studio 17 2022'
            CMAKE_GENERATOR_PLATFORM = 'x64'
            CMAKE_GENERATOR_INSTANCE = $vs.Replace('\', '/')
        }
        foreach ($option in $options) {
            if ($option -match '^-D(\w+)=(.*)$') { $expected[$Matches[1]] = $Matches[2] }
        }
        foreach ($key in $expected.Keys) {
            if ($cache[$key] -ne $expected[$key]) {
                throw "Incompatible CMake cache ($key). Use a new -BuildDir; existing files were not removed."
            }
        }
        if (-not (Test-Path -LiteralPath (Join-Path $BuildDir 'CMakeFiles\generate.stamp.list') -PathType Leaf)) {
            throw 'Incomplete CMake cache. Use a new -BuildDir.'
        }
        Write-Host 'Reusing matching CMake configuration.'
    } else {
        & $cmake -S $repo -B $BuildDir @options
        if ($LASTEXITCODE -ne 0) { throw "CMake configure failed ($LASTEXITCODE). Retry with a new -BuildDir." }
    }
    $buildArgs = @('--build', $BuildDir, '--config', 'Release', '--parallel', '4')
    # All CTest executables must be built, including future tests.
    if (-not $RunTests) { $buildArgs += @('--target', 'JustDid') }
    & $cmake @buildArgs
    if ($LASTEXITCODE -ne 0) { throw "Release build failed ($LASTEXITCODE). For a stale CMake cache, retry with a new -BuildDir." }
    if ($RunTests) {
        $ctest = Join-Path (Split-Path -Parent $cmake) 'ctest.exe'
        Assert-File $ctest
        & $ctest --test-dir $BuildDir -C Release --output-on-failure --no-tests=error
        if ($LASTEXITCODE -ne 0) { throw "CTest failed ($LASTEXITCODE)." }
    }

    }
    # Start empty. Import only the executable from the build, never a directory
    # that may contain a user's reports, database, config or old deployed DLLs.
    $exe = Join-Path $BuildDir 'src\Release\JustDid.exe'
    if ($UseExistingBuild -and -not (Test-Path -LiteralPath $exe -PathType Leaf)) { $exe = Join-Path $BuildDir 'Release\JustDid.exe' }
    Assert-File $exe
    $parent = [IO.Directory]::CreateDirectory($DistDir).FullName
    $workName = '.portable-' + [guid]::NewGuid().ToString('N')
    $work = (New-Item -Path (Join-Path $parent $workName) -ItemType Directory).FullName
    $stage = [IO.Directory]::CreateDirectory((Join-Path $work $packageName)).FullName
    Copy-Item -LiteralPath $exe -Destination $stage
    Copy-Item -LiteralPath (Join-Path $repo 'LICENSE'), (Join-Path $repo 'README.md') -Destination $stage
    $licenses = [IO.Directory]::CreateDirectory((Join-Path $stage 'licenses')).FullName
    Copy-Item -LiteralPath (Join-Path $repo 'scripts\release_audit.py') -Destination (Join-Path $licenses 'verify-package.py')

    # Copy only the pinned offline dictionary/model required by JustDid.
    # release_audit.py independently compares bytes to reviewed upstream sources.
    $dictionary = [IO.Directory]::CreateDirectory((Join-Path $stage 'search-dictionary')).FullName
    foreach ($name in 'jieba.dict.utf8', 'hmm_model.utf8') {
        $resource = Join-Path $repo ('third_party\cppjieba\dict\' + $name)
        Assert-File $resource
        Copy-Item -LiteralPath $resource -Destination $dictionary
    }

    $qml = Join-Path $stage 'qml'
    $qmlFiles = Get-ChildItem -LiteralPath $qmlSource -Filter '*.qml' -File -Recurse
    foreach ($file in $qmlFiles) {
        $to = Join-Path $qml $file.FullName.Substring($qmlSource.Length + 1)
        [void][IO.Directory]::CreateDirectory((Split-Path -Parent $to))
        Copy-Item -LiteralPath $file.FullName -Destination $to
    }
    $deployArgs = @(
        '--release', '--no-patchqt', '--no-translations', '--no-compiler-runtime', '--no-system-d3d-compiler', '--no-system-dxc-compiler', '--skip-plugin-types', 'qmltooling',
        '--include-plugins', 'qwindows,qsqlite,qschannelbackend', '--exclude-plugins', 'qsqlmimer,qsqlodbc,qsqlpsql',
        '--qmldir', $qmlSource, '--qml-deploy-dir', $qml,
        '--qtpaths', (Join-Path $qtBin 'qtpaths.exe'), (Join-Path $stage 'JustDid.exe')
    )
    & $deploy @deployArgs
    if ($LASTEXITCODE -ne 0) { throw "windeployqt failed ($LASTEXITCODE)." }
    # Never patch the vendor Qt DLLs; qt.conf supplies portable paths instead.
    @('[Paths]', 'Prefix=.', 'Plugins=.', 'QmlImports=qml') |
        Set-Content -LiteralPath (Join-Path $stage 'qt.conf') -Encoding ascii
    $microsoft = @()
    foreach ($file in Get-ChildItem -LiteralPath $redist -Filter '*.dll' -File) {
        Assert-MicrosoftRedist $file.FullName
        Copy-Item -LiteralPath $file.FullName -Destination $stage
        $microsoft += @{ name = $file.Name; version = $file.VersionInfo.FileVersion;
            sha256 = (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash.ToLowerInvariant();
            source = 'VC/Redist/MSVC/' + (Split-Path -Leaf (Split-Path -Parent (Split-Path -Parent $redist))) + '/x64/Microsoft.VC143.CRT';
            publisher = (Get-AuthenticodeSignature -LiteralPath $file.FullName).SignerCertificate.Subject }
    }
    Copy-Item -LiteralPath $d3d -Destination (Join-Path $stage 'd3dcompiler_47.dll') -Force
    $d3dItem = Get-Item -LiteralPath $d3d
    $microsoft += @{ name = $d3dItem.Name; version = $d3dItem.VersionInfo.FileVersion;
        sha256 = (Get-FileHash -LiteralPath $d3d -Algorithm SHA256).Hash.ToLowerInvariant();
        source = 'Windows Kits/10/Redist/D3D/x64'; publisher = (Get-AuthenticodeSignature -LiteralPath $d3d).SignerCertificate.Subject }
    @{ files = $microsoft; terms = 'https://visualstudio.microsoft.com/license-terms/';
       crt = 'https://learn.microsoft.com/en-us/visualstudio/releases/2022/redistribution';
       d3d = 'https://learn.microsoft.com/en-us/windows/win32/directx-sdk--august-2009-' } |
        ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $licenses 'microsoft-redist.json') -Encoding utf8

    $required = @(
        'JustDid.exe', 'Qt6Core.dll', 'Qt6Quick.dll', 'Qt6Qml.dll', 'Qt6Network.dll',
        'Qt6Gui.dll', 'Qt6Sql.dll', 'd3dcompiler_47.dll', 'platforms\qwindows.dll', 'sqldrivers\qsqlite.dll', 'tls\qschannelbackend.dll',
        'search-dictionary\jieba.dict.utf8', 'search-dictionary\hmm_model.utf8',
        'qml\main.qml', 'qml\MainWindow.qml', 'qml\FloatingWindow.qml', 'qml\SearchBox.qml', 'qml\QtQuick\qmldir',
        'qml\QtQuick\qtquick2plugin.dll', 'qml\QtQuick\Controls\qtquickcontrols2plugin.dll',
        'qml\QtQuick\Layouts\qquicklayoutsplugin.dll', 'msvcp140.dll', 'vcruntime140.dll', 'vcruntime140_1.dll'
    )
    foreach ($file in $required) { Assert-File (Join-Path $stage $file) }

    $tmpSourceZip = Join-Path $work $sourceName
    $audit = @((Join-Path $repo 'scripts\release_audit.py'), 'build',
        '--repo', $repo, '--stage', $stage, '--qt', $QtRoot, '--cache', $SourceCache,
        '--build', $BuildDir, '--redist', $redist, '--d3d', $d3d, '--source-zip', $tmpSourceZip, '--cmake', $cmake)
    if ($LocalAuditOnly) { $audit += '--local-audit' }
    & $python @audit
    if ($LASTEXITCODE -ne 0) { throw 'Packaging license/provenance audit failed. No release archive was published.' }
    $verify = @((Join-Path $repo 'scripts\release_audit.py'), 'verify', '--stage', $stage, '--source-zip', $tmpSourceZip)
    if ($LocalAuditOnly) { $verify += '--local-audit' }
    & $python @verify
    if ($LASTEXITCODE -ne 0) { throw 'Package manifest verification failed.' }
    Assert-File $tmpSourceZip

    # Publish only a completed archive. Keep existing extracted copies intact.
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $tmpZip = Join-Path $work 'package.zip'
    [IO.Compression.ZipFile]::CreateFromDirectory($stage, $tmpZip, [IO.Compression.CompressionLevel]::Optimal, $true)
    Assert-File $tmpZip
    # Publish source first, then binary; no overwrite of existing assets.
    [IO.File]::Move($tmpSourceZip, $sourceZip)
    [IO.File]::Move($tmpZip, $zip)
    Write-Host "Done: $zip"
    Write-Host "Corresponding source and notice asset: $sourceZip"
} finally {
    $env:PATH = $oldPath
    $env:CMAKE_POLICY_VERSION_MINIMUM = $oldPolicy
    if ($work -and (Test-Path -LiteralPath $work)) {
        $item = Get-Item -LiteralPath $work -Force
        if ($item.Parent.FullName -ne $parent -or $item.Name -ne $workName -or
            ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
            throw "Unexpected staging path. Cleanup skipped: $work"
        }
        Remove-Item -LiteralPath $item.FullName -Recurse -Force
    }
}
