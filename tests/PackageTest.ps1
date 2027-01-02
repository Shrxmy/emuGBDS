#requires -Version 7.4
# Checks tools/check-package.ps1 and the start of tools/build-release.ps1 with made-up packages, in a repository made for this run.
$ErrorActionPreference = "Stop"
$Tools = Join-Path (Split-Path -Parent $PSScriptRoot) "tools"
$Work = Join-Path ([IO.Path]::GetTempPath()) "emugbds-package-$([Guid]::NewGuid().ToString('N'))"
$Failures = 0

function Expect([bool]$Good, [string]$What) {
    Write-Host "$($Good ? 'ok   ' : 'FAIL ') $What"
    if (-not $Good) { $script:Failures++ }
}
function Refused([string]$Words, [string]$What, [scriptblock]$Do) {
    $Said = ""
    try { & $Do 6>$null | Out-Null } catch { $Said = "$_" }
    $Good = $Said.Contains($Words)
    Expect $Good "$What$($Good ? '' : " (said: '$Said')")"
}
# $Change: other contents by path, $null leaves a file out. $Extra: more entries, as they are.
function NewPackage([string]$Path, [hashtable]$Change = @{}, [string[]]$Extra = @()) {
    New-Item -ItemType Directory -Force (Split-Path -Parent $Path) | Out-Null
    $Folder = [IO.Path]::GetFileNameWithoutExtension($Path)
    $Files = $Inside.Clone()
    foreach ($Key in $Change.Keys) { $Files[$Key] = $Change[$Key] }
    $Zip = [IO.Compression.ZipFile]::Open($Path, "Create")
    try {
        $Entries = @($Files.Keys | Where-Object { $null -ne $Files[$_] } | ForEach-Object { , @("$Folder/$_", $Files[$_]) }) + @($Extra | ForEach-Object { , @($_, "extra") })
        foreach ($Entry in $Entries) {
            $Stream = $Zip.CreateEntry($Entry[0]).Open()
            $Bytes = $Entry[1] -is [byte[]] ? $Entry[1] : [Text.Encoding]::Latin1.GetBytes([string]$Entry[1])
            $Stream.Write($Bytes, 0, $Bytes.Length); $Stream.Dispose()
        }
    } finally { $Zip.Dispose() }
    return $Path
}

$Git = @{ GIT_CONFIG_GLOBAL = $env:GIT_CONFIG_GLOBAL; GIT_CONFIG_SYSTEM = $env:GIT_CONFIG_SYSTEM }
try {
    $env:GIT_CONFIG_GLOBAL = $env:GIT_CONFIG_SYSTEM = "NUL"
    $Repo = "$Work\repo"
    function InRepo { $Said = & git.exe -C $Repo -c user.name=Test -c user.email=test@example.invalid @args 2>&1; if ($LASTEXITCODE -ne 0) { throw "git ${args}: $Said" }; $Said }
    New-Item -ItemType Directory "$Repo\tools", "$Repo\host\third_party\imgui", "$Repo\sdl3\lib\x64", "$Repo\sdl3\include\SDL3" | Out-Null
    Copy-Item "$Tools\check-package.ps1", "$Tools\build-release.ps1" "$Repo\tools"
    $Module = Get-Content -Raw "$Tools\release.psm1"
    Set-Content "$Repo\tools\release.psm1" $Module -NoNewline
    Set-Content "$Repo\CMakeLists.txt" "project(emuGBDS VERSION 0.6.1 LANGUAGES C CXX)"
    Set-Content "$Repo\.gitignore" "*.dll", "*.lib", "/build/"
    $Inside = @{ "LICENSE" = "MIT`n"; "THIRD_PARTY_NOTICES.md" = "Thanks`n" }
    foreach ($Text in $Inside.Keys) { [IO.File]::WriteAllText("$Repo\$Text", $Inside[$Text].Replace("`n", "`r`n")) } # the package has other line ends
    $Inside += @{ "licenses/imgui-LICENSE.txt" = "imgui`n"; "licenses/SDL3-LICENSE.txt" = "zlib`n"; "emugbds.exe" = "MZ emuGBDS 0.6.1`0" }
    [IO.File]::WriteAllText("$Repo\host\third_party\imgui\LICENSE.txt", "imgui`n")
    [IO.File]::WriteAllText("$Repo\sdl3\LICENSE.txt", "zlib`n")
    InRepo init -q; InRepo add -A; InRepo commit -q -m "Release"

    $Check = "$Repo\tools\check-package.ps1"
    $Leaf = "emuGBDS-0.6.1-windows-x64.zip"
    $Folder = "emuGBDS-0.6.1-windows-x64"

    # ---- as it should be ----
    $Zip = NewPackage "$Work\good\$Leaf" @{} @()
    Refused "There is no" "a package without its checksum is not verified" { & $Check -Package $Zip }
    $Hash = & $Check -Package $Zip -Write 6>$null
    Expect ($Hash -ceq (Get-FileHash $Zip).Hash.ToLowerInvariant()) "a good package passes, and its hash is said"
    Expect ([IO.File]::ReadAllText("$Zip.sha256") -ceq "$Hash  $Leaf`n") "the checksum file is what sha256sum -c reads"
    Expect ((& $Check -Package $Zip 6>$null) -ceq $Hash) "the pair verifies again"
    Expect (@(Get-ChildItem "$Work\good").Count -eq 2) "and nothing else is written"

    # ---- a checksum that does not fit ----
    foreach ($Bad in "$('0' * 64)  $Leaf`n", "$Hash  other.zip`n", "", "$Hash  $Leaf`n$Hash  $Leaf`n") {
        [IO.File]::WriteAllText("$Zip.sha256", $Bad)
        Refused "does not fit" "a wrong checksum file is refused" { & $Check -Package $Zip }
    }
    [IO.File]::WriteAllText("$Zip.sha256", "$Hash  $Leaf`n")
    $Bytes = [IO.File]::ReadAllBytes($Zip); $Bytes[60] = $Bytes[60] -bxor 1; [IO.File]::WriteAllBytes($Zip, $Bytes)
    Refused "does not fit" "so is a package that was damaged on the way" { & $Check -Package $Zip }

    # ---- packages that are not a release of this checkout ----
    $Number = 0
    foreach ($Bad in @(
        @("Does not belong in the package: SDL3.dll", @{ "SDL3.dll" = "x" }),
        @("Does not belong in the package: README.md", @{ "README.md" = "x" }),
        @("Does not belong in the package: extra.dll", @{ "extra.dll" = "x" }),
        @("Does not belong in the package: Game.sav", @{ "Game.sav" = "x" }),
        @("Does not belong in the package: emugbds-update.txt", @{ "emugbds-update.txt" = "x" }),
        @("Does not belong in the package: licenses/evil.exe", @{ "licenses/evil.exe" = "x" }),
        @("Outside the package's folder: README.md", @{}, "README.md"),
        @("Outside the package's folder: ../evil.exe", @{}, "../evil.exe"),
        @("Does not belong in the package: ../evil.exe", @{}, "$Folder/../evil.exe"),
        @("Does not belong in the package: sub/", @{}, "$Folder/sub/"),
        @("Twice in the package", @{}, "$Folder/license"),
        @("The package has no THIRD_PARTY_NOTICES.md", @{ "THIRD_PARTY_NOTICES.md" = $null }),
        @("The package has no licenses/SDL3-LICENSE.txt", @{ "licenses/SDL3-LICENSE.txt" = $null }),
        @("The package has no emugbds.exe", @{ "emugbds.exe" = $null }),
        @("Empty: LICENSE", @{ "LICENSE" = "" }),
        @("LICENSE in the package is not", @{ "LICENSE" = "evil" }),
        @("SDL3-LICENSE.txt in the package is not", @{ "licenses/SDL3-LICENSE.txt" = "evil" }),
        @("Does not belong in the package: SDL2.dll", @{ "SDL2.dll" = "evil" }),
        @("no Windows program", @{ "emugbds.exe" = "emuGBDS 0.6.1`0" }),
        @("is not version 0.6.1", @{ "emugbds.exe" = "MZ emuGBDS 0.6.0`0" }),
        @("is not version 0.6.1", @{ "emugbds.exe" = "MZ emuGBDS 0.6.1-beta.1`0" }))) {
        $Zip = NewPackage "$Work\bad-$((++$Number))\$Leaf" $Bad[1] @($Bad | Select-Object -Skip 2)
        [IO.File]::WriteAllText("$Zip.sha256", "from an earlier build")
        Refused $Bad[0] $Bad[0] { & $Check -Package $Zip -Write }
        if (Test-Path "$Zip.sha256") { Expect $false "and it gets no checksum" }
    }
    foreach ($Name in "emuGBDS-windows-x64.zip", "emuGBDS-0.6.1-windows-x64 (1).zip", "emugbds-0.6.1-windows-x64.zip") {
        $Zip = NewPackage "$Work\name\$Name"
        Refused "Not a release package" "the name $Name" { & $Check -Package $Zip -Write }
    }
    $Zip = NewPackage "$Work\name\emuGBDS-0.6.2-windows-x64.zip" @{ "emugbds.exe" = "MZ emuGBDS 0.6.2`0" }
    Refused "this checkout is 0.6.1" "a package of another version" { & $Check -Package $Zip -Write }
    $Zip = NewPackage "$Work\name\emuGBDS-0.6.1-beta.1-windows-x64.zip" @{ "emugbds.exe" = "MZ emuGBDS 0.6.1-beta.1`0" }
    Expect ((& $Check -Package $Zip -Write 6>$null).Length -eq 64) "minimal prereleases do not need a bundled changelog"

    # ---- Linux and macOS release packages ----
    $Elf = [byte[]](@(0x7F, 0x45, 0x4C, 0x46) + [Text.Encoding]::Latin1.GetBytes(" emuGBDS 0.6.1`0"))
    $MachO = [byte[]](@(0xCF, 0xFA, 0xED, 0xFE) + [Text.Encoding]::Latin1.GetBytes(" emuGBDS 0.6.1`0"))
    $LinuxZip = NewPackage "$Work\unix\emuGBDS-0.6.1-linux-x64.zip" @{ "emugbds.exe" = $null; "emugbds" = $Elf }
    $LinuxHash = & $Check -Package $LinuxZip -Write 6>$null
    Expect ($LinuxHash.Length -eq 64 -and (& $Check -Package $LinuxZip 6>$null) -ceq $LinuxHash) "a Linux ELF package passes and verifies"
    $MacZip = NewPackage "$Work\unix\emuGBDS-0.6.1-macos-arm64.zip" @{ "emugbds.exe" = $null; "emugbds" = $MachO }
    $MacHash = & $Check -Package $MacZip -Write 6>$null
    Expect ($MacHash.Length -eq 64 -and (& $Check -Package $MacZip 6>$null) -ceq $MacHash) "a macOS Mach-O package passes and verifies"
    $BadLinux = NewPackage "$Work\unix\bad-linux\emuGBDS-0.6.1-linux-x64.zip" @{ "emugbds.exe" = $null; "emugbds" = "MZ emuGBDS 0.6.1`0" }
    Refused "no Linux ELF program" "a Windows binary inside a Linux zip is refused" { & $Check -Package $BadLinux -Write }
    $BadMac = NewPackage "$Work\unix\bad-mac\emuGBDS-0.6.1-macos-arm64.zip" @{ "emugbds.exe" = $null; "emugbds" = $Elf }
    Refused "no macOS Mach-O program" "an ELF binary inside a macOS zip is refused" { & $Check -Package $BadMac -Write }

    # ---- limits. The sizes are what the zip's directory says, so that nothing big has to be made here ----
    New-Item -ItemType Directory "$Work\limit-zip" | Out-Null
    $Big = [IO.File]::Create("$Work\limit-zip\$Leaf"); $Big.SetLength(64MB + 1); $Big.Dispose()
    Refused "The package is too big" "limit: the zip itself" { & $Check -Package "$Work\limit-zip\$Leaf" -Write }
    foreach ($Bad in @("file", 1, (64MB + 1), "Too big: "), @("total", 5, 60MB, "Too big once unpacked"), @("lie", 1, 9999, "Shorter than the zip says")) {
        $Zip = NewPackage "$Work\limit-$($Bad[0])\$Leaf"
        $Raw = [IO.File]::ReadAllBytes($Zip)
        $Entries = [regex]::Matches([Text.Encoding]::Latin1.GetString($Raw), "PK\x01\x02") | Select-Object -First $Bad[1]
        foreach ($Entry in $Entries) { [BitConverter]::GetBytes([uint32]$Bad[2]).CopyTo($Raw, $Entry.Index + 24) }
        [IO.File]::WriteAllBytes($Zip, $Raw)
        Refused $Bad[3] "limit: $($Bad[0])" { & $Check -Package $Zip -Write }
    }

    # ---- a checkout that is not the commit ----
    $Zip = NewPackage "$Work\again\$Leaf"
    foreach ($Bad in "LICENSE", "new.txt") {
        Add-Content "$Repo\$Bad" "x"
        Refused $Bad "a checkout with a changed or new $Bad checks nothing" { & $Check -Package $Zip -Write }
        Refused "clean checkout" "and builds nothing" { & "$Repo\tools\build-release.ps1" }
        if ($Bad -eq "LICENSE") {
            foreach ($Flag in "assume-unchanged", "skip-worktree") {
                InRepo update-index "--$Flag" LICENSE
                Refused "LICENSE" "nor when git was told to look away ($Flag)" { & "$Repo\tools\build-release.ps1" }
                InRepo update-index "--no-$Flag" LICENSE
            }
            InRepo checkout -q -- LICENSE
        } else { Remove-Item "$Repo\$Bad" }
    }
    Refused "Missing static SDL3 library" "a release requires the static SDL3 library" { & "$Repo\tools\build-release.ps1" }
    Set-Content "$Repo\sdl3\lib\x64\SDL3-static.lib" "invalid"
    Refused "Invalid static SDL3 archive" "a DLL or invalid static library is refused" { & "$Repo\tools\build-release.ps1" }
    New-Item -ItemType Directory "$Repo\build" | Out-Null
    Copy-Item "$Repo\tools" "$Repo\build" -Recurse
    Refused "not a checkout of its own" "a copy inside a checkout has no commit" { & "$Repo\build\tools\check-package.ps1" -Package $Zip -Write }

    $Ci = Get-Content -Raw "$Tools\..\.github\workflows\ci.yml"
    $Setup = Get-Content -Raw "$Tools\setup-sdl3.ps1"
    Expect ($Ci.Contains("setup-sdl3.ps1") -and $Setup.Contains("SDL_SHARED=OFF") -and $Setup.Contains("SDL_STATIC=ON")) "CI builds static SDL3 with the shared library disabled"
    Expect ($Module.Contains("a1835e60125cce9a84ebc6f8cc45895b548d6d4303ff6a35567440b21d3d0fe8")) "SDL3 source archive is pinned"

} finally {
    $env:GIT_CONFIG_GLOBAL = $Git.GIT_CONFIG_GLOBAL; $env:GIT_CONFIG_SYSTEM = $Git.GIT_CONFIG_SYSTEM
    Remove-Item $Work -Recurse -Force -ErrorAction Ignore
}
if ($Failures -gt 0) { Write-Host "$Failures check(s) failed."; exit 1 }
Write-Host "Everything as it should be."
