<#
.SYNOPSIS
  Prueba momentanea de WiFi + streaming de video en la camara BM Pro 2 (V821).
  Todo se ejecuta en RAM (/tmp/) sin modificar la flash ni perder el emparejamiento.
  Al desconectar y reconectar la energia de la camara, vuelve a su estado normal.

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File pruebas\wifi_stream\iniciar_stream_wifi.ps1 -Ssid "MiWiFi" -Password "clave"
#>
param(
    [Parameter(Mandatory=$true)]
    [string]$Ssid,

    [Parameter(Mandatory=$false)]
    [string]$Password = "",

    [int]$Port = 5000,
    [int]$Fps = 20,          # el sensor GC1084 entrega como maximo 20 fps a 1280x720
    [int]$Scale = 2,
    [int]$Quality = 75,      # calidad JPEG 1..100
    [switch]$Raw,            # enviar YUV sin comprimir (modo antiguo, ~30x mas ancho de banda)
    [switch]$Gray,
    [switch]$ProbeOnly
)

$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$Adb  = Join-Path $Root "vendor\platform-tools\adb.exe"
$Zig  = Join-Path $Root "vendor\zig\zig.exe"
$Src  = Join-Path $PSScriptRoot "vstream.c"
$Bin  = Join-Path $PSScriptRoot "vstream"
$Viewer = Join-Path $PSScriptRoot "visor_wifi.py"

if (-not (Test-Path $Adb)) { throw "No se encuentra adb.exe en $Adb" }
if (-not (Test-Path $Zig)) { throw "No se encuentra zig.exe en $Zig" }

# 1. Compilar vstream si hace falta
$JpegHdr = Join-Path $PSScriptRoot "jpeg_enc.h"
if (-not (Test-Path $Bin) -or ((Get-Item $Src).LastWriteTime -gt (Get-Item $Bin).LastWriteTime) -or
    ((Get-Item $JpegHdr).LastWriteTime -gt (Get-Item $Bin).LastWriteTime)) {
    Write-Host "[1/5] Compilando vstream para RISC-V 32 (musl estatico)..." -ForegroundColor Cyan
    & $Zig cc -target riscv32-linux-musl -static -O2 -s -o $Bin $Src
    if ($LASTEXITCODE -ne 0) { throw "Fallo compilando vstream.c" }
}

# 2. Verificar camara por ADB
Write-Host "[2/5] Esperando camara por ADB..." -ForegroundColor Cyan
$devs = & $Adb devices | Select-String "\tdevice$"
if (-not $devs) {
    throw "No hay camara conectada por ADB. Conectala por USB encendida y espera ~15s."
}

# 3. Subir binario a /tmp (RAM)
Write-Host "[3/5] Subiendo /tmp/vstream y deteniendo app P2P (en RAM)..." -ForegroundColor Cyan
$env:MSYS_NO_PATHCONV = "1"
& $Adb push $Bin /tmp/vstream | Out-Null
& $Adb shell "chmod +x /tmp/vstream"

# Mantener watchdog vivo antes de matar lindipcam para evitar reinicio a los 16s
& $Adb shell "killall -9 lindipcam 2>/dev/null; killall -9 wpa_supplicant 2>/dev/null; (pidof watchdog >/dev/null || /usr/bin/watchdog >/dev/null 2>&1 &)"

if ($ProbeOnly) {
    Write-Host "--- Resultado --probe ---" -ForegroundColor Yellow
    & $Adb shell "/tmp/vstream --probe"
    exit 0
}

# 4. Conectar wlan0 a tu red WiFi (todo en /tmp)
Write-Host "[4/5] Conectando wlan0 a '$Ssid'..." -ForegroundColor Cyan
if ([string]::IsNullOrEmpty($Password)) {
    $wpaConf = "ctrl_interface=/var/run/wpa_supplicant`nnetwork={`n    ssid=""$Ssid""`n    key_mgmt=NONE`n}`n"
} else {
    $wpaConf = "ctrl_interface=/var/run/wpa_supplicant`nnetwork={`n    ssid=""$Ssid""`n    psk=""$Password""`n}`n"
}
$tmpWpa = [System.IO.Path]::GetTempFileName()
[System.IO.File]::WriteAllText($tmpWpa, $wpaConf.Replace("`r`n", "`n"), (New-Object System.Text.UTF8Encoding $false))
& $Adb push $tmpWpa /tmp/wpa_test.conf | Out-Null
Remove-Item $tmpWpa -Force

& $Adb shell "ifconfig wlan0 up && wpa_supplicant -B -Dnl80211 -i wlan0 -c /tmp/wpa_test.conf"
Start-Sleep -Seconds 3
& $Adb shell "udhcpc -i wlan0 -n -q -T 2 -t 5 -s /usr/share/udhcpc/default.script"

$ipLine = & $Adb shell "ifconfig wlan0 | grep 'inet addr'"
if ($ipLine -match "inet addr:(\d+\.\d+\.\d+\.\d+)") {
    $CamIp = $Matches[1]
    Write-Host "IP asignada a la camara: $CamIp" -ForegroundColor Green
} else {
    Write-Host "Salida ifconfig wlan0:" -ForegroundColor Red
    & $Adb shell "ifconfig wlan0"
    throw "No se obtuvo IP por DHCP. Verifica SSID/clave y que sea red WiFi 2.4 GHz."
}

# 5. Lanzar vstream en la camara y visor en el PC
$extra = "--port $Port --fps $Fps --scale $Scale --quality $Quality"
if ($Gray) { $extra += " --gray" }
if ($Raw) { $extra += " --raw" }

Write-Host "[5/5] Iniciando vstream en la camara ($extra)..." -ForegroundColor Cyan
& $Adb shell "killall -9 vstream 2>/dev/null; (/tmp/vstream $extra >/tmp/vstream.log 2>&1 &)"
Start-Sleep -Seconds 1
& $Adb shell "cat /tmp/vstream.log"

Write-Host "Abriendo visor en PC -> ${CamIp}:${Port}" -ForegroundColor Green
Write-Host "Para volver la camara al modo normal: desconecta y reconecta su alimentacion." -ForegroundColor Yellow
python $Viewer $CamIp $Port
