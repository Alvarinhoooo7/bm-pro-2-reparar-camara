# Arma la carpeta y el ZIP para compartir (version simple, ver build.ps1 -Publico).
# Uso: powershell -File empaquetar.ps1 [-Destino C:\Users\...\Documents]
#  1. compila ReparadorCamara.exe (-Publico)
#  2. saca capturas de cada pantalla (--demo) para el instructivo
#  3. convierte instrucciones.html a PDF con Edge
#  4. copia exe + PDF + licencias a "<Destino>\Reparador de camaras BM Pro 2\" y crea el .zip
param([string]$Destino = [Environment]::GetFolderPath('MyDocuments'))
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$tool = Split-Path -Parent $here
$root = Split-Path -Parent $tool
$name = "Reparador de camaras BM Pro 2"

& "$tool\build.ps1" -Publico | Out-Null
$exe = "$tool\ReparadorCamara.exe"

& powershell -NoProfile -ExecutionPolicy Bypass -File "$here\capturas.ps1" -Exe $exe -OutDir "$here\capturas"

$edge = "${env:ProgramFiles(x86)}\Microsoft\Edge\Application\msedge.exe"
if (-not (Test-Path $edge)) { $edge = "$env:ProgramFiles\Microsoft\Edge\Application\msedge.exe" }
$pdf = "$here\instrucciones.pdf"
Remove-Item $pdf -ErrorAction SilentlyContinue
$url = "file:///" + ("$here\instrucciones.html" -replace '\\', '/')
$p = Start-Process $edge -ArgumentList "--headless", "--disable-gpu", "--no-pdf-header-footer", "--print-to-pdf=`"$pdf`"", "`"$url`"" -PassThru -Wait
for ($i = 0; $i -lt 30 -and -not (Test-Path $pdf); $i++) { Start-Sleep 1 }
if (-not (Test-Path $pdf)) { throw "No se genero el PDF" }

$out = Join-Path $Destino $name
if (Test-Path $out) { Remove-Item $out -Recurse -Force }
New-Item -ItemType Directory "$out\licencias" | Out-Null
Copy-Item $exe "$out\$name.exe"
Copy-Item $pdf "$out\LEEME - Instrucciones.pdf"
Copy-Item "$here\licencias.txt" "$out\licencias\licencias.txt"
Copy-Item "$root\vendor\platform-tools\NOTICE.txt" "$out\licencias\adb_NOTICE.txt"
$zip = "$out.zip"
Remove-Item $zip -ErrorAction SilentlyContinue
Compress-Archive -Path "$out\*" -DestinationPath $zip
Get-ChildItem $out -Recurse | Select-Object FullName, Length
Get-Item $zip | Select-Object FullName, Length
