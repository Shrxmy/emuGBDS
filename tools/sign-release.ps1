#requires -Version 7.4
# Makes emugbds-update.txt for a release package: its version, how long it may be believed, the hash of the package and
# of every file in it, and what is new, signed by at least two people or PCs that each hold ONE key. No step takes two keys.
# Everything is kept next to the package, so that one folder travels. See docs/RELEASING.md.
#
#   Build PC, no key:        .\tools\sign-release.ps1 -Prepare -Package <zip>
#   Each signer, offline:    .\tools\sign-release.ps1 -Sign -Package <zip> -Sha256 <hash, by another way> -KeyFile E:\keys\mine.pem
#   Any PC, no key:          .\tools\sign-release.ps1 -Combine -Package <zip>
#   Before publishing:       .\tools\sign-release.ps1 -Verify -Package <zip> [-FirstRelease | -Published <file>]
#
# Every step reads the package again and works out the information by itself, with the keys, texts and commit of its own
# checkout, which has to be clean and at the commit of the release.
#
# -Verify also downloads the published stable emugbds-update.txt, because copies refuse anything issued before it.
# -FirstRelease: there has never been one. -Published: the copy that was kept of one that has been taken down.
#
# -PublicKeyFile, -Issued (seconds since 1970) and -Passphrase are for tests, which have keys of their own.
[CmdletBinding()]
param(
    [Parameter(Mandatory, ParameterSetName = "Prepare")][switch]$Prepare,
    [Parameter(Mandatory, ParameterSetName = "Sign")][switch]$Sign,
    [Parameter(Mandatory, ParameterSetName = "Combine")][switch]$Combine,
    [Parameter(Mandatory, ParameterSetName = "Verify")][switch]$Verify,
    [Parameter(Mandatory)][string]$Package,
    [Parameter(ParameterSetName = "Prepare")][ValidateRange(1, 365)][int]$ValidDays = 180,
    [Parameter(ParameterSetName = "Prepare")][long]$Issued = 0,
    [Parameter(Mandatory, ParameterSetName = "Sign")][ValidatePattern('\A[0-9a-fA-F]{64}\z')][string]$Sha256,
    [Parameter(Mandatory, ParameterSetName = "Sign")][string]$KeyFile,
    [Parameter(ParameterSetName = "Sign")][securestring]$Passphrase,
    [Parameter(ParameterSetName = "Verify")][string]$Published = "",
    [Parameter(ParameterSetName = "Verify")][switch]$FirstRelease,
    [string]$PublicKeyFile = ""
)
$ErrorActionPreference = "Stop"
if ($FirstRelease -and $Published -ne "") { throw "-FirstRelease means that nothing was ever published, so there is no -Published file." }
$Repo = Split-Path -Parent $PSScriptRoot
Import-Module (Join-Path $PSScriptRoot "update-signing.psm1") -Force
$Package = (Resolve-Path -LiteralPath $Package).Path
$Folder = Split-Path -Parent $Package
$UnsignedFile = Join-Path $Folder "emugbds-update.unsigned.txt"
$SignedFile = Join-Path $Folder "emugbds-update.txt"

$Real = Join-Path $Repo "host\update-key.txt"
$Test = $PublicKeyFile -ne ""
if ($Test) {
    $PublicKeys = Read-TrustedKeys $PublicKeyFile
    $RealKeys = Get-Content -LiteralPath $Real
    if ($PublicKeys | Where-Object { $_ -in $RealKeys }) { throw "-PublicKeyFile is for tests, and this has a real key." }
    $Commit = "" # test packages are made from work in progress
    $History = "$PublicKeyFile.history"
    $KeySets = (Test-Path -LiteralPath $History) ? (Read-KeyHistory $History $PublicKeys) : @([pscustomobject]@{ Since = "the test"; Keys = $PublicKeys })
} else {
    if ($Issued -ne 0 -or $Passphrase) { throw "-Issued and -Passphrase are for tests." }
    $Commit = Get-CleanCommit $Repo
    $PublicKeys = Read-TrustedKeys $Real
    $KeySets = Read-KeyHistory (Join-Path $Repo "host\update-key-history.txt") $PublicKeys
}
$AllKeys = @($KeySets.Keys | Sort-Object -Unique)

# ---- What the package says ----

$Name = [IO.Path]::GetFileNameWithoutExtension($Package)
if ($Name -cnotmatch '\AemuGBDS-(\d+\.\d+\.\d+(?:-[0-9A-Za-z.-]+)?)-windows-x64\z') { throw "Not a release package: $Name" }
$Version = $Matches[1]
# The limits of host/src/update/Manifest.cpp and Download.cpp: what is over them could never be installed.
$MaxPackage = 64MB # also for each file in it
$MaxUnpacked = 256MB
$MaxFiles = 64
$MaxText = 64KB
$PackageSize = (Get-Item -LiteralPath $Package).Length
if ($PackageSize -gt $MaxPackage) { throw "The package is too big for the updater: $PackageSize bytes." }
$PackageBytes = [IO.File]::ReadAllBytes($Package) # once: what is hashed is what is looked into
$PackageHash = Get-Sha256 $PackageBytes
if ($Sign -and $PackageHash -ne $Sha256) { throw "This is not the package you were told about: its SHA-256 is $PackageHash." }

Add-Type -AssemblyName System.IO.Compression
$Contents = [ordered]@{} # does not tell upper from lower case, just as Windows
$Zip = [IO.Compression.ZipArchive]::new([IO.MemoryStream]::new($PackageBytes, $false))
try {
    $Files = @($Zip.Entries | Where-Object { -not $_.FullName.EndsWith("/") })
    if ($Files.Count -gt $MaxFiles) { throw "More than the $MaxFiles files the updater takes." }
    $Unpacked = ($Files | Measure-Object Length -Sum).Sum # before anything is unpacked; below, a file cannot be longer than it says
    if ($Unpacked -gt $MaxUnpacked) { throw "Too big for the updater once unpacked: $Unpacked bytes." }
    foreach ($Entry in $Files) {
        if (-not $Entry.FullName.StartsWith("$Name/", [StringComparison]::Ordinal)) { throw "Outside the package's folder: $($Entry.FullName)" }
        $Path = $Entry.FullName.Substring($Name.Length + 1)
        # As AllowedPath in host/src/update/Manifest.cpp: a file the updater would refuse must not be released.
        if (($Path -replace '^licenses/').Length -gt 80 -or $Path -cmatch '[^ -~]' -or $Path -notmatch '\A(emugbds\.exe|[A-Za-z0-9_-][A-Za-z0-9._-]*\.dll|README\.md|PRIVACY\.md|LICENSE|CHANGELOG\.md|THIRD_PARTY_NOTICES\.md|licenses/[A-Za-z0-9_-][A-Za-z0-9._-]*\.txt)\z') {
            throw "The updater does not install this file: $Path"
        }
        if ($Contents.Contains($Path)) { throw "Twice in the package: $Path" }
        if ($Entry.Length -eq 0) { throw "Empty, which the updater refuses: $Path" }
        if ($Entry.Length -gt $MaxPackage) { throw "Too big for the updater: $Path" }
        $Bytes = [byte[]]::new($Entry.Length)
        $Memory = [IO.MemoryStream]::new($Bytes) # cannot grow: a file longer than the zip says is an error
        $Stream = $Entry.Open()
        try { $Stream.CopyTo($Memory) } finally { $Stream.Dispose() }
        if ($Memory.Position -ne $Bytes.Length) { throw "Shorter than the zip says: $Path" }
        $Contents[$Path] = $Bytes
    }
} finally { $Zip.Dispose() }
foreach ($Needed in "emugbds.exe", "SDL2.dll", "CHANGELOG.md") {
    if (-not $Contents.Contains($Needed)) { throw "The package has no $Needed." }
}

# The program inside must be this version, and trust these keys: otherwise it could never be updated again.
$Program = [Text.Encoding]::Latin1.GetString($Contents["emugbds.exe"])
$Title = "emuGBDS $Version" + ($Test ? " UPDATE TEST" : "") + "`0"
if (-not $Program.Contains($Title, [StringComparison]::Ordinal)) { throw "emugbds.exe is not version $Version, or a test build." }
if (-not $Program.Contains(($PublicKeys -join " ") + "`0", [StringComparison]::Ordinal)) { throw "emugbds.exe was built with other keys than those of this checkout. Build it again." }

# Everything but the program can be compared with something the build PC has no say in. Test packages have made-up files.
if (-not $Test) {
    $Texts = @{ "licenses/imgui-LICENSE.txt" = "host/third_party/imgui/LICENSE.txt"; "licenses/SDL2-LICENSE.txt" = "sdl/LICENSE.txt" }
    foreach ($Text in "README.md", "PRIVACY.md", "LICENSE", "CHANGELOG.md", "THIRD_PARTY_NOTICES.md") { $Texts[$Text] = $Text }
    foreach ($Path in $Contents.Keys) {
        if ($Path -notin @("emugbds.exe", "SDL2.dll") + $Texts.Keys) { throw "Nothing here says what $Path should be. A new file in the package needs a check in this script." }
    }
    foreach ($Path in $Texts.Keys) {
        if (-not $Contents.Contains($Path)) { throw "The package has no $Path." }
        # Git may have checked out other line ends here than on the build PC.
        $Ours, $Theirs = foreach ($Bytes in [IO.File]::ReadAllBytes((Join-Path $Repo $Texts[$Path])), $Contents[$Path]) { [Text.Encoding]::Latin1.GetString($Bytes).Replace("`r`n", "`n") }
        if ($Ours -cne $Theirs) { throw "$Path in the package is not the one of this checkout." }
    }
    if ((Get-Sha256 $Contents["SDL2.dll"]) -cne $SdlHashes["SDL2.dll"]) { throw "SDL2.dll in the package is not the SDL project's own build." }
}

# What is new: this version's part of the changelog, with wrapped lines joined.
$Notes = [Collections.Generic.List[string]]::new()
$Inside = $false
foreach ($Line in [Text.Encoding]::UTF8.GetString($Contents["CHANGELOG.md"]) -split "\r?\n") {
    if ($Line -match '^## ') { $Inside = $Line.Substring(3).Trim() -eq $Version; continue }
    if (-not $Inside -or $Line.Trim() -eq "") { continue }
    if ($Line -match '^\s' -and $Notes.Count -gt 0) { $Notes[$Notes.Count - 1] += " " + $Line.Trim() } else { $Notes.Add($Line.Trim()) }
}
if ($Notes.Count -eq 0) { throw "CHANGELOG.md in the package has no section '## $Version'." }

function Get-Body([long]$From, [long]$Until) {
    $Lines = @("emugbds-update 1", "platform=windows-x64", "version=$Version", "issued=$From", "expires=$Until", "size=$($PackageBytes.Length)", "sha256=$PackageHash")
    if ($Commit -ne "") { $Lines += "commit=$Commit" } # for the signers; the updater skips it
    $Lines += $Contents.Keys | ForEach-Object { "file=$(Get-Sha256 $Contents[$_]) $($Contents[$_].Length) $_" }
    $Lines += $Notes | ForEach-Object { "note=$_" }
    return ($Lines -join "`n") + "`n"
}

# Of what somebody else wrote only the two dates are taken, and those within limits. Everything else has to be what
# this package gives here, to the byte.
function Assert-Body([string]$Text) {
    if ($Text -cnotmatch '\Aemugbds-update 1\nplatform=windows-x64\nversion=[^\n]+\nissued=([1-9]\d{0,11})\nexpires=([1-9]\d{0,11})\n') { throw "This is not update information for this version of the script." }
    $From, $Until = [long]$Matches[1], [long]$Matches[2]
    if (-not $Test -and $Text -cmatch '\ncommit=([^\n]*)\n' -and $Matches[1] -cne $Commit) { throw "It was prepared from commit $($Matches[1]), and this checkout is at $Commit." }
    if ($Text -cne (Get-Body $From $Until)) { throw "The update information does not describe this package. Do not sign or publish it. Prepare it again on a PC you trust." }
    if ($Until -le $From -or $Until - $From -gt 365 * 86400) { throw "It would be valid for more than a year, or never." }
    $Now = [DateTimeOffset]::UtcNow.ToUnixTimeSeconds()
    if (-not $Test -and $Until -le $Now) { throw "The update information has expired." }
    # Installed copies refuse anything older than the newest they have seen, so a date from the future would shut out what comes next.
    if (-not $Test -and $From -gt $Now + 86400) { throw "The update information is from the future. Check the clocks of this PC and of the one that prepared it." }
    if (-not $Test -and $Sign -and $From -lt $Now - 30 * 86400) { throw "The update information was prepared over 30 days ago. Prepare it again." }
    return $Until
}

# As ReadManifest in host/src/update/Manifest.cpp, but for every key set that is in use, not only for one.
function Assert-Signed([string]$Text) {
    $At = $Text.LastIndexOf("`nsignature=", [StringComparison]::Ordinal)
    if ($At -lt 0) { throw "There is no signature." }
    $Body = $Text.Substring(0, $At + 1)
    $Until = Assert-Body $Body
    $Line = $Text.Substring($At + 1)
    if ($Line -cnotmatch '\Asignature=[0-9a-f]{128}( [0-9a-f]{128}){1,7}\n\z') { throw "Two to eight signatures are needed." }
    $Bytes = $Utf8.GetBytes($Body)
    $Signers = foreach ($One in $Line.Substring(10).Trim() -split " ") {
        $Fits = @($AllKeys | Where-Object { Test-Signature $Bytes $One $_ })
        if ($Fits.Count -ne 1) { throw "A signature is not from a key in use, or not for this package." }
        $Fits[0]
    }
    if (@($Signers | Sort-Object -Unique).Count -ne @($Signers).Count) { throw "The same signing key cannot count twice." }
    foreach ($Set in $KeySets) {
        $Count = @($Signers | Where-Object { $_ -in $Set.Keys }).Count
        if ($Count -lt 2) { throw "Copies with the keys since $($Set.Since) would refuse this: $Count of the 2 signatures they need. Their keys: $(($Set.Keys | ForEach-Object { Get-KeyId $_ }) -join ', ')" }
    }
    $Length = $Utf8.GetByteCount($Text)
    if ($Length -gt $MaxText) { throw "Too much text for the update information ($Length bytes): shorten the changelog." }
    Write-Host "signed by: $(($Signers | ForEach-Object { Get-KeyId $_ }) -join ', '); good for every key set in use ($(@($KeySets).Count))"
    return $Until
}

function Get-Date8601([long]$Seconds) { [DateTimeOffset]::FromUnixTimeSeconds($Seconds).ToString("yyyy-MM-dd") }

# As Check in host/src/update/Download.cpp: a copy remembers the date of the newest stable information it has seen.
function Assert-NotOlder([string]$Text) {
    if ($Version.Contains("-")) { return } # the date of prereleases is not compared
    # Not checked for signatures: its keys may be ones that were given up, and copies remember its date all the same.
    $Known = @()
    if ($Published -ne "") { $Known += [IO.File]::ReadAllText((Resolve-Path -LiteralPath $Published).Path, $Utf8) }
    if (-not $Test) {
        $Url = "https://github.com/Shrxmy/emuGBDS/releases/latest/download/emugbds-update.txt"
        $Answer = Invoke-WebRequest -Uri $Url -UserAgent "emuGBDS" -TimeoutSec 30 -SkipHttpErrorCheck
        if ($Answer.StatusCode -eq 200) {
            if ($FirstRelease) { throw "This is not the first release: $Url exists." }
            $Known += $Answer.Content -is [byte[]] ? $Utf8.GetString($Answer.Content) : $Answer.Content
        } elseif ($Answer.StatusCode -ne 404) {
            throw "Cannot tell what is published: $Url answered $($Answer.StatusCode)."
        } elseif (-not $FirstRelease -and $Published -eq "") {
            throw "No stable update information is published. If there has never been any, add -FirstRelease. If it was taken down, add -Published <the copy you kept>."
        }
    }
    $Mine = $Text -cmatch '\nissued=(\d+)\n' ? [long]$Matches[1] : 0
    foreach ($One in $Known) {
        if ($One -cnotmatch '\Aemugbds-update 1\n(?:[^\n]+\n)*?issued=([1-9]\d{0,11})\n') { throw "The published update information cannot be read." }
        if ($Mine -lt [long]$Matches[1]) { throw "Copies would refuse this: it was issued before what is published already. Prepare and sign it again." }
    }
}

# ---- The four steps ----

if ($Prepare) {
    if ($Issued -eq 0) { $Issued = [DateTimeOffset]::UtcNow.ToUnixTimeSeconds() }
    $Body = Get-Body $Issued ($Issued + $ValidDays * 86400)
    $Length = $Utf8.GetByteCount($Body) + 11 + 8 * 129 # with as many signatures as there can be
    if ($Length -gt $MaxText) { throw "Too much text for the update information ($Length bytes): shorten the changelog." }
    [IO.File]::WriteAllText($UnsignedFile, $Body, $Utf8)
    Write-Host "prepared: $UnsignedFile (nothing is signed yet)"
    if (-not $Test) { Write-Host "Tell the signers this commit and SHA-256 by another way than the files travel:`n$Commit" }
    Write-Output $PackageHash
    return
}
if ($Verify) {
    $Text = [IO.File]::ReadAllText($SignedFile, $Utf8)
    $Until = Assert-Signed $Text
    Assert-NotOlder $Text
    Write-Host "verified: $SignedFile (version $Version, valid until $(Get-Date8601 $Until))"
    return
}

$Body = [IO.File]::ReadAllText($UnsignedFile, $Utf8)
$Until = Assert-Body $Body
$Bytes = $Utf8.GetBytes($Body)
$BodyId = (Get-Sha256 $Bytes).Substring(0, 16) # signatures for something prepared earlier are not mixed in
if ($Sign) {
    $KeyFile = Resolve-PrivateKey $KeyFile
    if (-not $Test) { Write-Host "commit $Commit" }
    Write-Host "version $Version, valid until $(Get-Date8601 $Until), SHA-256 $PackageHash"
    $Contents.Keys | ForEach-Object { Write-Host "    $_ ($($Contents[$_].Length) bytes)" }
    $Notes | ForEach-Object { Write-Host "    $_" }
    if (-not $Test -and (Read-Host "This will be installed on players' PCs. Type the version to sign it") -cne $Version) { throw "Not signed." }
    $Made = New-Signature $Bytes $KeyFile $AllKeys $Passphrase
    $Out = Join-Path $Folder "emugbds-update.$BodyId.$(Get-KeyId $Made.Public).sig"
    [IO.File]::WriteAllText($Out, $Made.Signature + "`n", $Utf8)
    Write-Host "signed: $Out (one of at least two)"
    return
}
$Signatures = @(Get-ChildItem -LiteralPath $Folder -Filter "emugbds-update.$BodyId.*.sig" | Sort-Object Name | ForEach-Object { [IO.File]::ReadAllText($_.FullName).Trim() })
if ($Signatures.Count -lt 2) { throw "$($Signatures.Count) signature(s) for this package in $Folder. Two different keys have to sign it." }
$Text = $Body + "signature=" + ($Signatures -join " ") + "`n"
Assert-Signed $Text | Out-Null
[IO.File]::WriteAllText($SignedFile, $Text, $Utf8)
Assert-Signed ([IO.File]::ReadAllText($SignedFile, $Utf8)) | Out-Null # what is on the disk
Write-Host "complete: $SignedFile ($($Contents.Count) files, version $Version, valid until $(Get-Date8601 $Until))"
