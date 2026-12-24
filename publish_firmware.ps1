# publish_firmware.ps1 — คอมไพล์ firmware แล้ววางไว้ใน firmware_bin\ ให้ ESP v2.8+ ดึงไปอัปเดตเอง
# รันผ่าน publish_firmware.bat (ต้องเคยรัน flash_esp8266.bat มาก่อนหนึ่งครั้ง เพื่อให้มี tools\arduino-cli.exe)
$ErrorActionPreference = "Stop"
try { [Console]::OutputEncoding = [Text.Encoding]::UTF8 } catch {}

$root   = $PSScriptRoot
$cli    = Join-Path $root "tools\arduino-cli.exe"
$fqbn   = "esp8266:esp8266:nodemcuv2"
$src    = Join-Path $root "firmware\esp8266_rs485\esp8266_rs485.ino"
$skDir  = Join-Path $root "build\publish\esp8266_rs485"
$outDir = Join-Path $root "build\publish_out"
$pubDir = Join-Path $root "firmware_bin"

function Step($m) { Write-Host "`n==> $m" -ForegroundColor Cyan }
function Ok($m)   { Write-Host "    $m" -ForegroundColor Green }

try {
    if (-not (Test-Path $cli)) { throw "ไม่พบ tools\arduino-cli.exe — รัน flash_esp8266.bat (ผ่าน USB) ก่อนหนึ่งครั้ง" }
    $code = Get-Content -Raw -Encoding UTF8 $src
    if ($code -notmatch 'FW_VERSION\s*=\s*"([0-9.]+)"') { throw "หา FW_VERSION ใน .ino ไม่เจอ" }
    $ver = $Matches[1]
    Step "คอมไพล์ firmware v$ver"
    New-Item -ItemType Directory -Force $skDir, $outDir, $pubDir | Out-Null
    Copy-Item -Force $src (Join-Path $skDir "esp8266_rs485.ino")
    & $cli compile --fqbn $fqbn --output-dir $outDir $skDir
    if ($LASTEXITCODE -ne 0) { throw "คอมไพล์ไม่ผ่าน" }
    $bin = Join-Path $outDir "esp8266_rs485.ino.bin"
    $dst = Join-Path $pubDir "esp8266_rs485-$ver.bin"
    Copy-Item -Force $bin $dst
    # เก็บไว้แค่ 3 เวอร์ชันล่าสุด
    Get-ChildItem $pubDir -Filter "esp8266_rs485-*.bin" | Sort-Object LastWriteTime -Descending | Select-Object -Skip 3 | Remove-Item -Force
    Ok ("เผยแพร่แล้ว: {0} ({1:N0} bytes)" -f $dst, (Get-Item $dst).Length)
    Ok "ESP ที่ตั้ง 'อัปเดตอัตโนมัติ' จะอัปเดตภายใน 6 ชม. หรือกด 'เช็คเดี๋ยวนี้' ในหน้า ESP"
    Ok "ตรวจได้ที่ http://localhost:5000/firmware/manifest.json"
} catch {
    Write-Host "`nERROR: $($_.Exception.Message)" -ForegroundColor Red
    exit 1
}
