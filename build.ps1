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

# 1. Ensure ESP-IDF submodule is present (unless IDF_PATH points to an existing external checkout).
#    Shallow, its own submodules too; --checkout overrides its update = none (see .gitmodules).
if (-not $env:IDF_PATH) {
    git -C $root submodule update --init --recursive --checkout --depth 1 --jobs 8 -- third_party/esp-idf
    if ($LASTEXITCODE -ne 0) { throw "Fetching ESP-IDF dependencies failed." }
}
if (-not (Test-Path (Join-Path $IdfPath 'tools/idf.py'))) {
    throw "ESP-IDF tools/idf.py was not found at '$IdfPath'."
}

# 2. Ensure ESP-IDF tools are installed
$IdfPath = (Resolve-Path -LiteralPath $IdfPath).Path
$IdfExport = Join-Path $IdfPath $(if ($IsWindows) { 'export.ps1' } else { 'export.sh' })
$env:IDF_PATH = $IdfPath
$env:IDF_TOOLS_PATH = $IdfTools
$idfCommit = (git -C $IdfPath rev-parse --short HEAD).Trim()
$stamp = Join-Path $IdfTools ".thepuk-esp32s3-$idfCommit"
# ESP-IDF registers installed targets per checkout, even when tools are shared.
if (-not (Test-Path $stamp) -or (Get-Content -LiteralPath $stamp -Raw).Trim() -ne $IdfPath) {
    Write-Host "Installing ESP-IDF tools for esp32s3 into $IdfTools ..." -ForegroundColor Cyan
    $installer = Join-Path $IdfPath $(if ($IsWindows) { 'install.ps1' } else { 'install.sh' })
    if ($IsWindows) {
        & $installer esp32s3
    } else {
        & bash $installer esp32s3
    }
    if ($LASTEXITCODE -ne 0) { throw "ESP-IDF tool installation failed" }
    Set-Content -LiteralPath $stamp -Value $IdfPath
}

if ($SetupOnly) {
    Write-Host "Ready." -ForegroundColor Green
    return
}

# 3. Activate ESP-IDF in the shell that runs idf.py.
if ($IsWindows) {
    . $IdfExport
    if (-not (Get-Command idf.py -ErrorAction SilentlyContinue)) {
        throw "idf.py is still unavailable after sourcing $IdfExport"
    }
}

function Invoke-Idf {
    if ($IsWindows) { idf.py @args }
    else { bash -c 'source "$1" || exit; shift; exec idf.py "$@"' bash $IdfExport @args }
    if ($LASTEXITCODE -ne 0) { throw "idf.py $($args -join ' ') failed" }
}

if ($Port) { $Flash = $true }
if (($Flash -or $Monitor) -and -not $Port) {
    $Port = Find-Esp32Port
}

Push-Location $root
try {
    if ($Clean) {
        Invoke-Idf fullclean
    }

    if (-not $NoBuild) {
        if (-not (Test-Path (Join-Path $root 'sdkconfig'))) {
            Invoke-Idf set-target esp32s3
        }
        Invoke-Idf build
    }

    if ($Flash -and $Monitor) {
        Invoke-Idf -p $Port flash monitor
    } elseif ($Flash) {
        Invoke-Idf -p $Port flash
    } elseif ($Monitor) {
        Invoke-Idf -p $Port monitor
    }
} finally { Pop-Location }
