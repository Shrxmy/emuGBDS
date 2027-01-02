#requires -Version 7.4
# What build-release.ps1 and check-package.ps1 share.
$ErrorActionPreference = "Stop"
# CI builds static SDL3 from this pinned source archive with the static MSVC runtime.
$SdlVersion = "3.4.22"
$SdlSourceHash = "a1835e60125cce9a84ebc6f8cc45895b548d6d4303ff6a35567440b21d3d0fe8"

function Assert-StaticSdl([string]$Folder) {
    $Library = Join-Path $Folder "sdl3/lib/x64/SDL3-static.lib"
    if (-not (Test-Path -LiteralPath $Library)) { throw "Missing static SDL3 library: $Library. Run tools/setup-sdl3.ps1." }
    $Bytes = [IO.File]::ReadAllBytes($Library)
    if ($Bytes.Length -lt 8 -or [Text.Encoding]::ASCII.GetString($Bytes, 0, 8) -cne "!<arch>`n") { throw "Invalid static SDL3 archive: $Library" }
    $Header = [IO.File]::ReadAllText((Join-Path $Folder "sdl3/include/SDL3/SDL_version.h"))
    $Parts = foreach ($Part in "MAJOR", "MINOR", "MICRO") { [regex]::Match($Header, "#define SDL_$($Part)_VERSION\s+(\d+)").Groups[1].Value }
    if (($Parts -join '.') -ne $SdlVersion) { throw "Expected SDL3 $SdlVersion headers." }
}

function Get-Sha256([byte[]]$Bytes) { [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($Bytes)).ToLowerInvariant() }

# The commit a checkout is at, and only if nothing in it differs from that commit.
function Get-CleanCommit([string]$Folder) {
    function Invoke-Git {
        $Said = & git -C $Folder @args
        if ($LASTEXITCODE -ne 0) { throw "git $args failed in $Folder. A release needs a git checkout." }
        $Said
    }
    # A copy of the source inside another checkout, such as build/, would get that one's commit.
    if (Invoke-Git rev-parse --show-prefix) { throw "$Folder is not a checkout of its own." }
    $Changed = @(Invoke-Git status --porcelain --untracked-files=all)
    $Changed += @(Invoke-Git ls-files -v) -cmatch '^(S|[a-z]) ' # marked so that status does not show their changes
    if ($Changed.Count -gt 0) { throw "A release needs a clean checkout. Commit or remove these first:`n$($Changed -join "`n")" }
    return Invoke-Git rev-parse --verify HEAD
}

Export-ModuleMember -Function * -Variable SdlVersion,SdlSourceHash
