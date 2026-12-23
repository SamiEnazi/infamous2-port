# Who signed a program of ours? (dot-sourced by tools\make_release_zip.ps1 and .github\workflows\programs.yml)
#   $s = Get-ReleaseSignature <file> [-Publisher "SignPath Foundation"]
# $s.State: "signed"    Windows accepts the signature, its certificate's name is exactly $Publisher, and it has a timestamp
#                       (without one it ends with the certificate)
#           "unsigned"  no signature at all
#           "refused"   any other signature: broken, not trusted (SignPath's test certificate), or someone else's
# $s.Text says it in words.
function Get-ReleaseSignature([Parameter(Mandatory = $true)][string]$Path, [string]$Publisher = "SignPath Foundation") {
    $full = (Resolve-Path -LiteralPath $Path).Path
    $name = Split-Path -Leaf $full
    $sig = Get-AuthenticodeSignature -LiteralPath $full
    $by = if ($sig.SignerCertificate) { $sig.SignerCertificate.GetNameInfo([Security.Cryptography.X509Certificates.X509NameType]::SimpleName, $false) } else { "" }
    $state = "refused"
    if ($sig.Status -eq "NotSigned") { $state = "unsigned"; $text = "$name is not signed" }
    elseif ($sig.Status -ne "Valid") { $text = "$name has a signature Windows does not accept ($($sig.Status)$(if ($by) { ", by '$by'" }))" }
    elseif ($by -cne $Publisher) { $text = "$name is signed by '$by', not by '$Publisher'" }
    elseif (-not $sig.TimeStamperCertificate) { $text = "$name is signed by '$by' but has no timestamp: the signature would end with the certificate" }
    else { $state = "signed"; $text = "$name is signed by '$by', with a timestamp" }
    [pscustomobject]@{ State = $state; By = $by; Text = $text }
}
