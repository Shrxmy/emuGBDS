#requires -Version 7.4
# Whether a zip is a release package of this checkout, and nothing else: its name, version, size and exact files, with
# the texts and licenses compared. See docs/RELEASING.md.
#
#   .\tools\check-package.ps1 -Package <zip>          the zip and the .sha256 beside it, for example downloaded again
#   .\tools\check-package.ps1 -Package <zip> -Write   checks the zip, then writes the .sha256 (build-release.ps1 does this)
#
# The checkout has to be clean and at the commit of the release. What emugbds.exe was built from cannot be seen here.
[CmdletBinding()]
param([Parameter(Mandatory)][string]$Package, [switch]$Write)
$ErrorActionPreference = "Stop"
$Repo = Split-Path -Parent $PSScriptRoot
Import-Module (Join-Path $PSScriptRoot "release.psm1") -Force
$Package = (Resolve-Path -LiteralPath $Package).Path
$Sidecar = "$Package.sha256"
if ($Write -and (Test-Path -LiteralPath $Sidecar)) { Remove-Item -LiteralPath $Sidecar } # an earlier one must not vouch for a zip that fails below
$Commit = Get-CleanCommit $Repo

$Name = [IO.Path]::GetFileNameWithoutExtension($Package)
if ((Split-Path -Leaf $Package) -cnotmatch '\AemuGBDS-(\d+\.\d+\.\d+(?:-[0-9A-Za-z.-]+)?)-(windows-x64|linux-x64|linux-arm64|macos-arm64|macos-x64)\.zip\z') { throw "Not a release package: $Name" }
$Version, $Platform = $Matches[1], $Matches[2]
$InSource = [regex]::Match([IO.File]::ReadAllText((Join-Path $Repo "CMakeLists.txt")), 'project\(emuGBDS VERSION (\d+\.\d+\.\d+)').Groups[1].Value
if (($Version -replace '-.*') -cne $InSource) { throw "The package is version $Version, and this checkout is $InSource." }

$MaxPackage = 64MB # also for each file in it
$MaxUnpacked = 256MB
$PackageSize = (Get-Item -LiteralPath $Package).Length
if ($PackageSize -gt $MaxPackage) { throw "The package is too big: $PackageSize bytes." }
$PackageBytes = [IO.File]::ReadAllBytes($Package) # once: what is hashed is what is looked into
$Hash = Get-Sha256 $PackageBytes
$Line = "$Hash  $(Split-Path -Leaf $Package)`n" # as sha256sum writes it and reads it back
if (-not $Write) {
    if (-not (Test-Path -LiteralPath $Sidecar)) { throw "There is no $(Split-Path -Leaf $Sidecar) beside the package." }
    if ([IO.File]::ReadAllText($Sidecar) -cne $Line) { throw "$(Split-Path -Leaf $Sidecar) does not fit the package, whose SHA-256 is $Hash." }
}

# Everything but the program can be compared with the checkout. A new file in the package needs a line here.
$Texts = @{ "licenses/imgui-LICENSE.txt" = "host/third_party/imgui/LICENSE.txt"; "licenses/SDL3-LICENSE.txt" = "sdl3/LICENSE.txt" }
foreach ($Text in "LICENSE", "THIRD_PARTY_NOTICES.md") { $Texts[$Text] = $Text }
$Binary = $Platform.StartsWith("windows-") ? "emugbds.exe" : "emugbds"
$Expected = @($Binary) + $Texts.Keys

Add-Type -AssemblyName System.IO.Compression
$Contents = [ordered]@{} # does not tell upper from lower case, just as Windows
$Zip = [IO.Compression.ZipArchive]::new([IO.MemoryStream]::new($PackageBytes, $false))
try {
    $Files = @($Zip.Entries | Where-Object { $_.FullName -cnotin "$Name/", "$Name/licenses/" })
    $Unpacked = ($Files | Measure-Object Length -Sum).Sum # before anything is unpacked; below, a file cannot be longer than it says
    if ($Unpacked -gt $MaxUnpacked) { throw "Too big once unpacked: $Unpacked bytes." }
    foreach ($Entry in $Files) {
        if (-not $Entry.FullName.StartsWith("$Name/", [StringComparison]::Ordinal)) { throw "Outside the package's folder: $($Entry.FullName)" }
        $Path = $Entry.FullName.Substring($Name.Length + 1)
        if ($Contents.Contains($Path)) { throw "Twice in the package: $Path" }
        if ($Path -cnotin $Expected) { throw "Does not belong in the package: $Path" }
        if ($Entry.Length -eq 0) { throw "Empty: $Path" }
        if ($Entry.Length -gt $MaxPackage) { throw "Too big: $Path" }
        $Bytes = [byte[]]::new($Entry.Length)
        $Memory = [IO.MemoryStream]::new($Bytes) # cannot grow: a file longer than the zip says is an error
        $Stream = $Entry.Open()
        try { $Stream.CopyTo($Memory) } finally { $Stream.Dispose() }
        if ($Memory.Position -ne $Bytes.Length) { throw "Shorter than the zip says: $Path" }
        $Contents[$Path] = $Bytes
    }
} finally { $Zip.Dispose() }
foreach ($Path in $Expected) { if (-not $Contents.Contains($Path)) { throw "The package has no $Path." } }

$BinBytes = $Contents[$Binary]
$Program = [Text.Encoding]::Latin1.GetString($BinBytes)
if ($Platform.StartsWith("windows-")) {
    if (-not $Program.StartsWith("MZ", [StringComparison]::Ordinal)) { throw "$Binary is no Windows program." }
} elseif ($Platform.StartsWith("linux-")) {
    if ($BinBytes.Length -lt 4 -or $BinBytes[0] -ne 0x7F -or $BinBytes[1] -ne 0x45 -or $BinBytes[2] -ne 0x4C -or $BinBytes[3] -ne 0x46) {
        throw "$Binary is no Linux ELF program."
    }
} elseif ($Platform.StartsWith("macos-")) {
    $IsMachO = $BinBytes.Length -ge 4 -and (
        ($BinBytes[0] -eq 0xCF -and $BinBytes[1] -eq 0xFA -and $BinBytes[2] -eq 0xED -and $BinBytes[3] -eq 0xFE) -or
        ($BinBytes[0] -eq 0xFE -and $BinBytes[1] -eq 0xED -and $BinBytes[2] -eq 0xFA -and $BinBytes[3] -eq 0xCF) -or
        ($BinBytes[0] -eq 0xCA -and $BinBytes[1] -eq 0xFE -and $BinBytes[2] -eq 0xBA -and $BinBytes[3] -eq 0xBE))
    if (-not $IsMachO) { throw "$Binary is no macOS Mach-O program." }
}
if (-not $Program.Contains("emuGBDS $Version`0", [StringComparison]::Ordinal)) { throw "$Binary is not version $Version." }
foreach ($Path in $Texts.Keys) {
    # Git may have checked out other line ends here than on the build PC.
    $Ours, $Theirs = foreach ($Bytes in [IO.File]::ReadAllBytes((Join-Path $Repo $Texts[$Path])), $Contents[$Path]) { [Text.Encoding]::Latin1.GetString($Bytes).Replace("`r`n", "`n") }
    if ($Ours -cne $Theirs) { throw "$Path in the package is not the one of this checkout." }
}

if ($Write) { [IO.File]::WriteAllText($Sidecar, $Line) }
Write-Host "$($Write ? 'written' : 'verified'): $Sidecar"
Write-Host "commit $Commit"
Write-Output $Hash
