#requires -Version 7.4
# Signs a made-up release with keys made for this run, the way docs/RELEASING.md says, and tries what must not work.
# Each signer has a folder of their own, and only files that would travel are copied between them.
$ErrorActionPreference = "Stop"
$Tools = Join-Path (Split-Path -Parent $PSScriptRoot) "tools"
$Work = Join-Path ([IO.Path]::GetTempPath()) "emugbds-signing-$([Guid]::NewGuid().ToString('N'))"
$Failures = 0
$Pass = ConvertTo-SecureString ([Guid]::NewGuid().ToString()) -AsPlainText -Force

function Expect([bool]$Good, [string]$What) {
    Write-Host "$($Good ? 'ok   ' : 'FAIL ') $What"
    if (-not $Good) { $script:Failures++ }
}
function Refused([string]$Words, [string]$What, [scriptblock]$Do) {
    $Said = ""
    try { & $Do 6>$null | Out-Null } catch { $Said = "$_" }
    $Good = $Said -ne "" -and $Said.Contains($Words)
    Expect $Good "$What$($Good ? '' : " (said: '$Said')")"
}
function NewPackage([string]$Path, [string[]]$Keys, [string[]]$Extra = @(), [string]$Mark = " UPDATE TEST", [hashtable]$Texts = @{}) {
    New-Item -ItemType Directory -Force (Split-Path -Parent $Path) | Out-Null
    $Name = [IO.Path]::GetFileNameWithoutExtension($Path)
    $Zip = [IO.Compression.ZipFile]::Open($Path, "Create")
    $Files = @(@("emugbds.exe", "MZ emuGBDS 0.6.1$Mark`0$($Keys -join ' ')`0"), @("SDL2.dll", "dll"), @("CHANGELOG.md", "# Changelog`n`n## 0.6.1`n`n- New`n  thing`n`n## 0.6.0`n- Old`n"))
    $Files = @($Files | Where-Object { -not $Texts.ContainsKey($_[0]) }) + @($Texts.Keys | ForEach-Object { , @($_, $Texts[$_]) })
    foreach ($File in $Files + @($Extra | ForEach-Object { , @($_, "extra") })) {
        $Writer = [IO.StreamWriter]::new($Zip.CreateEntry("$Name/$($File[0])").Open())
        $Writer.Write($File[1]); $Writer.Dispose()
    }
    $Zip.Dispose()
}

try {
    New-Item -ItemType Directory $Work | Out-Null
    $Public = @{}
    foreach ($Key in "a", "b", "c", "d", "e") { $Public[$Key] = & "$Tools\new-update-key.ps1" -KeyFile "$Work\$Key.pem" -Passphrase $Pass 6>$null }
    $Trusted = "$Work\trusted.txt"
    Set-Content $Trusted ($Public.a, $Public.b, $Public.c)
    $Zip = "emuGBDS-0.6.1-windows-x64.zip"
    $Hub = "$Work\build\$Zip"
    NewPackage $Hub ($Public.a, $Public.b, $Public.c)
    $Script = "$Tools\sign-release.ps1"
    # What arrives at a signer, and what goes back.
    function Hand([string]$To, [string]$From = "$Work\build") {
        Remove-Item "$Work\$To" -Recurse -Force -ErrorAction Ignore
        New-Item -ItemType Directory "$Work\$To" | Out-Null
        Copy-Item "$From\$Zip", "$From\emugbds-update.unsigned.txt" "$Work\$To"
    }
    function SignAs([string]$Key, [string]$At, [string]$Hash, [string]$Keys = $Trusted) {
        & $Script -Sign -Package "$Work\$At\$Zip" -Sha256 $Hash -KeyFile "$Work\$Key.pem" -PublicKeyFile $Keys -Passphrase $Pass 6>$null
    }

    # ---- as it should be ----
    $Hash = & $Script -Prepare -Package $Hub -PublicKeyFile $Trusted 6>$null
    Expect ($Hash -ceq (Get-FileHash $Hub).Hash.ToLowerInvariant()) "preparing says the package's hash"
    Expect (-not (Test-Path "$Work\build\emugbds-update.txt")) "and publishes nothing"
    foreach ($Key in "a", "b") { Hand "pc-$Key"; SignAs $Key "pc-$Key" $Hash }
    Copy-Item "$Work\pc-a\*.sig" "$Work\build"
    Refused "1 signature(s)" "one signer is not enough" { & $Script -Combine -Package $Hub -PublicKeyFile $Trusted }
    $One = Get-ChildItem "$Work\build\*.sig"
    Copy-Item $One ($One.FullName -replace '\.[0-9a-f]{16}\.sig$', '.ffffffffffffffff.sig')
    Refused "cannot count twice" "nor is one that signed twice" { & $Script -Combine -Package $Hub -PublicKeyFile $Trusted }
    Remove-Item "$Work\build\*.ffffffffffffffff.sig"
    Expect (-not (Test-Path "$Work\build\emugbds-update.txt")) "and nothing was written"
    Copy-Item "$Work\pc-b\*.sig" "$Work\build"
    & $Script -Combine -Package $Hub -PublicKeyFile $Trusted 6>$null
    & $Script -Verify -Package $Hub -PublicKeyFile $Trusted 6>$null
    $Signed = Get-Content -Raw "$Work\build\emugbds-update.txt"
    Expect ($Signed -cmatch "\nnote=- New thing\nsignature=[0-9a-f]{128} [0-9a-f]{128}\n\z") "two signers on two PCs make the update information"

    # ---- a build PC or a stick that lies ----
    Refused "not the package you were told about" "a signer with another hash stops" { SignAs c "pc-a" ("0" * 64) }
    foreach ($Change in @("version=0.6.1", "version=0.6.2"), @("note=- New", "note=- Old"), @("platform=windows-x64", "platform=windows-arm"), @("file=", "file=0"), @("note=", "more=x`nnote=")) {
        Hand "bent"
        $File = "$Work\bent\emugbds-update.unsigned.txt"
        [IO.File]::WriteAllText($File, [IO.File]::ReadAllText($File).Replace($Change[0], $Change[1]))
        Refused ($Change[0] -like "platform*" ? "not update information" : "Do not sign") "information with '$($Change[1] -replace "`n", '\n')' is not signed" { SignAs c "bent" $Hash }
    }
    Hand "bent"
    $File = "$Work\bent\emugbds-update.unsigned.txt"
    [IO.File]::WriteAllText($File, ([IO.File]::ReadAllText($File) -replace 'expires=\d+', 'expires=99999999999'))
    Refused "more than a year" "nor is one that is good for ever" { SignAs c "bent" $Hash }
    Hand "other"
    Remove-Item "$Work\other\$Zip"
    NewPackage "$Work\other\$Zip" ($Public.a, $Public.b, $Public.c) @("README.md")
    Refused "does not describe this package" "nor another package under the same information" { SignAs c "other" (Get-FileHash "$Work\other\$Zip").Hash }
    Refused "does not describe this package" "and the finished pair does not fit it" { Copy-Item "$Work\build\emugbds-update.txt" "$Work\other"; & $Script -Verify -Package "$Work\other\$Zip" -PublicKeyFile $Trusted }
    foreach ($Bad in @("evil.exe", "does not install"), @("sdl2.DLL", "Twice")) {
        NewPackage "$Work\bad-$($Bad[0])\$Zip" ($Public.a, $Public.b, $Public.c) @($Bad[0])
        Refused $Bad[1] "a package with $($Bad[0]) is stopped" { & $Script -Prepare -Package "$Work\bad-$($Bad[0])\$Zip" -PublicKeyFile $Trusted }
    }

    # ---- what the updater would refuse ----
    foreach ($Bad in @("empty", @{ "a.dll" = "" }, "Empty"), @("name", @{ (("a" * 77) + ".dll") = "x" }, "does not install"),
        @("count", (1..62 | ForEach-Object { $All = @{} } { $All["f$_.dll"] = "x" } { $All }), "More than the 64 files"),
        @("text", @{ "CHANGELOG.md" = "## 0.6.1`n- $('x' * 64KB)" }, "shorten the changelog"),
        @("text in signatures", @{ "CHANGELOG.md" = "## 0.6.1`n- $('x' * (64KB - 1100))" }, "shorten the changelog")) {
        NewPackage "$Work\limit-$($Bad[0])\$Zip" ($Public.a, $Public.b, $Public.c) @() " UPDATE TEST" $Bad[1]
        Refused $Bad[2] "limit: $($Bad[0])" { & $Script -Prepare -Package "$Work\limit-$($Bad[0])\$Zip" -PublicKeyFile $Trusted }
    }
    NewPackage "$Work\limit-most\$Zip" ($Public.a, $Public.b, $Public.c) @(1..61 | ForEach-Object { "f$_.dll" })
    & $Script -Prepare -Package "$Work\limit-most\$Zip" -PublicKeyFile $Trusted 6>$null | Out-Null
    Expect $true "64 files are not too many"
    New-Item -ItemType Directory "$Work\limit-zip" | Out-Null
    $Big = [IO.File]::Create("$Work\limit-zip\$Zip"); $Big.SetLength(64MB + 1); $Big.Dispose()
    Refused "The package is too big" "limit: the zip itself" { & $Script -Prepare -Package "$Work\limit-zip\$Zip" -PublicKeyFile $Trusted }
    # The sizes are what the zip's directory says, so that nothing big has to be made here.
    foreach ($Bad in @("file", 1, (64MB + 1), "Too big for the updater: emugbds.exe"), @("total", 5, 60MB, "Too big for the updater once unpacked"), @("lie", 1, 9999, "Shorter than the zip says")) {
        $At = "$Work\limit-$($Bad[0])\$Zip"
        NewPackage $At ($Public.a, $Public.b, $Public.c) @("a.dll", "b.dll")
        $Raw = [IO.File]::ReadAllBytes($At)
        $Entries = [regex]::Matches([Text.Encoding]::Latin1.GetString($Raw), "PK\x01\x02") | Select-Object -First $Bad[1]
        foreach ($Entry in $Entries) { [BitConverter]::GetBytes([uint32]$Bad[2]).CopyTo($Raw, $Entry.Index + 24) }
        [IO.File]::WriteAllBytes($At, $Raw)
        Refused $Bad[3] "limit: $($Bad[0])" { & $Script -Prepare -Package $At -PublicKeyFile $Trusted }
    }

    NewPackage "$Work\bad-keys\$Zip" ($Public.a, $Public.b, $Public.d)
    Refused "built with other keys" "so is a program that trusts another key" { & $Script -Prepare -Package "$Work\bad-keys\$Zip" -PublicKeyFile $Trusted }
    NewPackage "$Work\bad-real\$Zip" ($Public.a, $Public.b, $Public.c) @() ""
    Refused "a test build" "tests cannot sign a real program" { & $Script -Prepare -Package "$Work\bad-real\$Zip" -PublicKeyFile $Trusted }
    Refused "does not belong" "a stranger's key does not sign" { SignAs d "pc-a" $Hash }
    $Digit = $Signed.IndexOf("signature=") + 20
    [IO.File]::WriteAllText("$Work\build\emugbds-update.txt", $Signed.Remove($Digit, 1).Insert($Digit, ($Signed[$Digit] -eq '0' ? '1' : '0')))
    Refused "not from a key in use, or not for this package" "a damaged signature is noticed before publishing" { & $Script -Verify -Package $Hub -PublicKeyFile $Trusted }

    # ---- key lists ----
    foreach ($Bad in @(@($Public.a, $Public.b), "three distinct"), @(@($Public.a, $Public.b, $Public.a), "three distinct"), @(@($Public.a, $Public.b, $Public.c, $Public.d), "three distinct"),
        @(@($Public.a, $Public.b, $Public.c, "abc"), "not a public key"), @(@($Public.a, $Public.b, ("1" * 128)), "not a point")) {
        Set-Content "$Work\bad.txt" $Bad[0]
        Refused $Bad[1] "a list of $($Bad[0].Count) keys: $($Bad[1])" { & $Script -Prepare -Package $Hub -PublicKeyFile "$Work\bad.txt" }
    }

    # ---- a key is replaced: b was stolen, d is new ----
    $Later = "$Work\later.txt"
    Set-Content $Later ($Public.a, $Public.c, $Public.d)
    $New = "$Work\new\$Zip"
    NewPackage $New ($Public.a, $Public.c, $Public.d)
    $Old = "trusted 0.6.0 $($Public.a) $($Public.b) $($Public.c)"
    $Now = "trusted 0.6.1 $($Public.a) $($Public.c) $($Public.d)"
    foreach ($Bad in @(@($Old, "retired $($Public.b)"), "last 'trusted' line"), @(@($Old, $Now), "add a 'retired' line"), @(@($Old, $Now, "retired $($Public.b)", "retired $($Public.a)"), "retired key is trusted again"), @(@("nonsense"), "cannot read")) {
        Set-Content "$Later.history" $Bad[0]
        Refused $Bad[1] "history: $($Bad[1])" { & $Script -Prepare -Package $New -PublicKeyFile $Later }
    }
    Set-Content "$Later.history" ("# comment", $Old, $Now, "retired $($Public.b)")
    $Hash = & $Script -Prepare -Package $New -PublicKeyFile $Later 6>$null
    foreach ($Key in "a", "d") { Hand "pc-$Key" "$Work\new"; SignAs $Key "pc-$Key" $Hash $Later; Copy-Item "$Work\pc-$Key\*.sig" "$Work\new" }
    Refused "Copies with the keys since 0.6.0 would refuse this" "a release that installed copies would refuse is not let out" { & $Script -Combine -Package $New -PublicKeyFile $Later }
    Hand "pc-c" "$Work\new"; SignAs c "pc-c" $Hash $Later; Copy-Item "$Work\pc-c\*.sig" "$Work\new"
    & $Script -Combine -Package $New -PublicKeyFile $Later 6>$null
    Expect ((Get-Content -Raw "$Work\new\emugbds-update.txt") -cmatch "signature=\S{128} \S{128} \S{128}\n\z") "with a third signature both sides accept it"

    # ---- proof that the keys are there ----
    $Prove = "$Tools\prove-update-keys.ps1"
    & $Prove -Ask -Folder "$Work\proof" -PublicKeyFile $Trusted 6>$null
    foreach ($Key in "a", "b") { & $Prove -Answer -Folder "$Work\proof" -KeyFile "$Work\$Key.pem" -PublicKeyFile $Trusted -Passphrase $Pass 6>$null }
    Refused "1 of the three keys not proven" "a key that nobody has shown is missed" { & $Prove -Check -Folder "$Work\proof" -PublicKeyFile $Trusted }
    Refused "does not belong" "a stranger cannot answer" { & $Prove -Answer -Folder "$Work\proof" -KeyFile "$Work\d.pem" -PublicKeyFile $Trusted -Passphrase $Pass }
    Refused "" "nor can a wrong passphrase" { & $Prove -Answer -Folder "$Work\proof" -KeyFile "$Work\c.pem" -PublicKeyFile $Trusted -Passphrase (ConvertTo-SecureString "wrong wrong wrong" -AsPlainText -Force) }
    Expect (@(Get-ChildItem "$Work\proof\*.answer").Count -eq 2) "and neither leaves an answer"
    & $Prove -Answer -Folder "$Work\proof" -KeyFile "$Work\c.pem" -PublicKeyFile $Trusted -Passphrase $Pass 6>$null
    & $Prove -Check -Folder "$Work\proof" -PublicKeyFile $Trusted 6>$null
    Expect $true "three answers prove three keys"
    Refused "other keys" "a question about other keys is not answered" { & $Prove -Answer -Folder "$Work\proof" -KeyFile "$Work\a.pem" -PublicKeyFile $Later -Passphrase $Pass }
    & $Prove -Ask -Folder "$Work\again" -PublicKeyFile $Trusted 6>$null
    Copy-Item "$Work\proof\*.answer" "$Work\again"
    Refused "3 of the three" "old answers do not fit a new question" { & $Prove -Check -Folder "$Work\again" -PublicKeyFile $Trusted }
    Copy-Item "$Work\build\emugbds-update.unsigned.txt" "$Work\again\question.txt" -Force
    Refused "Do not sign it" "update information does not pass as a question" { & $Prove -Answer -Folder "$Work\again" -KeyFile "$Work\a.pem" -PublicKeyFile $Trusted -Passphrase $Pass }

    # ---- without -PublicKeyFile it is a real release ----
    Refused "are for tests" "a passphrase cannot be passed for a real release" { & $Script -Sign -Package $Hub -Sha256 $Hash -KeyFile "$Work\a.pem" -Passphrase $Pass }

    # The real way, in a repository made for this run. Only the prompts and the network are stand-ins.
    $env:GIT_CONFIG_GLOBAL = $env:GIT_CONFIG_SYSTEM = "NUL"
    $Repo = "$Work\repo"
    function InRepo { $Said = & git.exe -C $Repo -c user.name=Test -c user.email=test@example.invalid @args 2>&1; if ($LASTEXITCODE -ne 0) { throw "git ${args}: $Said" }; $Said }
    New-Item -ItemType Directory "$Repo\tools", "$Repo\host\third_party\imgui", "$Repo\sdl\lib\x64" | Out-Null
    Copy-Item "$Tools\sign-release.ps1", "$Tools\build-release.ps1" "$Repo\tools"
    $Module = Get-Content -Raw "$Tools\update-signing.psm1"
    $Pins = [regex]::Matches($Module, '"(SDL2\.\w+)" = "([0-9a-f]{64})"')
    $DllHash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData([Text.Encoding]::ASCII.GetBytes("dll"))).ToLowerInvariant()
    Set-Content "$Repo\tools\update-signing.psm1" $Module.Replace($Pins[0].Groups[2].Value, $DllHash) -NoNewline
    Set-Content "$Repo\host\update-key.txt" ($Public.a, $Public.b, $Public.c)
    Set-Content "$Repo\host\update-key-history.txt" "trusted 0.6.1 $($Public.a) $($Public.b) $($Public.c)"
    Set-Content "$Repo\.gitignore" "*.dll", "*.lib"
    $Texts = @{ "README.md" = "Read`nme`n"; "PRIVACY.md" = "Private`n"; "LICENSE" = "MIT`n"; "THIRD_PARTY_NOTICES.md" = "Thanks`n"; "CHANGELOG.md" = "## 0.6.1`n- New`n" }
    foreach ($Text in $Texts.Keys) { [IO.File]::WriteAllText("$Repo\$Text", $Texts[$Text].Replace("`n", "`r`n")) } # the package has other line ends
    $Texts += @{ "licenses/imgui-LICENSE.txt" = "imgui`n"; "licenses/SDL2-LICENSE.txt" = "zlib`n" }
    [IO.File]::WriteAllText("$Repo\host\third_party\imgui\LICENSE.txt", "imgui`n")
    [IO.File]::WriteAllText("$Repo\sdl\LICENSE.txt", "zlib`n")
    InRepo init -q; InRepo add -A; InRepo commit -q -m "Release"
    $Commit = InRepo rev-parse HEAD

    $Script = "$Repo\tools\sign-release.ps1"
    $Real = "$Work\real\$Zip"
    $Keys = $Public.a, $Public.b, $Public.c
    NewPackage $Real $Keys @() "" $Texts
    $global:Pass = $Pass
    function global:Read-Host([string]$Prompt, [switch]$AsSecureString) { $AsSecureString ? $global:Pass.Copy() : "0.6.1" }
    function global:Invoke-WebRequest { $global:Answer }
    $Hash = & $Script -Prepare -Package $Real 6>$null
    Expect ((Get-Content -Raw "$Work\real\emugbds-update.unsigned.txt") -cmatch "\ncommit=$Commit\n") "a real release names its commit"
    foreach ($Key in "a", "b") { & $Script -Sign -Package $Real -Sha256 $Hash -KeyFile "$Work\$Key.pem" 6>$null }
    & $Script -Combine -Package $Real 6>$null

    # ---- what is published already ----
    $Issued = [long][regex]::Match((Get-Content -Raw "$Work\real\emugbds-update.txt"), "issued=(\d+)").Groups[1].Value
    function Online([int]$Status, [long]$At) { $global:Answer = [pscustomobject]@{ StatusCode = $Status; Content = [Text.Encoding]::UTF8.GetBytes("emugbds-update 1`nplatform=windows-x64`nversion=0.6.0`nissued=$At`nexpires=99999999999`n") } }
    Online 404 0
    Refused "add -FirstRelease" "nothing published has to be confirmed" { & $Script -Verify -Package $Real }
    & $Script -Verify -Package $Real -FirstRelease 6>$null
    Expect $true "the first release"
    $Kept = "$Work\kept.txt"
    foreach ($Late in 1, 0) {
        Online 200 ($Issued + $Late)
        [IO.File]::WriteAllBytes($Kept, $Answer.Content)
        if ($Late) {
            Refused "issued before what is published" "information older than what is published is stopped" { & $Script -Verify -Package $Real }
            Online 404 0
            Refused "issued before what is published" "and older than what was taken down" { & $Script -Verify -Package $Real -Published $Kept }
            Online 200 ($Issued - 1)
            Refused "issued before what is published" "even if something older is published" { & $Script -Verify -Package $Real -Published $Kept }
        } else {
            & $Script -Verify -Package $Real 6>$null
            Expect $true "the same date is good, as it is for installed copies"
            Refused "not the first release" "a second first release is stopped" { & $Script -Verify -Package $Real -FirstRelease }
        }
    }
    Refused "nothing was ever published" "-FirstRelease and -Published contradict each other" { & $Script -Verify -Package $Real -FirstRelease -Published $Kept }
    Online 503 0
    Refused "answered 503" "a server error is not a first release" { & $Script -Verify -Package $Real -FirstRelease }
    $global:Answer = [pscustomobject]@{ StatusCode = 200; Content = "<html>" }
    Refused "cannot be read" "nor is some other page the published information" { & $Script -Verify -Package $Real }

    # ---- a package that is not from this checkout ----
    foreach ($Bad in @("README.md", "evil", "README.md in the package is not"), @("licenses/SDL2-LICENSE.txt", "evil", "SDL2-LICENSE.txt in the package is not"),
        @("SDL2.dll", "evil", "SDL project's own"), @("extra.dll", "x", "Nothing here says what extra.dll"), @("PRIVACY.md", $null, "has no PRIVACY.md")) {
        $Bent = $Texts.Clone()
        if ($null -eq $Bad[1]) { $Bent.Remove($Bad[0]) } else { $Bent[$Bad[0]] = $Bad[1] }
        $At = "$Work\bent-$($Bad[0] -replace '/', '-')\$Zip"
        NewPackage $At $Keys @() "" $Bent
        Refused $Bad[2] "a package with another $($Bad[0]) is stopped" { & $Script -Prepare -Package $At }
    }
    NewPackage "$Work\bent-test\$Zip" $Keys @() " UPDATE TEST" $Texts
    Refused "a test build" "a test build is no release" { & $Script -Prepare -Package "$Work\bent-test\$Zip" }

    # ---- a checkout that is not the commit ----
    foreach ($Bad in "README.md", "new.txt") {
        Add-Content "$Repo\$Bad" "x"
        Refused $Bad "a checkout with a changed or new $Bad prepares nothing" { & $Script -Prepare -Package $Real }
        Refused "clean checkout" "and builds nothing" { & "$Repo\tools\build-release.ps1" }
        if ($Bad -eq "README.md") {
            InRepo update-index --assume-unchanged README.md
            Refused "README.md" "nor when git was told to look away" { & $Script -Prepare -Package $Real }
            InRepo update-index --no-assume-unchanged README.md
            InRepo checkout -q -- README.md
        } else { Remove-Item "$Repo\$Bad" }
    }
    Set-Content "$Repo\sdl\SDL2.dll" "evil"
    Refused "not from the SDL2 archive" "a build with another SDL2.dll does not start" { & "$Repo\tools\build-release.ps1" }
    New-Item -ItemType Directory "$Repo\copy" | Out-Null
    Copy-Item "$Repo\tools", "$Repo\host" "$Repo\copy" -Recurse
    Refused "not a checkout of its own" "a copy inside a checkout has no commit" { & "$Repo\copy\tools\sign-release.ps1" -Prepare -Package $Real }
    Remove-Item "$Repo\copy" -Recurse
    InRepo commit -q --allow-empty -m "Later"
    Refused "prepared from commit $Commit" "a signer at another commit stops" { & $Script -Sign -Package $Real -Sha256 $Hash -KeyFile "$Work\c.pem" }

    # The hashes of SDL2's files belong to the archive that CI downloads.
    $Ci = Get-Content -Raw "$Tools\..\.github\workflows\ci.yml"
    Expect ($Pins.Count -eq 2 -and $Ci.Contains("SDL2-devel-2.32.10-VC.zip") -and $Ci.Contains("af347939395a58b365846aaea27391e69f9ec9d4dd650d6ac40802159b418a6e")) "CI uses the SDL2 archive that the hashes are from"
    foreach ($Pin in $Pins) {
        $File = Get-Item "$Tools\..\sdl\$($Pin.Groups[1].Value)", "$Tools\..\sdl\lib\x64\$($Pin.Groups[1].Value)" -ErrorAction Ignore | Select-Object -First 1
        if ($File) { Expect ((Get-FileHash $File).Hash -eq $Pin.Groups[2].Value) "$($File.Name) here is from that archive" }
    }
} finally {
    Remove-Item $Work -Recurse -Force -ErrorAction Ignore
}
if ($Failures -gt 0) { Write-Host "$Failures check(s) failed."; exit 1 }
Write-Host "Everything as it should be."
