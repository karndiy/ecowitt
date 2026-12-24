# ota_update.ps1 — คอมไพล์ firmware แล้วอัปโหลดเข้า ESP8266 ผ่าน WiFi (HTTP /update) ไม่ต้องเสียบ USB
# รันผ่าน ota_update.bat  เช่น  ota_update.bat 172.22.1.174
param([string]$Target = "")

$ErrorActionPreference = "Stop"
try { [Console]::OutputEncoding = [Text.Encoding]::UTF8 } catch {}

$root    = $PSScriptRoot
$tools   = Join-Path $root "tools"
$cli     = Join-Path $tools "arduino-cli.exe"
$fqbn    = "esp8266:esp8266:nodemcuv2"
$src     = Join-Path $root "firmware\esp8266_rs485\esp8266_rs485.ino"
$skDir   = Join-Path $root "build\ota\esp8266_rs485"
$outDir  = Join-Path $root "build\ota_out"
$cfgFile = Join-Path $tools "esp_config.json"

function Step($m) { Write-Host "`n==> $m" -ForegroundColor Cyan }
function Ok($m)   { Write-Host "    $m" -ForegroundColor Green }
function Warn($m) { Write-Host "    $m" -ForegroundColor Yellow }
function Ask($prompt, $default) {
    $v = Read-Host ("{0} [{1}]" -f $prompt, $default)
    if ([string]::IsNullOrWhiteSpace($v)) { return $default } else { return $v.Trim() }
}
function GetStatus($ip, $cred) {
    try {
        $p = @{ Uri = "http://$ip/api/status"; UseBasicParsing = $true; TimeoutSec = 5 }
        if ($cred) { $p.Credential = $cred }
        return (Invoke-WebRequest @p).Content | ConvertFrom-Json
    } catch { return $null }
}

try {
    if (-not (Test-Path $cli)) { throw "ไม่พบ tools\arduino-cli.exe — รัน flash_esp8266.bat (ผ่าน USB) ก่อนหนึ่งครั้ง" }

    # ---------- 1. เป้าหมาย ----------
    Step "ESP8266 ปลายทาง"
    $cfg = @{}
    if (Test-Path $cfgFile) {
        $saved = Get-Content -Raw -Encoding UTF8 $cfgFile | ConvertFrom-Json
        $saved.PSObject.Properties | ForEach-Object { $cfg[$_.Name] = $_.Value }
    }
    if (-not $Target) {
        $def = if ($cfg.esp_ip) { $cfg.esp_ip } elseif ($cfg.device) { "$($cfg.device).local" } else { "rs485-1.local" }
        $Target = Ask "IP หรือชื่อ .local ของ ESP" $def
    }
    $wp = Read-Host "รหัสผ่านหน้าเว็บ ESP (ไม่ได้ตั้งไว้ กด Enter)" -AsSecureString
    $webPass = [Runtime.InteropServices.Marshal]::PtrToStringAuto([Runtime.InteropServices.Marshal]::SecureStringToBSTR($wp))
    $cred = $null
    if ($webPass) { $cred = New-Object Management.Automation.PSCredential("admin", $wp) }

    $st = GetStatus $Target $cred
    if (-not $st) { throw "ติดต่อ http://$Target ไม่ได้ — เช็คว่า ESP เปิดอยู่, อยู่วง WiFi เดียวกัน, IP ถูก (firmware ต้องเป็น v2 ขึ้นไป)" }
    Ok "เจอ $($st.device)  fw $($st.fw)  IP $($st.ip)  uptime $($st.uptime)s"
    $cfg.esp_ip = $Target
    $cfg | ConvertTo-Json | Set-Content -Encoding UTF8 $cfgFile

    # ---------- 2. คอมไพล์ ----------
    Step "คอมไพล์ firmware ล่าสุดจาก firmware\esp8266_rs485"
    New-Item -ItemType Directory -Force $skDir, $outDir | Out-Null
    Copy-Item -Force $src (Join-Path $skDir "esp8266_rs485.ino")
    & $cli compile --fqbn $fqbn --output-dir $outDir $skDir
    if ($LASTEXITCODE -ne 0) { throw "คอมไพล์ไม่ผ่าน" }
    $bin = Join-Path $outDir "esp8266_rs485.ino.bin"
    if (-not (Test-Path $bin)) { throw "ไม่พบไฟล์ $bin" }
    Ok ("{0} ({1:N0} bytes)" -f $bin, (Get-Item $bin).Length)

    # ---------- 3. อัปโหลด ----------
    Step "อัปโหลดผ่าน WiFi -> http://$Target/update"
    $curlArgs = @("-s", "-S", "--max-time", "120", "-F", "firmware=@$bin", "http://$Target/update")
    if ($webPass) { $curlArgs = @("-u", "admin:$webPass") + $curlArgs }
    $resp = & curl.exe @curlArgs
    if ($LASTEXITCODE -ne 0 -or ($resp -join " ") -notmatch "Success") {
        throw "อัปโหลดไม่สำเร็จ: $($resp -join ' ')"
    }
    Ok "ส่งไฟล์สำเร็จ ESP กำลังรีบูต..."

    # ---------- 4. รอ ESP กลับมา ----------
    Step "รอ ESP กลับมาออนไลน์"
    $back = $null
    for ($i = 0; $i -lt 30 -and -not $back; $i++) {
        Start-Sleep -Seconds 2
        $s2 = GetStatus $Target $cred
        if ($s2 -and $s2.uptime -lt 60) { $back = $s2 }
        Write-Host -NoNewline "."
    }
    Write-Host ""
    if ($back) { Ok "ออนไลน์แล้ว  fw $($back.fw)  uptime $($back.uptime)s  -> http://$Target" }
    else { Warn "ยังไม่ตอบกลับภายใน 60 วินาที — ลองเปิด http://$Target ดูเอง หรือดู Serial Monitor" }
}
catch {
    Write-Host "`nERROR: $($_.Exception.Message)" -ForegroundColor Red
    exit 1
}
