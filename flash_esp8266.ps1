# flash_esp8266.ps1 — ติดตั้ง arduino-cli + ESP8266 core, ใส่ค่า WiFi, คอมไพล์, อัปโหลด, เปิด Serial Monitor
# รันผ่าน flash_esp8266.bat  (หรือ: powershell -ExecutionPolicy Bypass -File flash_esp8266.ps1 -Port COM8)
param([string]$Port = "COM8")

$ErrorActionPreference = "Stop"
try { [Console]::OutputEncoding = [Text.Encoding]::UTF8 } catch {}
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12

$root     = $PSScriptRoot
$tools    = Join-Path $root "tools"
$cli      = Join-Path $tools "arduino-cli.exe"
$idxUrl   = "https://arduino.esp8266.com/stable/package_esp8266com_index.json"
$cliZip   = "https://downloads.arduino.cc/arduino-cli/arduino-cli_latest_Windows_64bit.zip"
$fqbn     = "esp8266:esp8266:nodemcuv2"
$src      = Join-Path $root "firmware\esp8266_rs485\esp8266_rs485.ino"
$buildDir = Join-Path $root "build\esp8266_rs485"
$cfgFile  = Join-Path $tools "esp_config.json"

function Step($m) { Write-Host "`n==> $m" -ForegroundColor Cyan }
function Ok($m)   { Write-Host "    $m" -ForegroundColor Green }
function Warn($m) { Write-Host "    $m" -ForegroundColor Yellow }
function Invoke-ArduinoCli {
    & $cli @args
    if ($LASTEXITCODE -ne 0) { throw "arduino-cli $($args[0]) failed (exit $LASTEXITCODE)" }
}
function Ask($prompt, $default) {
    $v = Read-Host ("{0} [{1}]" -f $prompt, $default)
    if ([string]::IsNullOrWhiteSpace($v)) { return $default } else { return $v.Trim() }
}
function CStr($s) { return $s.Replace('\', '\\').Replace('"', '\"') }
function SetConst($text, $name, $value) {
    $pat = 'const char\*\s+' + $name + '\s*=\s*"[^"]*";'
    if (-not [regex]::IsMatch($text, $pat)) { throw "ไม่พบ $name ใน .ino" }
    $line = 'const char* ' + $name + ' = "' + (CStr $value) + '";'
    return [regex]::Replace($text, $pat, { param($m) $line })
}
function LocalIP {
    try {
        $r = Get-NetRoute -DestinationPrefix "0.0.0.0/0" -ErrorAction Stop |
             Sort-Object RouteMetric, InterfaceMetric | Select-Object -First 1
        $ip = Get-NetIPAddress -InterfaceIndex $r.InterfaceIndex -AddressFamily IPv4 -ErrorAction Stop |
              Where-Object { $_.IPAddress -notlike "169.254.*" } | Select-Object -First 1
        return $ip.IPAddress
    } catch { return "192.168.1.50" }
}

try {
    # ---------- 1. พอร์ต ----------
    Step "ตรวจพอร์ต $Port"
    $ports = [IO.Ports.SerialPort]::GetPortNames()
    if ($ports -notcontains $Port) {
        Warn "ไม่พบ $Port  (พอร์ตที่มี: $($ports -join ', '))"
        $Port = Ask "ใส่พอร์ตของ ESP8266" ($ports | Select-Object -Last 1)
    }
    Ok "ใช้ $Port"

    # ---------- 2. arduino-cli ----------
    Step "arduino-cli"
    if (-not (Test-Path $cli)) {
        New-Item -ItemType Directory -Force $tools | Out-Null
        $zip = Join-Path $tools "arduino-cli.zip"
        Write-Host "    กำลังดาวน์โหลด..."
        Invoke-WebRequest -UseBasicParsing -Uri $cliZip -OutFile $zip
        Expand-Archive -Force $zip $tools
        Remove-Item $zip
    }
    Ok (& $cli version)

    # ---------- 3. ESP8266 core ----------
    Step "ESP8266 core (ครั้งแรกใช้เวลาหลายนาที)"
    Invoke-ArduinoCli core update-index --additional-urls $idxUrl
    $installed = (& $cli core list) -join "`n"
    if ($installed -notmatch "esp8266:esp8266") {
        Invoke-ArduinoCli core install esp8266:esp8266 --additional-urls $idxUrl
    }
    Ok "ESP8266 core พร้อม"

    # ---------- 4. ค่า WiFi / server ----------
    Step "ตั้งค่า"
    $cfg = @{ ssid = ""; server_ip = (LocalIP); device = "rs485-1" }
    if (Test-Path $cfgFile) {
        $saved = Get-Content -Raw -Encoding UTF8 $cfgFile | ConvertFrom-Json
        foreach ($k in "ssid", "server_ip", "device") { if ($saved.$k) { $cfg[$k] = $saved.$k } }
    }
    $cfg.ssid      = Ask "WiFi SSID (2.4GHz เท่านั้น)" $cfg.ssid
    $sec           = Read-Host "WiFi password" -AsSecureString
    $pass          = [Runtime.InteropServices.Marshal]::PtrToStringAuto(
                        [Runtime.InteropServices.Marshal]::SecureStringToBSTR($sec))
    $cfg.server_ip = Ask "IP เครื่องที่รัน app.py" $cfg.server_ip
    $cfg.device    = Ask "ชื่ออุปกรณ์" $cfg.device
    $cfg | ConvertTo-Json | Set-Content -Encoding UTF8 $cfgFile   # ไม่เก็บรหัสผ่าน
    $url = "http://$($cfg.server_ip):5000/api/ingest"

    # คัดลอก sketch ไป build\ แล้วแทนค่า (ไฟล์ต้นฉบับใน firmware\ ไม่ถูกแก้ ไม่มีรหัส WiFi)
    $t = [IO.File]::ReadAllText($src)
    $t = SetConst $t "WIFI_SSID"   $cfg.ssid
    $t = SetConst $t "WIFI_PASS"   $pass
    $t = SetConst $t "SERVER_URL"  $url
    $t = SetConst $t "DEVICE_NAME" $cfg.device
    New-Item -ItemType Directory -Force $buildDir | Out-Null
    [IO.File]::WriteAllText((Join-Path $buildDir "esp8266_rs485.ino"), $t, (New-Object Text.UTF8Encoding $false))
    Ok "SERVER_URL = $url"

    # ---------- 5. คอมไพล์ ----------
    Step "คอมไพล์"
    Invoke-ArduinoCli compile --fqbn $fqbn $buildDir

    # ---------- 6. อัปโหลด ----------
    Step "อัปโหลดเข้า $Port  (ปิด Arduino IDE / Serial Monitor อื่นก่อน)"
    $done = $false
    for ($i = 1; $i -le 3 -and -not $done; $i++) {
        & $cli upload -p $Port --fqbn $fqbn $buildDir
        if ($LASTEXITCODE -eq 0) { $done = $true; break }
        Warn "อัปโหลดไม่สำเร็จ (ครั้งที่ $i) — กดปุ่ม FLASH บนบอร์ดค้างไว้ แล้วกด Enter เพื่อลองใหม่ (ปล่อยเมื่อเห็น Writing...)"
        if ($i -lt 3) { Read-Host | Out-Null }
    }
    if (-not $done) { throw "อัปโหลดไม่สำเร็จ — เช็คสาย USB (ต้องเป็นสาย data) และพอร์ต" }
    Ok "แฟลชสำเร็จ"

    # ---------- 7. Firewall ----------
    Step "Windows Firewall พอร์ต 5000"
    $isAdmin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
                [Security.Principal.WindowsBuiltInRole]::Administrator)
    netsh advfirewall firewall show rule name="WS90" > $null 2>&1
    if ($LASTEXITCODE -eq 0) { Ok "มี rule อยู่แล้ว" }
    elseif ($isAdmin) {
        netsh advfirewall firewall add rule name="WS90" dir=in action=allow protocol=TCP localport=5000 | Out-Null
        Ok "เพิ่ม rule แล้ว"
    } else {
        Warn "ยังไม่มี rule — ถ้า ESP ส่งไม่ถึง ให้รันคำสั่งนี้ใน cmd แบบ Run as administrator:"
        Warn 'netsh advfirewall firewall add rule name="WS90" dir=in action=allow protocol=TCP localport=5000'
    }

    # ---------- 8. Monitor ----------
    Step "Serial Monitor ($Port @115200)"
    Write-Host "    พิมพ์:  scan        -> หา address/baud ของเซ็นเซอร์"
    Write-Host "            set baud N  /  set addr N   (ตามที่ scan เจอ)"
    Write-Host "            dump 0 20   -> ก๊อปผลนี้ส่งให้ Claude เพื่อทำ register map"
    Write-Host "    ออกด้วย Ctrl+C`n"
    & $cli monitor -p $Port -c baudrate=115200
}
catch {
    Write-Host "`nERROR: $($_.Exception.Message)" -ForegroundColor Red
    exit 1
}
