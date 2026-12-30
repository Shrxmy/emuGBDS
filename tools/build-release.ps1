# Builds the release zip with profile-guided optimization: an instrumented build runs the games
# in roms\ headless (about 15-20% faster code for the interpreter), then the final build uses
# that profile. Training runs on copies, so your ROM folder and saves are not touched.
#
#   .\tools\build-release.ps1 [-StateDir <folder>] [-Frames 900] [-BuildDir build/pgo] [-Prerelease beta.1]
#
# Only from a clean checkout, and the commit may not change during the build. Writes the zip and its .sha256; publishing
# them is a separate step (docs/RELEASING.md).
# -Prerelease: the version becomes <version>-beta.1.
# -StateDir: optional "<rom name>@<anything>.state" files, to also train on gameplay scenes.
param(
    [string]$StateDir = "",
    [int]$Frames = 900,
    [string]$BuildDir = "build/pgo",
    [string]$Prerelease = ""
)
$ErrorActionPreference = "Stop"
$Repo = Split-Path -Parent $PSScriptRoot
if ($BuildDir -notmatch '^build[\\/][a-z0-9][a-z0-9_-]*$' -or $BuildDir -match '[\\/]archive$') {
    throw "Use a dedicated build subfolder such as build/pgo."
}
$Build = Join-Path $Repo $BuildDir
foreach ($dir in @((Join-Path $Repo "build"), $Build, (Join-Path $Build "Release"))) {
    if ((Test-Path -LiteralPath $dir) -and (Get-Item -LiteralPath $dir -Force).LinkType) {
        throw "Build directories cannot be links: $dir"
    }
}
$Exe = Join-Path $Build "Release\emugbds.exe"
$Pgd = Join-Path $Build "Release\emugbds.pgd"

function Run([string]$File, [string[]]$Arguments) {
    # Piping forces PowerShell to wait even for /SUBSYSTEM:WINDOWS binaries like emugbds.exe.
    & $File @Arguments | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "$File failed ($LASTEXITCODE)" }
}

function Configure([string]$Mode) {
    Run "cmake" @("-S", $Repo, "-B", $Build, "-DEMUGBDS_PGO=$Mode", "-DEMUGBDS_PGD=$($Pgd -replace '\\', '/')", "-DEMUGBDS_PRERELEASE=$Prerelease")
    if (Test-Path $Exe) { Remove-Item $Exe } # the link options changed: always relink
    Run "cmake" @("--build", $Build, "--config", "Release", "--target", "emugbds")
}

# Now, and not after half an hour of building: a commit and the official SDL2.
Import-Module (Join-Path $PSScriptRoot "release.psm1") -Force
$Commit = Get-CleanCommit $Repo
Write-Host "commit: $Commit"
foreach ($File in "sdl\SDL2.dll", "sdl\lib\x64\SDL2.lib") {
    if ((Get-FileHash -LiteralPath (Join-Path $Repo $File)).Hash -ne $SdlHashes[(Split-Path -Leaf $File)]) { throw "$File is not from the SDL2 archive that CI uses." }
}

if (Test-Path $Build) { Remove-Item (Join-Path $Build "emuGBDS-*-windows-x64.zip.sha256") } # if this build fails, an earlier package must not pass for it
if (Test-Path (Split-Path -Parent $Exe)) { Remove-Item (Join-Path (Split-Path -Parent $Exe) "emugbds!*.pgc") } # from earlier runs
Configure "gen"

# The profiling runtime and pgomgr sit next to the compiler CMake found.
$CompilerInfo = Get-ChildItem (Join-Path $Build "CMakeFiles") -Recurse -Filter "CMakeCXXCompiler.cmake" | Select-Object -First 1
$Compiler = (Select-String -Path $CompilerInfo.FullName -Pattern 'set\(CMAKE_CXX_COMPILER "(.*)"\)').Matches[0].Groups[1].Value
$Tools = Split-Path -Parent $Compiler
Copy-Item (Join-Path $Tools "pgort140.dll") (Split-Path -Parent $Exe) -Force

# Copies only: a game could write its save during training.
$Training = Join-Path $Build ("training-" + [guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Path $Training | Out-Null
try {
    $Roms = Get-ChildItem (Join-Path $Repo "roms") -File | Where-Object { $_.Extension -in ".gb", ".gbc", ".nds", ".gba" }
    foreach ($Rom in $Roms) {
        Copy-Item $Rom.FullName $Training
        $Save = [IO.Path]::ChangeExtension($Rom.FullName, ".sav")
        if (Test-Path -LiteralPath $Save) { Copy-Item -LiteralPath $Save $Training }
    }
    foreach ($Rom in Get-ChildItem $Training -File | Where-Object { $_.Extension -in ".gb", ".gbc", ".nds", ".gba" }) {
        Write-Host "training: $($Rom.Name)"
        Run $Exe @($Rom.FullName, "--frames", "$Frames")
        if ($StateDir -ne "" -and $Rom.Extension -eq ".nds") {
            foreach ($State in Get-ChildItem $StateDir -Filter "$($Rom.BaseName)@*.state") {
                Write-Host "training: $($State.Name)"
                Run $Exe @($Rom.FullName, "--load-state", $State.FullName, "--frames", "$Frames")
            }
        }
    }
    $Card = Get-ChildItem $Training -Filter "*.nds" | Select-Object -First 1
    if ($null -ne $Card) {
        Write-Host "training: DS menu"
        Run $Exe @("--ds-menu", "--nds", $Card.FullName, "--frames", "$Frames")
    }
} finally {
    $Folder = Get-Item -LiteralPath $Training -Force
    if ($Folder.LinkType -or $Folder.Parent.FullName -ne (Resolve-Path -LiteralPath $Build).Path -or
        $Folder.Name -notmatch '^training-[a-f0-9]{32}$') { throw "Unexpected training directory: $Training" }
    Remove-Item -LiteralPath $Folder.FullName -Recurse -Force
}

Run (Join-Path $Tools "pgomgr.exe") @("/merge", $Pgd)
Configure "use"

Run "cmake" @("--build", $Build, "--config", "Release")
Run "ctest" @("--test-dir", $Build, "-C", "Release", "--output-on-failure")
Push-Location $Build
try { Run "cpack" @("-G", "ZIP", "-C", "Release", "--config", "CPackConfig.cmake") } finally { Pop-Location }
$Name = (Select-String -Path (Join-Path $Build "CPackConfig.cmake") -Pattern 'set\(CPACK_PACKAGE_FILE_NAME "(.*)"\)').Matches[0].Groups[1].Value
$Package = Join-Path $Build "$Name.zip"
Write-Host "built: $Package"
if ((Get-CleanCommit $Repo) -cne $Commit) { throw "The checkout moved to another commit during the build. Build again." }
Run "pwsh" @("-NoProfile", "-File", (Join-Path $PSScriptRoot "check-package.ps1"), "-Package", $Package, "-Write")
