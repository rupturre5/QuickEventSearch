# Builds docs\QuickEventSearch-User-Guide.pdf from docs\guide.html with Microsoft Edge (headless), the version taken
# from src\version.h. Run: powershell -ExecutionPolicy Bypass -File docs\build-guide.ps1   (then build-native.cmd
# puts the guide in setup and in dist).
$here = $PSScriptRoot
$ver = [regex]::Match((Get-Content "$here\..\src\version.h" -Raw), 'QES_VERSION_SHORT L"([^"]+)"').Groups[1].Value
$html = (Get-Content "$here\guide.html" -Raw -Encoding UTF8).Replace('{{VERSION}}', $ver)
$tmp = Join-Path $env:TEMP "qes-guide-$PID.html"
[IO.File]::WriteAllText($tmp, $html, (New-Object Text.UTF8Encoding $false))
$edge = @("${env:ProgramFiles(x86)}\Microsoft\Edge\Application\msedge.exe", "$env:ProgramFiles\Microsoft\Edge\Application\msedge.exe") | Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $edge) { Write-Error "Microsoft Edge was not found."; exit 1 }
$out = Join-Path $here "QuickEventSearch-User-Guide.pdf"
Remove-Item $out -ErrorAction SilentlyContinue
$profile = Join-Path $env:TEMP "qes-guide-edge-$PID"
& $edge --headless=new --disable-gpu --no-pdf-header-footer --user-data-dir="$profile" --print-to-pdf="$out" "file:///$($tmp.Replace('\','/'))" | Out-Null
for ($i = 0; $i -lt 60 -and -not (Test-Path $out); $i++) { Start-Sleep -Milliseconds 500 }
Start-Sleep 1
Remove-Item $tmp -ErrorAction SilentlyContinue
Remove-Item $profile -Recurse -Force -ErrorAction SilentlyContinue
if (Test-Path $out) { "guide $ver -> $out ($((Get-Item $out).Length) bytes)" } else { Write-Error "The PDF was not made."; exit 1 }
