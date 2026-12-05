# Regenerates the artwork: the WiX UI pictures (installer\dialog.bmp, installer\banner.bmp) and the
# app / file icon (StlQuickView.ico). Sizes follow WixUI: dialog 493x312 (text starts at x=180),
# banner 493x58 (title on the left).
# Colours follow the 2.0 viewer: graphite chrome, a silver-grey model and one amber accent.
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
$D = [System.Drawing.Drawing2D.SmoothingMode]::AntiAlias

function Rgb($r, $g, $b, $a = 255) { [Drawing.Color]::FromArgb($a, $r, $g, $b) }
$Graphite = Rgb 27 32 39; $Deep = Rgb 16 19 24; $Rule = Rgb 46 54 64; $Amber = Rgb 255 181 71
$Top = Rgb 228 231 235; $Left = Rgb 146 154 166; $Right = Rgb 188 194 203

function Draw-Cube([Drawing.Graphics]$g, [float]$cx, [float]$cy, [float]$s) {
    $k = [float]0.866 * $s; $h = $s / 2
    $pt = { param($x, $y) New-Object Drawing.PointF ([float]$x), ([float]$y) }
    $g.FillPolygon((New-Object Drawing.SolidBrush $Top), [Drawing.PointF[]]@((& $pt $cx ($cy - $s)), (& $pt ($cx + $k) ($cy - $h)), (& $pt $cx $cy), (& $pt ($cx - $k) ($cy - $h))))
    $g.FillPolygon((New-Object Drawing.SolidBrush $Left), [Drawing.PointF[]]@((& $pt ($cx - $k) ($cy - $h)), (& $pt $cx $cy), (& $pt $cx ($cy + $s)), (& $pt ($cx - $k) ($cy + $h))))
    $g.FillPolygon((New-Object Drawing.SolidBrush $Right), [Drawing.PointF[]]@((& $pt $cx $cy), (& $pt ($cx + $k) ($cy - $h)), (& $pt ($cx + $k) ($cy + $h)), (& $pt $cx ($cy + $s))))
}

# Faint square grid, like the viewer's floor and build plate.
function Draw-Grid([Drawing.Graphics]$g, [Drawing.RectangleF]$area, [float]$step, [int]$alpha) {
    $pen = New-Object Drawing.Pen (Rgb 255 255 255 $alpha), 1
    $g.SetClip($area)
    for ($x = $area.Left + $step / 2; $x -lt $area.Right; $x += $step) { $g.DrawLine($pen, $x, $area.Top, $x, $area.Bottom) }
    for ($y = $area.Top + $step / 2; $y -lt $area.Bottom; $y += $step) { $g.DrawLine($pen, $area.Left, $y, $area.Right, $y) }
    $g.ResetClip()
}

function New-Canvas($w, $h) {
    $bmp = New-Object Drawing.Bitmap $w, $h, ([Drawing.Imaging.PixelFormat]::Format24bppRgb)
    $g = [Drawing.Graphics]::FromImage($bmp)
    $g.SmoothingMode = $D
    $g.TextRenderingHint = [Drawing.Text.TextRenderingHint]::AntiAliasGridFit
    $g.Clear([Drawing.Color]::White)
    return $bmp, $g
}

$out = $PSScriptRoot

# Dialog: graphite side panel, white content area, an amber edge between them.
$bmp, $g = New-Canvas 493 312
$panel = New-Object Drawing.RectangleF 0, 0, 168, 312
$g.FillRectangle((New-Object Drawing.Drawing2D.LinearGradientBrush $panel, $Graphite, $Deep, 90), $panel)
Draw-Grid $g $panel 21 10
$g.FillEllipse((New-Object Drawing.SolidBrush (Rgb 255 255 255 18)), 34, 74, 100, 100)
$g.FillEllipse((New-Object Drawing.SolidBrush (Rgb 0 0 0 70)), 48, 170, 72, 10)
Draw-Cube $g 84 124 40
$center = New-Object Drawing.StringFormat; $center.Alignment = 'Center'
$g.DrawString('STL Quick View', (New-Object Drawing.Font 'Segoe UI Semibold', 12, ([Drawing.FontStyle]::Regular), ([Drawing.GraphicsUnit]::Pixel)), (New-Object Drawing.SolidBrush (Rgb 236 239 242)), (New-Object Drawing.RectangleF 0, 214, 168, 22), $center)
$g.DrawString('STL / 3MF / OBJ / PLY', (New-Object Drawing.Font 'Segoe UI', 11, ([Drawing.FontStyle]::Regular), ([Drawing.GraphicsUnit]::Pixel)), (New-Object Drawing.SolidBrush (Rgb 150 160 172)), (New-Object Drawing.RectangleF 0, 238, 168, 20), $center)
$g.FillRectangle((New-Object Drawing.SolidBrush $Amber), 168, 0, 3, 312)
$bmp.Save((Join-Path $out 'dialog.bmp'), [Drawing.Imaging.ImageFormat]::Bmp)
$g.Dispose(); $bmp.Dispose()

# Banner: white title area, graphite badge with the cube on the right.
$bmp, $g = New-Canvas 493 58
$badge = New-Object Drawing.Drawing2D.GraphicsPath
$badge.AddPolygon([Drawing.PointF[]]@((New-Object Drawing.PointF 404, 0), (New-Object Drawing.PointF 493, 0), (New-Object Drawing.PointF 493, 58), (New-Object Drawing.PointF 380, 58)))
$g.FillPath((New-Object Drawing.Drawing2D.LinearGradientBrush (New-Object Drawing.RectangleF 380, 0, 113, 58), $Graphite, $Deep, 0), $badge)
$g.SetClip($badge); Draw-Grid $g (New-Object Drawing.RectangleF 380, 0, 113, 58) 14 12; $g.ResetClip()
$g.FillPolygon((New-Object Drawing.SolidBrush $Amber), [Drawing.PointF[]]@((New-Object Drawing.PointF 401, 0), (New-Object Drawing.PointF 404, 0), (New-Object Drawing.PointF 380, 58), (New-Object Drawing.PointF 377, 58)))
Draw-Cube $g 450 29 16
$bmp.Save((Join-Path $out 'banner.bmp'), [Drawing.Imaging.ImageFormat]::Bmp)
$g.Dispose(); $bmp.Dispose()

# Icon (app and model files): a graphite page with an amber folded corner and the silver cube,
# drawn on a 256 grid and scaled to each size; every size is stored as a PNG frame.
function Draw-Icon([Drawing.Graphics]$g) {
    $page = New-Object Drawing.Drawing2D.GraphicsPath
    $page.AddPolygon([Drawing.PointF[]]@((New-Object Drawing.PointF 52, 10), (New-Object Drawing.PointF 168, 10),
        (New-Object Drawing.PointF 220, 62), (New-Object Drawing.PointF 220, 246), (New-Object Drawing.PointF 52, 246)))
    $g.FillPath((New-Object Drawing.SolidBrush $Graphite), $page)
    $g.DrawPath((New-Object Drawing.Pen $Rule, 6), $page)
    $g.FillPolygon((New-Object Drawing.SolidBrush $Amber), [Drawing.PointF[]]@((New-Object Drawing.PointF 168, 10),
        (New-Object Drawing.PointF 220, 62), (New-Object Drawing.PointF 168, 62)))
    Draw-Cube $g 136 150 62
}
$sizes = 16, 24, 32, 48, 64, 128, 256
$frames = foreach ($size in $sizes) {
    $bmp = New-Object Drawing.Bitmap $size, $size, ([Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [Drawing.Graphics]::FromImage($bmp)
    $g.SmoothingMode = $D
    $g.PixelOffsetMode = [Drawing.Drawing2D.PixelOffsetMode]::HighQuality
    $g.ScaleTransform($size / 256.0, $size / 256.0)
    Draw-Icon $g
    $stream = New-Object IO.MemoryStream
    $bmp.Save($stream, [Drawing.Imaging.ImageFormat]::Png)
    $g.Dispose(); $bmp.Dispose()
    , $stream.ToArray()
}
$ico = New-Object IO.MemoryStream
$writer = New-Object IO.BinaryWriter $ico
$writer.Write([uint16]0); $writer.Write([uint16]1); $writer.Write([uint16]$sizes.Count)
$offset = 6 + 16 * $sizes.Count
for ($i = 0; $i -lt $sizes.Count; $i++) {
    $side = if ($sizes[$i] -ge 256) { 0 } else { $sizes[$i] }
    $writer.Write([byte]$side); $writer.Write([byte]$side); $writer.Write([byte]0); $writer.Write([byte]0)
    $writer.Write([uint16]1); $writer.Write([uint16]32)
    $writer.Write([uint32]$frames[$i].Length); $writer.Write([uint32]$offset)
    $offset += $frames[$i].Length
}
foreach ($frame in $frames) { $writer.Write([byte[]]$frame) }
$writer.Flush()
[IO.File]::WriteAllBytes((Join-Path (Split-Path $out) 'StlQuickView.ico'), $ico.ToArray())
Write-Host "Wrote dialog.bmp, banner.bmp and StlQuickView.ico"
