#requires -Version 7.4
# Shows that all three private keys for host/update-key.txt exist, open with their passphrases and are in the hands of
# whoever should have them, without bringing them together: each holder signs the same random question on their own PC.
# Do this before the first release, after every key change, and with the backup copies too. See docs/RELEASING.md.
#
#   Anywhere:      .\tools\prove-update-keys.ps1 -Ask -Folder <new folder>
#   Each holder:   .\tools\prove-update-keys.ps1 -Answer -Folder <folder> -KeyFile E:\keys\mine.pem
#   Anywhere:      .\tools\prove-update-keys.ps1 -Check -Folder <folder>
#
# An answer is worthless for updates: what is signed starts with other words than emugbds-update.txt.
# -PublicKeyFile and -Passphrase are for tests.
param(
    [Parameter(Mandatory, ParameterSetName = "Ask")][switch]$Ask,
    [Parameter(Mandatory, ParameterSetName = "Answer")][switch]$Answer,
    [Parameter(Mandatory, ParameterSetName = "Check")][switch]$Check,
    [Parameter(Mandatory)][string]$Folder,
    [Parameter(Mandatory, ParameterSetName = "Answer")][string]$KeyFile,
    [Parameter(ParameterSetName = "Answer")][securestring]$Passphrase,
    [string]$PublicKeyFile = ""
)
$ErrorActionPreference = "Stop"
Import-Module (Join-Path $PSScriptRoot "update-signing.psm1") -Force
if ($Passphrase -and $PublicKeyFile -eq "") { throw "-Passphrase is for tests." }
if ($PublicKeyFile -eq "") { $PublicKeyFile = Join-Path (Split-Path -Parent $PSScriptRoot) "host\update-key.txt" }
$PublicKeys = Read-TrustedKeys $PublicKeyFile
$KeysHash = Get-Sha256 ($Utf8.GetBytes((($PublicKeys | Sort-Object) -join "`n")))
$Folder = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Folder)
$QuestionFile = Join-Path $Folder "question.txt"
$Now = [DateTimeOffset]::UtcNow.ToUnixTimeSeconds()

if ($Ask) {
    if (Test-Path -LiteralPath $QuestionFile) { throw "There is a question in $Folder already. Use a new folder." }
    New-Item -ItemType Directory -Force $Folder | Out-Null
    $Random = [Convert]::ToHexString([Security.Cryptography.RandomNumberGenerator]::GetBytes(32)).ToLowerInvariant()
    [IO.File]::WriteAllText($QuestionFile, "emugbds-key-question 1`nkeys=$KeysHash`nasked=$Now`nrandom=$Random`n", $Utf8)
    Write-Host "asked: $QuestionFile"
    return
}
$Question = [IO.File]::ReadAllText($QuestionFile, $Utf8)
if ($Question -cnotmatch '\Aemugbds-key-question 1\nkeys=([0-9a-f]{64})\nasked=([1-9]\d{0,11})\nrandom=[0-9a-f]{64}\n\z') { throw "This is not a question from this script. Do not sign it." }
if ($Matches[1] -cne $KeysHash) { throw "The question is about other keys than those of this checkout." }
if ([Math]::Abs($Now - [long]$Matches[2]) -gt 30 * 86400) { throw "The question is over 30 days old. Ask again." }
$Bytes = $Utf8.GetBytes($Question)

if ($Answer) {
    $Made = New-Signature $Bytes (Resolve-PrivateKey $KeyFile) $PublicKeys $Passphrase
    $Out = Join-Path $Folder "$(Get-KeyId $Made.Public).answer"
    [IO.File]::WriteAllText($Out, $Made.Signature + "`n", $Utf8)
    Write-Host "answered: $Out"
    return
}
$Missing = foreach ($Key in $PublicKeys) {
    $File = Join-Path $Folder "$(Get-KeyId $Key).answer"
    $Signature = (Test-Path -LiteralPath $File) ? [IO.File]::ReadAllText($File).Trim() : ""
    $Good = $Signature -cmatch '\A[0-9a-f]{128}\z' -and (Test-Signature $Bytes $Signature $Key)
    Write-Host "$(Get-KeyId $Key): $($Good ? 'proven' : 'NOT proven')"
    if (-not $Good) { $Key }
}
if ($Missing) { throw "$(@($Missing).Count) of the three keys not proven. Do not release with these keys." }
Write-Host "All three private keys exist and open. Who holds them, and where, only you can check."
