# Genera camara_fel.cat (catalogo firmado del driver) y camara_fel.cer (certificado publico).
# Necesita el Windows SDK (makecat.exe y signtool.exe). Solo hace falta repetirlo si cambia el .inf.
#
# Seguridad: el certificado se crea aqui, firma el catalogo y su CLAVE PRIVADA SE BORRA al terminar.
# En el PC de destino el .exe instala solo la parte publica (.cer) en "Raiz" y "Editores de confianza"
# (igual que hace Zadig/libwdi). Como la clave ya no existe, nadie puede firmar otra cosa con ese
# certificado; y solo sirve para firma de codigo (EKU codeSigning).
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$kit = Get-ChildItem "${env:ProgramFiles(x86)}\Windows Kits\10\bin\*\x64\makecat.exe" | Sort-Object FullName | Select-Object -Last 1
if (-not $kit) { throw "No se encuentra makecat.exe (Windows SDK)" }
$makecat = $kit.FullName
$signtool = Join-Path $kit.DirectoryName 'signtool.exe'

Push-Location $here
try {
    Remove-Item camara_fel.cat, camara_fel.cer, camara_fel.cdf -ErrorAction SilentlyContinue
    @"
[CatalogHeader]
Name=camara_fel.cat
ResultDir=.
PublicVersion=0x0000001
EncodingType=0x00010001
CATATTR1=0x10010001:OSAttr:2:6.1,2:6.2,2:6.3,2:10.0

[CatalogFiles]
<hash>camara_fel.inf=camara_fel.inf
"@ | Set-Content -Encoding ASCII camara_fel.cdf
    & $makecat -v camara_fel.cdf | Out-Null
    if ($LASTEXITCODE -ne 0 -or -not (Test-Path camara_fel.cat)) { throw "makecat fallo" }

    $cert = New-SelfSignedCertificate -Type CodeSigningCert -CertStoreLocation Cert:\CurrentUser\My `
        -Subject "CN=ReparadorV821 driver USB (certificado local)" -HashAlgorithm SHA256 `
        -KeyAlgorithm RSA -KeyLength 2048 -NotAfter (Get-Date).AddYears(30)
    try {
        & $signtool sign /q /fd SHA256 /sha1 $cert.Thumbprint /s My camara_fel.cat
        if ($LASTEXITCODE -ne 0) { throw "signtool fallo" }
        Export-Certificate -Cert $cert -FilePath camara_fel.cer -Type CERT | Out-Null
    }
    finally {
        # borra el certificado Y su clave privada
        Remove-Item ("Cert:\CurrentUser\My\" + $cert.Thumbprint) -DeleteKey
    }
    Remove-Item camara_fel.cdf
    Get-Item camara_fel.inf, camara_fel.cat, camara_fel.cer | Select-Object Name, Length
    "Certificado: " + $cert.Thumbprint
}
finally { Pop-Location }
