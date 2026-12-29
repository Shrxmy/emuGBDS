#requires -Version 7.4
# What sign-release.ps1 and prove-update-keys.ps1 share. All cryptography is .NET's, which is Windows' own (CNG):
# ECDSA P-256 with SHA-256, and private keys as encrypted PKCS #8.
$ErrorActionPreference = "Stop"
$Repo = Split-Path -Parent $PSScriptRoot
$Sha256 = [Security.Cryptography.HashAlgorithmName]::SHA256
$Utf8 = [Text.UTF8Encoding]::new($false)
# From lib/x64 of SDL2-devel-2.32.10-VC.zip, the archive whose SHA-256 .github/workflows/ci.yml pins. Git ignores both files,
# so a clean checkout says nothing about them. Change all three hashes together.
$SdlHashes = @{
    "SDL2.dll" = "b37740a72a7a9706216df9f0134894bb7a850b356fd149398c67d874cbcfacb4"
    "SDL2.lib" = "361cceac30f75ee01e1aeeff5ce31a66b38eca037d03305d1202dd5b1d9355f0"
}

function Get-Sha256([byte[]]$Bytes) { [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($Bytes)).ToLowerInvariant() }

# Short enough to compare by eye, and to name files with.
function Get-KeyId([string]$PublicHex) { (Get-Sha256 ([Convert]::FromHexString($PublicHex))).Substring(0, 16) }

function Test-Signature([byte[]]$Bytes, [string]$SignatureHex, [string]$PublicHex) {
    $Parameters = [Security.Cryptography.ECParameters]::new()
    $Parameters.Curve = [Security.Cryptography.ECCurve]::CreateFromFriendlyName("nistP256")
    $Point = [Security.Cryptography.ECPoint]::new()
    $Point.X = [Convert]::FromHexString($PublicHex.Substring(0, 64))
    $Point.Y = [Convert]::FromHexString($PublicHex.Substring(64))
    $Parameters.Q = $Point
    $Key = [Security.Cryptography.ECDsa]::Create()
    try {
        $Key.ImportParameters($Parameters) # throws if the point is not on the curve: a mistyped key
        return $Key.VerifyData($Bytes, [Convert]::FromHexString($SignatureHex), $Sha256)
    } finally { $Key.Dispose() }
}

# The commit a checkout is at, and only if nothing in it differs from that commit.
function Get-CleanCommit([string]$Folder) {
    function Git {
        $Said = & git.exe -C $Folder @args
        if ($LASTEXITCODE -ne 0) { throw "git $args failed in $Folder. A release needs a git checkout." }
        $Said
    }
    # A copy of the source inside another checkout, such as build/, would get that one's commit.
    if (Git rev-parse --show-prefix) { throw "$Folder is not a checkout of its own." }
    $Changed = @(Git status --porcelain --untracked-files=all)
    $Changed += @(Git ls-files -v) -cmatch '^(S|[a-z]) ' # marked so that status does not show their changes
    if ($Changed.Count -gt 0) { throw "A release needs a clean checkout. Commit or remove these first:`n$($Changed -join "`n")" }
    return Git rev-parse --verify HEAD
}

function Assert-KeySet([string[]]$Keys, [string]$Where) {
    foreach ($Key in $Keys) {
        if ($Key -cnotmatch '\A[0-9a-f]{128}\z') { throw "${Where}: not a public key: $Key" }
        try { Test-Signature ([byte[]]@(0)) ("00" * 64) $Key | Out-Null } catch { throw "${Where}: not a point on P-256, so mistyped: $Key" }
    }
    if ($Keys.Count -ne 3 -or @($Keys | Sort-Object -Unique).Count -ne 3) { throw "${Where}: three distinct trusted keys required. See docs/RELEASING.md." }
}

function Get-Lines([string]$File) { @(Get-Content -LiteralPath $File | ForEach-Object Trim | Where-Object { $_ -ne "" -and -not $_.StartsWith("#") }) }

# The three keys of this checkout, in the order in which they are compiled in.
function Read-TrustedKeys([string]$File) {
    $Keys = @(Get-Lines $File)
    Assert-KeySet $Keys $File
    return $Keys
}

# Every key set that copies in use may have, the current one last: @{ Since; Keys }. See host/update-key-history.txt.
function Read-KeyHistory([string]$File, [string[]]$Current) {
    $Sets = [Collections.Generic.List[object]]::new()
    $Retired = @()
    foreach ($Line in Get-Lines $File) {
        $Word, $Rest = $Line -split '\s+'
        if ($Word -ceq "trusted" -and $Rest.Count -eq 4) {
            Assert-KeySet $Rest[1..3] "$File, since $($Rest[0])"
            $Sets.Add([pscustomobject]@{ Since = $Rest[0]; Keys = $Rest[1..3] })
        } elseif ($Word -ceq "retired" -and @($Rest).Count -eq 1 -and "$Rest" -cmatch '\A[0-9a-f]{128}\z') {
            $Retired += $Rest
        } else { throw "${File}: cannot read this line: $Line" }
    }
    if ($Sets.Count -eq 0 -or (Compare-Object $Sets[-1].Keys $Current)) { throw "The last 'trusted' line of $File must be the keys of update-key.txt. Add one whenever a key changes." }
    foreach ($Key in $Current) { if ($Key -in $Retired) { throw "A retired key is trusted again: $(Get-KeyId $Key)" } }
    foreach ($Key in $Sets.Keys) {
        if ($Key -notin $Current -and $Key -notin $Retired) { throw "Key $(Get-KeyId $Key) is no longer trusted: add a 'retired' line for it to $File." }
    }
    return $Sets
}

function Resolve-PrivateKey([string]$File) {
    $Full = (Resolve-Path -LiteralPath $File).Path
    if ($Full.StartsWith($Repo + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) { throw "Keep signing keys outside the repository." }
    return $Full
}

# Signs with one private key, and only if it belongs to one of $PublicKeys. Returns that public key and the signature.
function New-Signature([byte[]]$Bytes, [string]$KeyFile, [string[]]$PublicKeys, [securestring]$Passphrase) {
    $Asked = $null -eq $Passphrase
    if ($Asked) { $Passphrase = Read-Host "Passphrase of $KeyFile" -AsSecureString }
    $Password = (ConvertFrom-SecureString $Passphrase -AsPlainText).ToCharArray()
    $Key = [Security.Cryptography.ECDsa]::Create()
    try {
        $Key.ImportFromEncryptedPem([IO.File]::ReadAllText($KeyFile).ToCharArray(), $Password)
        $Q = $Key.ExportParameters($false).Q
        $Public = [Convert]::ToHexString($Q.X + $Q.Y).ToLowerInvariant()
        if ($Public -notin $PublicKeys) { throw "This private key does not belong to a trusted public key." }
        $Signature = [Convert]::ToHexString($Key.SignData($Bytes, $Sha256)).ToLowerInvariant()
        if (-not (Test-Signature $Bytes $Signature $Public)) { throw "The new signature does not verify." }
        return [pscustomobject]@{ Public = $Public; Signature = $Signature }
    } finally {
        $Key.Dispose()
        [Array]::Clear($Password, 0, $Password.Length)
        if ($Asked) { $Passphrase.Dispose() }
    }
}

Export-ModuleMember -Function * -Variable Utf8, SdlHashes
