param(
    [Parameter(Mandatory)][string]$RetailRom,
    [string]$SourceRoot
)

$ErrorActionPreference = 'Stop'
if ([string]::IsNullOrWhiteSpace($SourceRoot)) {
    $SourceRoot = Join-Path $PSScriptRoot '../upstream-ultrastarfox2'
}
$source = (Resolve-Path -LiteralPath $SourceRoot).Path
$scratch = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../build/validation/active'))
$dosbox = Join-Path $source 'dosbox-x.exe'
if (-not (Test-Path -LiteralPath $dosbox -PathType Leaf)) { throw 'UltraStarFox2 DOSBox toolchain is missing' }
$scratchBytes = (Get-ChildItem (Split-Path $scratch) -Recurse -File -ErrorAction SilentlyContinue | Measure-Object Length -Sum).Sum
if ($scratchBytes -gt 1GB -or (Get-PSDrive C).Free -lt 20GB) { throw 'Storage budget is unavailable for the SF2 source build' }
& python (Join-Path $PSScriptRoot 'prepare_starfox2_source.py') $RetailRom --source $source
if ($LASTEXITCODE) { throw 'SF2 source asset preparation failed' }
[IO.Directory]::CreateDirectory($scratch) | Out-Null
$config = Join-Path $scratch 'sf2-dosbox.conf'
$configuration = @"
[sdl]
fullscreen=false
output=surface
[cpu]
cycles=max
[autoexec]
mount c "$source"
mount v "$scratch"
c:
set path=Z:\;C:\BIN
set starfoxuser=dylan
cd SF2
make > v:\SF2BUILD.LOG
if errorlevel 1 goto failed
echo ok > v:\SF2BUILD.OK
:failed
exit
"@
[IO.File]::WriteAllText($config, $configuration, [Text.Encoding]::ASCII)
$receipt = Join-Path $scratch 'SF2BUILD.OK'
if (Test-Path -LiteralPath $receipt) { Remove-Item -LiteralPath $receipt }
$process = Start-Process -FilePath $dosbox -ArgumentList @('-fastlaunch', '-conf', ('"' + $config + '"')) -WorkingDirectory $source -WindowStyle Hidden -PassThru
$process.WaitForExit()
if ($process.ExitCode -ne 0 -or -not (Test-Path -LiteralPath $receipt)) {
    throw "SF2 source build failed. See $scratch/SF2BUILD.LOG"
}
foreach ($name in @('SF2.SFC', 'SYMBOLS.TXT')) {
    if (-not (Test-Path -LiteralPath (Join-Path $source $name))) { throw "SF2 source build did not produce $name" }
}
Write-Output 'SF2 source build completed'
