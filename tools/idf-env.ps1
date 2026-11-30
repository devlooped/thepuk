# Puts this checkout's ESP-IDF (idf.py, cmake, ninja) on PATH in the current shell:
#   . tools/idf-env.ps1          (dot-source it from the repo root)
. (Join-Path $PSScriptRoot "env.ps1")
$env:IDF_TOOLS_PATH = $IdfTools
. $IdfExport *> $null
if (-not (Get-Command idf.py -ErrorAction SilentlyContinue)) {
    Write-Warning "No ESP-IDF at ${IdfPath}: run ./build.ps1 first."
}
