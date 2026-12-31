# Zet de release-bestanden van Slender Online klaar in ..\work\release\<versie> (of -Out).
# Publiceert NIETS (geen tag, geen GitHub-release): dat doet de release-sub-agent.
#   powershell -ExecutionPolicy Bypass -File tools\release.ps1 [-Out <map>] [-SkipBuild]
#
# Assets die de updaters verwachten (zie src/launcher/update.cpp en ..\repack\src\stub.cpp):
#   slender-mod-<ver>.zip            mod-pakket (launcher/slender_launcher.exe, launcher/slender_mod.dll, ...)
#   slender-launcher-<ver>.exe       losse launcher-exe voor in-place self-update (mod-route)
#   slender-repack-stub-<ver>.exe    stub-deel voor de repack self-update (onze eigen code; uit ..\work\repack-build)
#   checksums.txt                    sha256 van elk asset (ook twofly.json en de zip)
#   twofly.json                      manifest van deze versie
param([string]$Out, [switch]$SkipBuild, [string]$SignTool = "C:\DEV\GamesDev\twofly\tools\sign.ps1")
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$work = "$(Split-Path -Parent $root)\work"
$version = (Get-Content "$root\VERSION" -TotalCount 1).Trim()

if (-not $SkipBuild) {
    $bash = "C:\Program Files\Git\bin\bash.exe"
    if (-not (Test-Path $bash)) { $bash = "bash" }
    $env:SLENDER_LLVM = (Resolve-Path "$(Split-Path -Parent $root)\..\_tools\llvm-mingw").Path.Replace("\", "/")
    & $bash -lc "cd '$(($root -replace '\\','/'))' && ./build.sh"
    if ($LASTEXITCODE) { exit $LASTEXITCODE }
}
$build = "$work\build"
if (-not (Test-Path "$build\slender_launcher.exe") -or -not (Test-Path "$build\slender_mod.dll")) {
    throw "build output ontbreekt in $build (draai eerst build.sh)"
}

# Our own programs are signed after the build and before anything is packed or hashed: every byte written to them later
# breaks the signature.
$own = @("$build\slender_launcher.exe", "$build\slender_mod.dll", "$work\repack-build\slender_stub.exe") | Where-Object { Test-Path $_ }
$todo = @($own | Where-Object { (Get-AuthenticodeSignature -LiteralPath $_).Status -ne "Valid" })
if ($todo) {
    & powershell.exe -NoProfile -ExecutionPolicy Bypass -File $SignTool @todo
    if ($LASTEXITCODE) { throw "signing failed or is not set up (exit $LASTEXITCODE): no release without signatures" }
}

if (-not $Out) { $Out = "$work\release\$version" }
$stage = $Out
if (Test-Path $stage) { Remove-Item -Recurse -Force $stage -Confirm:$false }
New-Item -ItemType Directory $stage | Out-Null
New-Item -ItemType Directory "$stage\_mod\launcher" | Out-Null

# mod-pakket: dezelfde indeling als de losse mod-route (launcher\...)
Copy-Item "$build\slender_launcher.exe" "$stage\_mod\launcher\slender_launcher.exe"
Copy-Item "$build\slender_mod.dll" "$stage\_mod\launcher\slender_mod.dll"
Copy-Item "$root\twofly.json" "$stage\_mod\launcher\twofly.json"
Copy-Item "$root\README.md" "$stage\_mod\README.md"
Add-Type -AssemblyName System.IO.Compression.FileSystem
$zip = "$stage\slender-mod-$version.zip"
if (Test-Path $zip) { Remove-Item $zip -Force }
[IO.Compression.ZipFile]::CreateFromDirectory("$stage\_mod", $zip, [IO.Compression.CompressionLevel]::Optimal, $false)
Remove-Item -Recurse -Force "$stage\_mod" -Confirm:$false

# losse launcher-exe + manifest
Copy-Item "$build\slender_launcher.exe" "$stage\slender-launcher-$version.exe"
Copy-Item "$root\twofly.json" "$stage\twofly.json"
Copy-Item "$root\release-notes\v$version.txt" "$stage\release-notes-v$version.txt"

# repack-stub-asset (onze eigen code; gebouwd in ..\repack\build.sh, nooit in deze repo)
$assets = @("slender-mod-$version.zip", "slender-launcher-$version.exe")
$stub = "$work\repack-build\slender_stub.exe"
if (Test-Path $stub) {
    Copy-Item $stub "$stage\slender-repack-stub-$version.exe"
    $assets += "slender-repack-stub-$version.exe"
} else {
    Write-Warning "repack stub ontbreekt ($stub); slender-repack-stub-$version.exe wordt NIET meegenomen"
}
$assets += "twofly.json", "release-notes-v$version.txt"

# checksums.txt in sha256sum-formaat, over elk asset (ook twofly.json)
$lines = $assets | ForEach-Object {
    "{0} *{1}" -f (Get-FileHash "$stage\$_" -Algorithm SHA256).Hash.ToLower(), $_
}
[IO.File]::WriteAllText("$stage\checksums.txt", ($lines -join "`n") + "`n")

# controle: elke asset staat in checksums.txt en de hashes kloppen
$sums = @{}
Get-Content "$stage\checksums.txt" | ForEach-Object { if ($_ -match '^([0-9a-f]{64}) \*(.+)$') { $sums[$Matches[2]] = $Matches[1] } }
foreach ($a in $assets) {
    $h = (Get-FileHash "$stage\$a" -Algorithm SHA256).Hash.ToLower()
    if (-not $sums.ContainsKey($a) -or $sums[$a] -ne $h) { throw "checksum-mismatch voor $a" }
}
Write-Host "Release $version klaargezet in $stage"
Get-ChildItem $stage | Select-Object Name, Length
