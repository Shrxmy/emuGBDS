#requires -Version 7.4
# Makes one of the three key pairs that sign updates. Each holder runs this on their own PC. The private key is written
# encrypted, outside the repository; the public one is printed for host/update-key.txt. With two of the three lost no installed
# copy can be updated any more, and whoever has two can update all of them. See docs/RELEASING.md.
#
#   .\tools\new-update-key.ps1 -KeyFile E:\keys\emugbds-update.pem
param(
    [Parameter(Mandatory)][string]$KeyFile,
    [securestring]$Passphrase
)
$ErrorActionPreference = "Stop"
$Repo = Split-Path -Parent $PSScriptRoot
$KeyFile = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($KeyFile)
if ($KeyFile.StartsWith($Repo + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) {
    throw "Keep the private key outside the repository."
}
if (Test-Path -LiteralPath $KeyFile) { throw "$KeyFile exists already. It is not overwritten." }
if ($null -eq $Passphrase) {
    $Passphrase = Read-Host "Passphrase for the new key" -AsSecureString
    $Again = Read-Host "Once more" -AsSecureString
    if ((ConvertFrom-SecureString $Passphrase -AsPlainText) -cne (ConvertFrom-SecureString $Again -AsPlainText)) { throw "They differ." }
}
if ($Passphrase.Length -lt 12) { throw "Use at least 12 characters." }

$Key = [Security.Cryptography.ECDsa]::Create([Security.Cryptography.ECCurve]::CreateFromFriendlyName("nistP256"))
try {
    $Protection = [Security.Cryptography.PbeParameters]::new([Security.Cryptography.PbeEncryptionAlgorithm]::Aes256Cbc,
        [Security.Cryptography.HashAlgorithmName]::SHA256, 600000)
    $Password = (ConvertFrom-SecureString $Passphrase -AsPlainText).ToCharArray()
    [IO.File]::WriteAllText($KeyFile, $Key.ExportEncryptedPkcs8PrivateKeyPem($Password, $Protection) + "`n")
    $Public = $Key.ExportParameters($false)
    $Hex = [Convert]::ToHexString($Public.Q.X + $Public.Q.Y).ToLowerInvariant()
} finally {
    $Key.Dispose()
    if ($Password) { [Array]::Clear($Password, 0, $Password.Length) }
}
Write-Host "Private key: $KeyFile (encrypted; keep a second copy somewhere safe)"
Write-Host "Public key, the line for host/update-key.txt:"
Write-Output $Hex
