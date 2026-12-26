# Test the deployed isolated preview, not a user's JustDid executable or data.
# Windows PowerShell 5.1: keep this file ASCII.
param([Parameter(Mandatory=$true)][string]$PreviewExe)
$ErrorActionPreference='Stop'
$exe=(Resolve-Path -LiteralPath $PreviewExe).Path
if ([IO.Path]::GetFileName($exe) -ne 'JustDidAccessPreview.exe') { throw 'Expected JustDidAccessPreview.exe' }
$runtime=Split-Path -Parent $exe
foreach ($required in @('qml\main.qml','qml\AccessSettings.qml','Qt6Core.dll','platforms\qoffscreen.dll','sqldrivers\qsqlite.dll','search-dictionary\jieba.dict.utf8','search-dictionary\hmm_model.utf8')) {
    if (!(Test-Path -LiteralPath (Join-Path $runtime $required) -PathType Leaf)) { throw "Incomplete deployed preview: $required" }
}
$run=(New-Item -ItemType Directory -Path (Join-Path (Split-Path -Parent $runtime) ('ui-smoke-'+[guid]::NewGuid().ToString('N').Substring(0,8)))).FullName
Copy-Item -LiteralPath $exe -Destination $run
Copy-Item -LiteralPath (Join-Path $runtime 'search-dictionary') -Destination $run -Recurse
$qml=(New-Item -ItemType Directory -Path (Join-Path $run 'qml')).FullName
$deployedQml=Join-Path $runtime 'qml'
Get-ChildItem -LiteralPath $deployedQml -Filter '*.qml' -File | Copy-Item -Destination $qml
if (Test-Path -LiteralPath (Join-Path $deployedQml 'components')) {
    Copy-Item -LiteralPath (Join-Path $deployedQml 'components') -Destination $qml -Recurse
}
Write-Output "Isolated results: $run"
$old=@{}
foreach ($name in @('PATH','QT_PLUGIN_PATH','QML_IMPORT_PATH','QT_QPA_PLATFORM','QT_QUICK_BACKEND')) { $old[$name]=[Environment]::GetEnvironmentVariable($name,'Process') }
try {
    # No installed Qt kit on PATH. Qt dependencies come from the actual preview package.
    $env:PATH="$runtime;$env:SystemRoot\System32;$env:SystemRoot"
    $env:QT_PLUGIN_PATH=$runtime; $env:QML_IMPORT_PATH=$deployedQml
    $env:QT_QPA_PLATFORM='offscreen'; $env:QT_QUICK_BACKEND='software'
    foreach ($phase in @('first','restart')) {
        $p=Start-Process -WindowStyle Hidden -PassThru -FilePath (Join-Path $run 'JustDidAccessPreview.exe') -ArgumentList "--ui-$phase" -WorkingDirectory $run
        if (!$p.WaitForExit(110000)) { $p.Kill(); throw "Isolated smoke test timed out: $phase" }
        $report=Join-Path $run "acceptance-profile/ui-$phase.txt"
        if (Test-Path -LiteralPath $report) { Get-Content -LiteralPath $report }
        if ($p.ExitCode -ne 0) { throw "Isolated smoke test failed: $phase (exit $($p.ExitCode))" }
        $debug=Join-Path $run 'qt_debug.log'
        Copy-Item -LiteralPath $debug -Destination (Join-Path $run "qt-$phase.log")
        if (Select-String -LiteralPath $debug -Pattern 'TypeError:|ReferenceError:|Cannot assign|Unable to assign|is not a function|Binding loop|is not defined|failed to load component|Cannot call method' -Quiet) { throw "QML error during $phase; inspect $debug" }
    }
} finally {
    foreach ($name in $old.Keys) { [Environment]::SetEnvironmentVariable($name,$old[$name],'Process') }
}
