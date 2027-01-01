# owwm64_ct.ps1 - Compile & run the hosted owwm64 + OpenWindows Sans (.suf) + owds_ui showcase test.
# Self-contained inside OpenWindows-Essentials (no owdev dependency).
$ErrorActionPreference = "Stop"
$gcc = (Get-Command gcc -ErrorAction Stop).Source
$here = $PSScriptRoot
$owwmDir = Split-Path -Parent $here
$repoRoot = Split-Path -Parent (Split-Path -Parent $owwmDir)
$extDir = Join-Path $repoRoot "Extensions"
$uiDir = Join-Path $repoRoot "DLL\owds_ui"
$suRoot = Join-Path (Split-Path -Parent $repoRoot) "superunicode"
$sufInc = Join-Path $suRoot "suf\include"
$sufParserC = Join-Path $suRoot "suf\src\suf_parser.c"
$fontsDir = Join-Path $repoRoot "Assets\fonts"

$owwmObj = Join-Path $here "owwm64.o"
$uiObj   = Join-Path $here "owds_ui.o"
$sufObj  = Join-Path $here "suf_parser.o"
$exe     = Join-Path $here "owwm64_render_test.exe"
$ppm     = Join-Path $here "owwm_render.ppm"

& $gcc -std=c99 -O2 -Wall -Wextra -Werror -Wpedantic -ffreestanding "-I$owwmDir" "-I$extDir" -c (Join-Path $owwmDir "owwm64.c") -o $owwmObj
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

& $gcc -std=c99 -O2 -Wall -Wextra -Werror -Wpedantic -ffreestanding "-I$uiDir" "-I$owwmDir" "-I$extDir" -c (Join-Path $uiDir "owds_ui.c") -o $uiObj
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

& $gcc -std=c99 -O2 -Wall -Wextra -Werror -Wno-error=sign-compare "-I$sufInc" -c $sufParserC -o $sufObj
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

& $gcc -std=c99 -O2 -Wall -Wextra -Werror "-I$owwmDir" "-I$uiDir" "-I$extDir" "-I$sufInc" $owwmObj $uiObj $sufObj (Join-Path $here "owwm64_render_test.c") -o $exe
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

& $exe (Join-Path $fontsDir "OpenWindowsSans.suf") (Join-Path $fontsDir "OpenWindowsSans-Italic.suf") $ppm
exit $LASTEXITCODE
