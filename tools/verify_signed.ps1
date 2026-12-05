param(
    [Parameter(Mandatory)][string]$Unsigned,
    [Parameter(Mandatory)][string]$Signed,
    [Parameter(Mandatory)][string]$SignerSubject
)
$ErrorActionPreference = 'Stop'
$original = (Resolve-Path -LiteralPath $Unsigned).Path
$candidate = (Resolve-Path -LiteralPath $Signed).Path
if ((Get-AuthenticodeSignature -LiteralPath $original).Status -ne 'NotSigned') {
    throw 'Expected the unsigned installer from the build job.'
}
$signature = Get-AuthenticodeSignature -LiteralPath $candidate
if ($signature.Status -ne 'Valid' -or $signature.SignatureType -ne 'Authenticode' -or
    !$signature.TimeStamperCertificate -or $signature.SignerCertificate.Subject -cne $SignerSubject) {
    throw "Expected a valid timestamped Authenticode signature from the enrolled publisher. Windows reported $($signature.Status)."
}
# AppLocker hashes PE images using the Authenticode rules, which omit the signature.
$expected = (Get-AppLockerFileInformation -Path $original).Hash
$actual = (Get-AppLockerFileInformation -Path $candidate).Hash
if ($expected.HashType -ne 'SHA256' -or $actual.HashType -ne 'SHA256' -or
    !$expected.HashDataString -or $expected.HashDataString -ne $actual.HashDataString) {
    throw 'The signed PE image differs from the installer submitted for signing.'
}
$version = (Get-Item -LiteralPath $candidate).VersionInfo
if ($version.ProductName -ne 'Tempest 4000 VR' -or $version.FileVersion -ne '1.0.1.0') {
    throw 'Expected the Tempest 4000 VR v1.0.1 installer.'
}
Write-Output "Verified $($signature.SignerCertificate.Subject), timestamp and installer image."
