# Where this checkout's ESP-IDF toolchain lives, for build.ps1 and tools/idf-env.ps1.
# Dot-source it:
#   . (Join-Path $PSScriptRoot "env.ps1")
#
# By default everything lives in the checkout:
#   third_party/esp-idf     ESP-IDF git submodule pinned to the version sdkconfig was made with
#   .tools/espressif        its tools (compilers, cmake, ninja, Python env), installed by build.ps1
# Override with IDF_PATH or IDF_TOOLS_PATH to share one install across checkouts.

$ThepukRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$IdfPath = if ($env:IDF_PATH) { $env:IDF_PATH } else { Join-Path $ThepukRoot "third_party/esp-idf" }
$IdfTools = Join-Path $ThepukRoot ".tools/espressif"
if ($env:IDF_TOOLS_PATH -and ((Test-Path $env:IDF_TOOLS_PATH) -or -not (Test-Path $IdfTools))) { $IdfTools = $env:IDF_TOOLS_PATH }
elseif ($env:IDF_TOOLS_PATH) { Write-Warning "IDF_TOOLS_PATH is $env:IDF_TOOLS_PATH, which doesn't exist: using $IdfTools." }
$IdfExport = Join-Path $IdfPath $(if ($IsWindows) { "export.ps1" } else { "export.sh" })
