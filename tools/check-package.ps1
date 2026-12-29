#requires -Version 7.4
# Whether a zip is a release package of this checkout, and nothing else: its name, version, size and exact files, with
# the texts, licenses and SDL2.dll compared. See docs/RELEASING.md.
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
if ((Split-Path -Leaf $Package) -cnotmatch '\AemuGBDS-(\d+\.\d+\.\d+(?:-[0-9A-Za-z.-]+)?)-windows-x64\.zip\z') { throw "Not a release package: $Name" }
$Version = $Matches[1]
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
$Texts = @{ "licenses/imgui-LICENSE.txt" = "host/third_party/imgui/LICENSE.txt"; "licenses/SDL2-LICENSE.txt" = "sdl/LICENSE.txt" }
foreach ($Text in "README.md", "PRIVACY.md", "LICENSE", "CHANGELOG.md", "THIRD_PARTY_NOTICES.md") { $Texts[$Text] = $Text }
$Expected = @("emugbds.exe", "SDL2.dll") + $Texts.Keys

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

$Program = [Text.Encoding]::Latin1.GetString($Contents["emugbds.exe"])
if (-not $Program.StartsWith("MZ", [StringComparison]::Ordinal)) { throw "emugbds.exe is no Windows program." }
if (-not $Program.Contains("emuGBDS $Version`0", [StringComparison]::Ordinal)) { throw "emugbds.exe is not version $Version." }
if ((Get-Sha256 $Contents["SDL2.dll"]) -cne $SdlHashes["SDL2.dll"]) { throw "SDL2.dll in the package is not the SDL project's own build." }
foreach ($Path in $Texts.Keys) {
    # Git may have checked out other line ends here than on the build PC.
    $Ours, $Theirs = foreach ($Bytes in [IO.File]::ReadAllBytes((Join-Path $Repo $Texts[$Path])), $Contents[$Path]) { [Text.Encoding]::Latin1.GetString($Bytes).Replace("`r`n", "`n") }
    if ($Ours -cne $Theirs) { throw "$Path in the package is not the one of this checkout." }
}
if ([Text.Encoding]::UTF8.GetString($Contents["CHANGELOG.md"]) -cnotmatch "(?m)^## $([regex]::Escape($Version))\r?$") { throw "CHANGELOG.md has no section '## $Version'." }

if ($Write) { [IO.File]::WriteAllText($Sidecar, $Line) }
Write-Host "$($Write ? 'written' : 'verified'): $Sidecar"
Write-Host "commit $Commit"
Write-Output $Hash
