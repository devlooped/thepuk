# Regenerates the LVGL fonts in main/ui/fonts from Inter and JetBrains Mono (both SIL OFL 1.1).
# Requires Node.js (npx) and internet access on first run.
# -Only font_ui_96,font_hud_72 makes those alone, so adding a font leaves the others' files as they are.
param([string]$InterDir = "$env:TEMP\grokfont\inter\extras\ttf",
      [string]$MonoDir = "$env:TEMP\grokfont\jbm\fonts\ttf",
      [string[]]$Only = @())
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$out = Join-Path $root 'main\ui\fonts'
New-Item -ItemType Directory -Force $out | Out-Null

if (-not (Test-Path "$InterDir\Inter-Regular.ttf")) {
    $tmp = "$env:TEMP\grokfont"
    New-Item -ItemType Directory -Force $tmp | Out-Null
    curl.exe -sL 'https://github.com/rsms/inter/releases/download/v4.1/Inter-4.1.zip' -o "$tmp\inter.zip"
    Expand-Archive -Force "$tmp\inter.zip" "$tmp\inter"
    $InterDir = "$tmp\inter\extras\ttf"
}

if (-not (Test-Path "$MonoDir\JetBrainsMono-Bold.ttf")) {
    $tmp = "$env:TEMP\grokfont"
    New-Item -ItemType Directory -Force $tmp | Out-Null
    curl.exe -sL 'https://github.com/JetBrains/JetBrainsMono/releases/download/v2.304/JetBrainsMono-2.304.zip' -o "$tmp\jbm.zip"
    Expand-Archive -Force "$tmp\jbm.zip" "$tmp\jbm"
    $MonoDir = "$tmp\jbm\fonts\ttf"
}

# ASCII, Latin-1, Latin Extended-A, typographic punctuation, euro, arrows used by the UI.
$range = '0x20-0x7E,0xA0-0x17F,0x2010-0x2027,0x2030,0x2039,0x203A,0x20AC,0x2122,0x2190-0x2193'

$fonts = @(
    # Three sizes for puck text: Smaller (24), Normal (30, default), Larger (32).
    @{ name = 'font_ui_24';      file = 'Inter-Regular.ttf';  size = 24 },
    @{ name = 'font_ui_30';      file = 'Inter-Regular.ttf';  size = 30 },
    @{ name = 'font_ui_32';      file = 'Inter-Regular.ttf';  size = 32 },
    # The big ones go in compressed (LVGL's RLE, LV_USE_FONT_COMPRESSED): about half the bytes, the same pixels. They
    # draw a few glyphs at a time (a word, a number). The UI text fonts stay plain.
    @{ name = 'font_rsvp_38';    file = 'Inter-SemiBold.ttf'; size = 38; compress = $true },
    # Jarvis HUD's words: capitals, digits, space and the signs its hints use (% ' - . ?).
    @{ name = 'font_hud_24';     file = 'JetBrainsMono-Bold.ttf'; size = 24; dir = 'mono'; range = '0x20,0x25,0x27,0x2D,0x2E,0x30-0x39,0x3F,0x41-0x5A' },
    @{ name = 'font_hud_14';     file = 'JetBrainsMono-Bold.ttf'; size = 14; dir = 'mono'; range = '0x20,0x25,0x27,0x2D,0x2E,0x30-0x39,0x3F,0x41-0x5A' },
    # A value that fills the screen (a level in the settings, the dial's readout): digits and the signs around them
    # only. The HUD's % is for the UX lab's other Jarvis settings page (lab_jarvis.cpp), which shows the sign.
    @{ name = 'font_ui_96';      file = 'Inter-SemiBold.ttf'; size = 96; range = '0x20,0x25,0x2E,0x30-0x39,0xD7'; compress = $true },
    @{ name = 'font_hud_72';     file = 'JetBrainsMono-Bold.ttf'; size = 72; dir = 'mono'; range = '0x20,0x25,0x2E,0x30-0x39'; compress = $true }
)
$Only = @($Only | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
foreach ($n in $Only) { if (-not ($fonts | Where-Object { $_.name -eq $n })) { throw "No font named $n" } }

foreach ($f in $fonts) {
    if ($Only.Count -and $Only -notcontains $f.name) { continue }
    $dst = Join-Path $out "$($f.name).c"
    Write-Host "Generating $($f.name)"
    $dir = if ($f.dir -eq 'mono') { $MonoDir } else { $InterDir }
    $r = if ($f.range) { $f.range } else { $range }
    # From the font's folder, with bare file names: the converter writes its command line into the file's header.
    Push-Location $dir
    try {
        $plain = if ($f.compress) { @() } else { @('--no-compress', '--no-prefilter') }
        npx --yes lv_font_conv@1.5.3 @plain --bpp 4 --size $f.size `
            --font $f.file -r $r `
            --format lvgl --lv-include 'lvgl.h' --lv-font-name $f.name -o "$($f.name).c"
        if ($LASTEXITCODE -ne 0) { throw "lv_font_conv failed for $($f.name)" }
        Move-Item -Force "$($f.name).c" $dst
    } finally {
        Pop-Location
    }
}
