# Compila ReparadorV821.exe (un solo archivo, todo embebido) con el csc de .NET Framework 4.x
# (viene con Windows, no hay que instalar nada). Uso:
#   powershell -File build.ps1 [-Out nombre.exe]            version completa (uso propio, con Zadig y modo prueba)
#   powershell -File build.ps1 -Publico [-Out nombre.exe]   version simple para compartir (ReparadorCamara.exe):
#        un solo boton, instrucciones paso a paso, driver FEL automatico (sin Zadig), sin modo prueba
# Necesita, relativo a la raiz del repo (no se suben a GitHub, ver README):
#   firmware\v0.1.5_extraido\   boot.fex amp_rv0.fex rootfs_nor.fex usr.fex env.fex
#                               uboot_ref.bin (particion uboot de la placa de prueba; ver Fw.UBOOT en Program.cs)
#   vendor\xfel-windows-v1.4.0\ xfel.exe libusb-1.0.dll Drivers\zadig-2.9.exe
#   vendor\platform-tools\      adb.exe AdbWinApi.dll AdbWinUsbApi.dll
#   herramienta\afx\afx         compilado con zig (ver README, seccion afx)
#   herramienta\driver_fel\     camara_fel.inf/.cat/.cer (el .cat y .cer los genera crear_driver.ps1)
param([string]$Out = "", [switch]$Publico)
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = Split-Path -Parent $here
$fw   = "$root\firmware\v0.1.5_extraido"
$xf   = "$root\vendor\xfel-windows-v1.4.0"
$pt   = "$root\vendor\platform-tools"
$drv  = "$here\driver_fel"
$csc  = "$env:windir\Microsoft.NET\Framework64\v4.0.30319\csc.exe"
if (-not $Out) { $Out = if ($Publico) { "ReparadorCamara.exe" } else { "ReparadorV821.exe" } }

$files = @(
  "$xf\xfel.exe,xfel.exe",
  "$xf\libusb-1.0.dll,libusb-1.0.dll",
  "$fw\boot.fex,boot.fex",
  "$fw\amp_rv0.fex,amp_rv0.fex",
  "$fw\rootfs_nor.fex,rootfs_nor.fex",
  "$fw\usr.fex,usr.fex",
  "$fw\env.fex,env.fex",
  "$fw\uboot_ref.bin,uboot_ref.bin",
  "$pt\adb.exe,adb.exe",
  "$pt\AdbWinApi.dll,AdbWinApi.dll",
  "$pt\AdbWinUsbApi.dll,AdbWinUsbApi.dll",
  "$here\linux\S00autofix,S00autofix",
  "$here\afx\afx,afx",
  "$drv\camara_fel.inf,camara_fel.inf",
  "$drv\camara_fel.cat,camara_fel.cat",
  "$drv\camara_fel.cer,camara_fel.cer"
)
if (-not $Publico) { $files += "$xf\Drivers\zadig-2.9.exe,zadig.exe" }
$res = $files | ForEach-Object { "/resource:$_" }
$def = if ($Publico) { @("/define:PUBLICO") } else { @() }

& $csc /nologo /codepage:65001 /target:winexe /optimize+ /platform:anycpu "/out:$here\$Out" $def `
  /reference:System.dll /reference:System.Core.dll /reference:System.Drawing.dll `
  /reference:System.Windows.Forms.dll /reference:System.Management.dll `
  $res "$here\src\Program.cs"
if ($LASTEXITCODE -ne 0) { throw "Fallo la compilacion" }
Get-Item "$here\$Out" | Select-Object Name, Length, LastWriteTime
