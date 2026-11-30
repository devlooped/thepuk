<#
.SYNOPSIS
    Builds and optionally flashes thepuk ESP32-S3 firmware.

.DESCRIPTION
    On first run, initializes the pinned ESP-IDF submodule (third_party/esp-idf)
    and installs ESP-IDF tools for esp32s3 into .tools/espressif unless IDF_PATH
    and IDF_TOOLS_PATH are already provided.

.EXAMPLE
    .\build.ps1
    .\build.ps1 -Flash
    .\build.ps1 -Flash -Monitor
    .\build.ps1 -Port COM5 -Monitor
#>
param(
    [switch]$Flash,
    [string]$Port,
    [switch]$Monitor,
    [switch]$NoBuild,
    [switch]$Clean,
    [switch]$SetupOnly
)

$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
. (Join-Path $root 'tools/env.ps1')

function Find-Esp32Port {
    if ($IsWindows) {
        $pnp = Get-CimInstance Win32_PnPEntity -Filter "Name LIKE '%(COM%'" -ErrorAction SilentlyContinue
        # Prefer Espressif native USB JTAG/serial (VID_303A), then common USB-UART bridges.
        $preferred = @(
            $pnp | Where-Object { $_.PNPDeviceID -match 'VID_303A' }
            $pnp | Where-Object { $_.PNPDeviceID -match 'VID_(10C4|1A86|0403)' }
        ) | Select-Object -Unique
        $candidates = if ($preferred) { $preferred } else { $pnp }
        $ports = @($candidates | ForEach-Object {
            if ($_.Name -match '\((COM\d+)\)') {
                [pscustomobject]@{ Port = $Matches[1]; Name = $_.Name; Native = ($_.PNPDeviceID -match 'VID_303A') }
            }
        } | Select-Object -Unique)
        if ($ports.Count -eq 1) {
            Write-Host "Detected device on $($ports[0].Port) ($($ports[0].Name))" -ForegroundColor Cyan
            return $ports[0].Port
        }
        $native = @($ports | Where-Object { $_.Native })
        if ($native.Count -eq 1) {
            Write-Host "Detected ESP32-S3 on $($native[0].Port) ($($native[0].Name))" -ForegroundColor Cyan
            return $native[0].Port
        }
        if ($ports.Count -gt 1) {
            Write-Host "Multiple serial ports found:" -ForegroundColor Yellow
            $ports | ForEach-Object { Write-Host "  $($_.Port) - $($_.Name)" }
            throw "Pass -Port COMx to choose which device to flash."
        }
        throw "No ESP32-S3 USB serial port detected. Plug the puck into USB-C and try again (or pass -Port COMx)."
    }
    $dev = @(Get-ChildItem '/dev/ttyACM*', '/dev/ttyUSB*', '/dev/cu.usbmodem*', '/dev/cu.usbserial*' -ErrorAction SilentlyContinue)
    if ($dev.Count -eq 1) {
        Write-Host "Detected device on $($dev[0].FullName)" -ForegroundColor Cyan
        return $dev[0].FullName
    }
    if ($dev.Count -gt 1) {
        Write-Host "Multiple serial ports found:" -ForegroundColor Yellow
        $dev | ForEach-Object { Write-Host "  $($_.FullName)" }
        throw "Pass -Port <path> to choose which device to flash."
    }
    throw "No ESP32-S3 USB serial port detected. Plug the puck into USB-C and pass -Port <path>."
}

# 1. Ensure ESP-IDF submodule is present (unless IDF_PATH points to an existing external checkout)
if (-not (Test-Path (Join-Path $IdfPath 'tools/idf.py'))) {
    if ($env:IDF_PATH) {
        throw "IDF_PATH is set to '$IdfPath', but tools/idf.py was not found there."
    }
    Write-Host "Fetching ESP-IDF submodule..." -ForegroundColor Cyan
    Push-Location $root
    try {
        git submodule update --init --depth 1 third_party/esp-idf
        if ($LASTEXITCODE -ne 0) { throw "git submodule update failed" }
    } finally { Pop-Location }
}

# 2. Ensure ESP-IDF tools are installed
$env:IDF_PATH = $IdfPath
$env:IDF_TOOLS_PATH = $IdfTools
if (-not (Test-Path (Join-Path $IdfTools 'idf-env.json')) -and -not (Test-Path (Join-Path $IdfTools 'tools'))) {
    Write-Host "Installing ESP-IDF tools for esp32s3 into $IdfTools ..." -ForegroundColor Cyan
    $installer = Join-Path $IdfPath $(if ($IsWindows) { 'install.ps1' } else { 'install.sh' })
    if ($IsWindows) {
        & $installer esp32s3
    } else {
        & bash $installer esp32s3
    }
    if ($LASTEXITCODE -ne 0) { throw "ESP-IDF tool installation failed" }
}

if ($SetupOnly) {
    Write-Host "Ready." -ForegroundColor Green
    return
}

# 3. Activate ESP-IDF environment
if (-not (Get-Command idf.py -ErrorAction SilentlyContinue)) {
    . $IdfExport *> $null
}
if (-not (Get-Command idf.py -ErrorAction SilentlyContinue)) {
    throw "idf.py is still unavailable after sourcing $IdfExport"
}

if ($Port) { $Flash = $true }
if (($Flash -or $Monitor) -and -not $Port) {
    $Port = Find-Esp32Port
}

Push-Location $root
try {
    if ($Clean) {
        idf.py fullclean
        if ($LASTEXITCODE -ne 0) { throw "idf.py fullclean failed" }
    }

    if (-not $NoBuild) {
        if (-not (Test-Path (Join-Path $root 'sdkconfig'))) {
            idf.py set-target esp32s3
            if ($LASTEXITCODE -ne 0) { throw "idf.py set-target esp32s3 failed" }
        }
        idf.py build
        if ($LASTEXITCODE -ne 0) { throw "idf.py build failed" }
    }

    if ($Flash -and $Monitor) {
        idf.py -p $Port flash monitor
        if ($LASTEXITCODE -ne 0) { throw "idf.py flash monitor failed" }
    } elseif ($Flash) {
        idf.py -p $Port flash
        if ($LASTEXITCODE -ne 0) { throw "idf.py flash failed" }
    } elseif ($Monitor) {
        idf.py -p $Port monitor
        if ($LASTEXITCODE -ne 0) { throw "idf.py monitor failed" }
    }
} finally { Pop-Location }
