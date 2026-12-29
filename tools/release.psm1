#requires -Version 7.4
# What build-release.ps1 and check-package.ps1 share.
$ErrorActionPreference = "Stop"
# From lib/x64 of SDL2-devel-2.32.10-VC.zip, the archive whose SHA-256 .github/workflows/ci.yml pins. Git ignores both files,
# so a clean checkout says nothing about them. Change all three hashes together.
$SdlHashes = @{
    "SDL2.dll" = "b37740a72a7a9706216df9f0134894bb7a850b356fd149398c67d874cbcfacb4"
    "SDL2.lib" = "361cceac30f75ee01e1aeeff5ce31a66b38eca037d03305d1202dd5b1d9355f0"
}

function Get-Sha256([byte[]]$Bytes) { [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($Bytes)).ToLowerInvariant() }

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

Export-ModuleMember -Function * -Variable SdlHashes
