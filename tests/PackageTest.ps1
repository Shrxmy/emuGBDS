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
            $Writer = [IO.StreamWriter]::new($Zip.CreateEntry($Entry[0]).Open())
            $Writer.Write($Entry[1]); $Writer.Dispose()
        }
    } finally { $Zip.Dispose() }
    return $Path
}

$Git = @{ GIT_CONFIG_GLOBAL = $env:GIT_CONFIG_GLOBAL; GIT_CONFIG_SYSTEM = $env:GIT_CONFIG_SYSTEM }
try {
    $env:GIT_CONFIG_GLOBAL = $env:GIT_CONFIG_SYSTEM = "NUL"
    $Repo = "$Work\repo"
    function InRepo { $Said = & git.exe -C $Repo -c user.name=Test -c user.email=test@example.invalid @args 2>&1; if ($LASTEXITCODE -ne 0) { throw "git ${args}: $Said" }; $Said }
    New-Item -ItemType Directory "$Repo\tools", "$Repo\host\third_party\imgui", "$Repo\sdl\lib\x64" | Out-Null
    Copy-Item "$Tools\check-package.ps1", "$Tools\build-release.ps1" "$Repo\tools"
    $Module = Get-Content -Raw "$Tools\release.psm1"
    $Pins = [regex]::Matches($Module, '"(SDL2\.\w+)" = "([0-9a-f]{64})"')
    $DllHash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData([Text.Encoding]::ASCII.GetBytes("dll"))).ToLowerInvariant()
    Set-Content "$Repo\tools\release.psm1" $Module.Replace($Pins[0].Groups[2].Value, $DllHash) -NoNewline
    Set-Content "$Repo\CMakeLists.txt" "project(emuGBDS VERSION 0.6.1 LANGUAGES C CXX)"
    Set-Content "$Repo\.gitignore" "*.dll", "*.lib", "/build/"
    $Inside = @{ "README.md" = "Read`nme`n"; "PRIVACY.md" = "Private`n"; "LICENSE" = "MIT`n"; "THIRD_PARTY_NOTICES.md" = "Thanks`n"; "CHANGELOG.md" = "# Changelog`n`n## 0.6.1`n- New`n" }
    foreach ($Text in $Inside.Keys) { [IO.File]::WriteAllText("$Repo\$Text", $Inside[$Text].Replace("`n", "`r`n")) } # the package has other line ends
    $Inside += @{ "licenses/imgui-LICENSE.txt" = "imgui`n"; "licenses/SDL2-LICENSE.txt" = "zlib`n"; "emugbds.exe" = "MZ emuGBDS 0.6.1`0"; "SDL2.dll" = "dll" }
    [IO.File]::WriteAllText("$Repo\host\third_party\imgui\LICENSE.txt", "imgui`n")
    [IO.File]::WriteAllText("$Repo\sdl\LICENSE.txt", "zlib`n")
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
        @("Does not belong in the package: extra.dll", @{ "extra.dll" = "x" }),
        @("Does not belong in the package: Game.sav", @{ "Game.sav" = "x" }),
        @("Does not belong in the package: emugbds-update.txt", @{ "emugbds-update.txt" = "x" }),
        @("Does not belong in the package: licenses/evil.exe", @{ "licenses/evil.exe" = "x" }),
        @("Outside the package's folder: README.md", @{}, "README.md"),
        @("Outside the package's folder: ../evil.exe", @{}, "../evil.exe"),
        @("Does not belong in the package: ../evil.exe", @{}, "$Folder/../evil.exe"),
        @("Does not belong in the package: sub/", @{}, "$Folder/sub/"),
        @("Twice in the package", @{}, "$Folder/sdl2.DLL"),
        @("The package has no PRIVACY.md", @{ "PRIVACY.md" = $null }),
        @("The package has no licenses/SDL2-LICENSE.txt", @{ "licenses/SDL2-LICENSE.txt" = $null }),
        @("The package has no emugbds.exe", @{ "emugbds.exe" = $null }),
        @("Empty: LICENSE", @{ "LICENSE" = "" }),
        @("README.md in the package is not", @{ "README.md" = "evil" }),
        @("SDL2-LICENSE.txt in the package is not", @{ "licenses/SDL2-LICENSE.txt" = "evil" }),
        @("SDL project's own", @{ "SDL2.dll" = "evil" }),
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
    Refused "no section '## 0.6.1-beta.1'" "a prerelease without its changelog" { & $Check -Package $Zip -Write }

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
    foreach ($Bad in "README.md", "new.txt") {
        Add-Content "$Repo\$Bad" "x"
        Refused $Bad "a checkout with a changed or new $Bad checks nothing" { & $Check -Package $Zip -Write }
        Refused "clean checkout" "and builds nothing" { & "$Repo\tools\build-release.ps1" }
        if ($Bad -eq "README.md") {
            foreach ($Flag in "assume-unchanged", "skip-worktree") {
                InRepo update-index "--$Flag" README.md
                Refused "README.md" "nor when git was told to look away ($Flag)" { & "$Repo\tools\build-release.ps1" }
                InRepo update-index "--no-$Flag" README.md
            }
            InRepo checkout -q -- README.md
        } else { Remove-Item "$Repo\$Bad" }
    }
    foreach ($File in "sdl\SDL2.dll", "sdl\lib\x64\SDL2.lib") {
        Set-Content "$Repo\sdl\SDL2.dll" "dll" -NoNewline
        Set-Content "$Repo\$File" "evil"
        Refused "$File is not from the SDL2 archive" "a build with another $File does not start" { & "$Repo\tools\build-release.ps1" }
    }
    New-Item -ItemType Directory "$Repo\build" | Out-Null
    Copy-Item "$Repo\tools" "$Repo\build" -Recurse
    Refused "not a checkout of its own" "a copy inside a checkout has no commit" { & "$Repo\build\tools\check-package.ps1" -Package $Zip -Write }

    # The hashes of SDL2's files belong to the archive that CI downloads.
    $Ci = Get-Content -Raw "$Tools\..\.github\workflows\ci.yml"
    Expect ($Pins.Count -eq 2 -and $Ci.Contains("SDL2-devel-2.32.10-VC.zip") -and $Ci.Contains("af347939395a58b365846aaea27391e69f9ec9d4dd650d6ac40802159b418a6e")) "CI uses the SDL2 archive that the hashes are from"
    foreach ($Pin in $Pins) {
        $File = Get-Item "$Tools\..\sdl\$($Pin.Groups[1].Value)", "$Tools\..\sdl\lib\x64\$($Pin.Groups[1].Value)" -ErrorAction Ignore | Select-Object -First 1
        if ($File) { Expect ((Get-FileHash $File).Hash -eq $Pin.Groups[2].Value) "$($File.Name) here is from that archive" }
    }
} finally {
    $env:GIT_CONFIG_GLOBAL = $Git.GIT_CONFIG_GLOBAL; $env:GIT_CONFIG_SYSTEM = $Git.GIT_CONFIG_SYSTEM
    Remove-Item $Work -Recurse -Force -ErrorAction Ignore
}
if ($Failures -gt 0) { Write-Host "$Failures check(s) failed."; exit 1 }
Write-Host "Everything as it should be."
