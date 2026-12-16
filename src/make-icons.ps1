# Writes app.ico (QuickEventSearch's own icon: the program, its setup and uninstaller) and search.ico (the bare
# magnifier), both a blue version of QuickSearch's magnifier. Inside app.ico's lens: an event list, one row per
# level (error, warning, information). Run once; the .rc files build the icons in.
#   powershell -ExecutionPolicy Bypass -File src\make-icons.ps1
Add-Type -AssemblyName System.Drawing

function C([int]$r, [int]$g, [int]$b) { [Drawing.Color]::FromArgb($r, $g, $b) }
function RoundRect([Drawing.Drawing2D.GraphicsPath]$p, [float]$x, [float]$y, [float]$w, [float]$h, [float]$r) {
    $p.AddArc($x, $y, 2 * $r, 2 * $r, 180, 90); $p.AddArc($x + $w - 2 * $r, $y, 2 * $r, 2 * $r, 270, 90)
    $p.AddArc($x + $w - 2 * $r, $y + $h - 2 * $r, 2 * $r, 2 * $r, 0, 90); $p.AddArc($x, $y + $h - 2 * $r, 2 * $r, 2 * $r, 90, 90)
    $p.CloseFigure()
}

# 128 x 128 design units. $events: draw the event list in the lens; $darkHandle: the taskbar button's dark handle.
function Render([int]$size, [bool]$events, [bool]$darkHandle) {
    $b = New-Object Drawing.Bitmap $size, $size, ([Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [Drawing.Graphics]::FromImage($b)
    $g.SmoothingMode = [Drawing.Drawing2D.SmoothingMode]::AntiAlias
    $g.ScaleTransform($size / 128.0, $size / 128.0)

    # handle
    if ($darkHandle) { $h1 = C 0x4a 0x4f 0x57; $h2 = C 0x23 0x26 0x2b } else { $h1 = C 0x5c 0xb3 0xff; $h2 = C 0x1e 0x6f 0xd0 }
    $handle = New-Object Drawing.Drawing2D.LinearGradientBrush ([Drawing.PointF]::new(80, 80)), ([Drawing.PointF]::new(118, 118)), $h1, $h2
    $pen = New-Object Drawing.Pen $handle, 16
    $pen.StartCap = [Drawing.Drawing2D.LineCap]::Round; $pen.EndCap = [Drawing.Drawing2D.LineCap]::Round
    $g.DrawLine($pen, 84, 84, 112, 112)

    # blue ring
    $ring = New-Object Drawing.Drawing2D.LinearGradientBrush ([Drawing.PointF]::new(12, 12)), ([Drawing.PointF]::new(92, 92)), (C 0x4d 0xa6 0xf5), (C 0x14 0x5d 0xbf)
    $g.FillEllipse($ring, 8, 8, 92, 92)

    # glass
    $path = New-Object Drawing.Drawing2D.GraphicsPath
    $path.AddEllipse(19, 19, 70, 70)
    $glass = New-Object Drawing.Drawing2D.PathGradientBrush $path
    $glass.CenterColor = [Drawing.Color]::White
    $glass.SurroundColors = [Drawing.Color[]]@((C 0xd9 0xec 0xfb))
    $glass.CenterPoint = [Drawing.PointF]::new(46, 42)
    $g.FillPath($glass, $path)

    if ($events) {
        # the event list: a card with a header and three rows, each with its level's dot
        $card = New-Object Drawing.Drawing2D.GraphicsPath; RoundRect $card 31 33 46 42 5
        $g.FillPath((New-Object Drawing.SolidBrush (C 0xff 0xff 0xff)), $card)
        $g.DrawPath((New-Object Drawing.Pen (C 0x9c 0xc5 0xec), 1.5), $card)
        $head = New-Object Drawing.Drawing2D.GraphicsPath; RoundRect $head 31 33 46 10 5
        $g.FillPath((New-Object Drawing.SolidBrush (C 0x2f 0x86 0xe6)), $head)
        $g.FillRectangle((New-Object Drawing.SolidBrush (C 0x2f 0x86 0xe6)), 31, 38, 46, 5)
        $rows = @(@(49, (C 0xe0 0x3b 0x3b)), @(58.5, (C 0xf2 0xa9 0x1d)), @(68, (C 0x2f 0x86 0xe6)))
        $line = New-Object Drawing.Pen (C 0xa9 0xb8 0xc8), 3.2
        $line.StartCap = [Drawing.Drawing2D.LineCap]::Round; $line.EndCap = [Drawing.Drawing2D.LineCap]::Round
        foreach ($r in $rows) {
            $g.FillEllipse((New-Object Drawing.SolidBrush $r[1]), 35, $r[0] - 3.5, 7, 7)
            $g.DrawLine($line, 47, $r[0], 71, $r[0])
        }
    } else {
        $glint = New-Object Drawing.Pen ([Drawing.Color]::White), 6
        $glint.StartCap = [Drawing.Drawing2D.LineCap]::Round; $glint.EndCap = [Drawing.Drawing2D.LineCap]::Round
        $g.DrawArc($glint, 28, 28, 52, 52, 200, 60)
    }
    $g.Dispose()
    return $b
}

function Write-Ico([string]$out, [bool]$events, [bool]$darkHandle) {
    $sizes = 16, 20, 24, 32, 40, 48, 64, 256
    $pngs = foreach ($s in $sizes) { $b = Render $s $events $darkHandle; $ms = New-Object IO.MemoryStream; $b.Save($ms, [Drawing.Imaging.ImageFormat]::Png); $b.Dispose(); , $ms.ToArray() }
    $w = New-Object IO.BinaryWriter ([IO.File]::Create($out))
    $w.Write([int16]0); $w.Write([int16]1); $w.Write([int16]$sizes.Count)
    $offset = 6 + 16 * $sizes.Count
    for ($i = 0; $i -lt $sizes.Count; $i++) {
        $d = [byte]$(if ($sizes[$i] -ge 256) { 0 } else { $sizes[$i] })
        $w.Write($d); $w.Write($d); $w.Write([byte]0); $w.Write([byte]0)
        $w.Write([int16]1); $w.Write([int16]32); $w.Write([int32]$pngs[$i].Length); $w.Write([int32]$offset)
        $offset += $pngs[$i].Length
    }
    foreach ($p in $pngs) { $w.Write($p) }
    $w.Close()
    "wrote $out ($((Get-Item $out).Length) bytes)"
}

Write-Ico (Join-Path $PSScriptRoot 'app.ico') $true $false
Write-Ico (Join-Path $PSScriptRoot 'search.ico') $false $true
