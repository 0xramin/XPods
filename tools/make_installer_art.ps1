# Generates multi-DPI 24-bit BMP artwork for installer\XPods.iss (Inno Setup 6).
# Uses only built-in .NET System.Drawing (GDI+) and assets\models\2720.png.
param(
    [string]$PreviewDir = ''
)
$ErrorActionPreference = 'Stop'

Add-Type -AssemblyName System.Drawing

$root = Split-Path -Parent $PSScriptRoot
$podPath = Join-Path $root 'assets\models\2720.png'
$outDir = Join-Path $root 'installer'
if (-not (Test-Path -LiteralPath $podPath)) {
    throw "Source asset not found: $podPath"
}
New-Item -ItemType Directory -Force -Path $outDir | Out-Null
if ($PreviewDir) {
    New-Item -ItemType Directory -Force -Path $PreviewDir | Out-Null
}

function New-RoundedRectPath([float]$x, [float]$y, [float]$w, [float]$h, [float]$r) {
    $d = $r * 2.0
    $gp = New-Object System.Drawing.Drawing2D.GraphicsPath
    $gp.AddArc($x, $y, $d, $d, 180, 90)
    $gp.AddArc($x + $w - $d, $y, $d, $d, 270, 90)
    $gp.AddArc($x + $w - $d, $y + $h - $d, $d, $d, 0, 90)
    $gp.AddArc($x, $y + $h - $d, $d, $d, 90, 90)
    $gp.CloseFigure()
    return $gp
}

function Get-OpaqueBounds([System.Drawing.Bitmap]$bmp) {
    $minX = $bmp.Width
    $minY = $bmp.Height
    $maxX = -1
    $maxY = -1
    for ($y = 0; $y -lt $bmp.Height; $y++) {
        for ($x = 0; $x -lt $bmp.Width; $x++) {
            if ($bmp.GetPixel($x, $y).A -gt 10) {
                if ($x -lt $minX) { $minX = $x }
                if ($y -lt $minY) { $minY = $y }
                if ($x -gt $maxX) { $maxX = $x }
                if ($y -gt $maxY) { $maxY = $y }
            }
        }
    }
    if ($maxX -lt $minX -or $maxY -lt $minY) {
        return [System.Drawing.Rectangle]::new(0, 0, $bmp.Width, $bmp.Height)
    }
    return [System.Drawing.Rectangle]::new($minX, $minY, ($maxX - $minX + 1), ($maxY - $minY + 1))
}

function Save-Bmp24([System.Drawing.Bitmap]$src, [string]$bmpPath, [string]$previewName) {
    $dst = New-Object System.Drawing.Bitmap($src.Width, $src.Height, [System.Drawing.Imaging.PixelFormat]::Format24bppRgb)
    $g = [System.Drawing.Graphics]::FromImage($dst)
    try {
        $g.CompositingQuality = [System.Drawing.Drawing2D.CompositingQuality]::HighQuality
        $g.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
        $g.DrawImage($src, 0, 0, $src.Width, $src.Height)
    } finally {
        $g.Dispose()
    }
    try {
        $dst.Save($bmpPath, [System.Drawing.Imaging.ImageFormat]::Bmp)
        if ($PreviewDir -and $previewName) {
            $dst.Save((Join-Path $PreviewDir $previewName), [System.Drawing.Imaging.ImageFormat]::Png)
        }
    } finally {
        $dst.Dispose()
    }
}

function Render-Sidebar([int]$w, [int]$h, [float]$scale, [System.Drawing.Bitmap]$pod, [System.Drawing.Rectangle]$crop) {
    $bmp = New-Object System.Drawing.Bitmap($w, $h, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    try {
        $g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::AntiAlias
        $g.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
        $g.CompositingQuality = [System.Drawing.Drawing2D.CompositingQuality]::HighQuality
        $g.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality
        $g.TextRenderingHint = [System.Drawing.Text.TextRenderingHint]::AntiAliasGridFit

        # Vertical soft cool-light gradient: #F8FAFD -> #E9F1FB
        $topCol = [System.Drawing.Color]::FromArgb(255, 248, 250, 253)
        $botCol = [System.Drawing.Color]::FromArgb(255, 233, 241, 251)
        $rect = [System.Drawing.RectangleF]::new(0, 0, $w, $h)
        $grad = New-Object System.Drawing.Drawing2D.LinearGradientBrush($rect, $topCol, $botCol, 90.0)
        $g.FillRectangle($grad, $rect)
        $grad.Dispose()

        # Gentle radial white highlight behind AirPods (cx=50%, cy=36%)
        $glowPath = New-Object System.Drawing.Drawing2D.GraphicsPath
        $glowW = $w * 1.15
        $glowH = $w * 1.15
        $glowPath.AddEllipse(($w - $glowW) / 2.0, ($h * 0.36) - ($glowH / 2.0), $glowW, $glowH)
        $pgb = New-Object System.Drawing.Drawing2D.PathGradientBrush($glowPath)
        $pgb.CenterColor = [System.Drawing.Color]::FromArgb(217, 255, 255, 255)
        $pgb.SurroundColors = @([System.Drawing.Color]::FromArgb(0, 255, 255, 255))
        $g.FillPath($pgb, $glowPath)
        $pgb.Dispose()
        $glowPath.Dispose()

        # Subtle ambient shadow ellipse beneath AirPods
        $shPath = New-Object System.Drawing.Drawing2D.GraphicsPath
        $shW = $w * 0.48
        $shH = 13.0 * $scale
        $shX = ($w - $shW) / 2.0
        $shY = $h * 0.532
        $shPath.AddEllipse($shX, $shY, $shW, $shH)
        $shBrush = New-Object System.Drawing.Drawing2D.PathGradientBrush($shPath)
        $shBrush.CenterColor = [System.Drawing.Color]::FromArgb(38, 15, 23, 42)
        $shBrush.SurroundColors = @([System.Drawing.Color]::FromArgb(0, 15, 23, 42))
        $g.FillPath($shBrush, $shPath)
        $shBrush.Dispose()
        $shPath.Dispose()

        # AirPods product image (fit ~70% width, y within 13%..56%, aspect preserved)
        $maxW = $w * 0.70
        $maxH = $h * 0.42
        $ratio = [Math]::Min($maxW / $crop.Width, $maxH / $crop.Height)
        $drawW = $crop.Width * $ratio
        $drawH = $crop.Height * $ratio
        $drawX = ($w - $drawW) / 2.0
        $drawY = ($h * 0.13) + ($maxH - $drawH) / 2.0
        $destRect = [System.Drawing.RectangleF]::new($drawX, $drawY, $drawW, $drawH)
        $g.DrawImage($pod, $destRect, [System.Drawing.RectangleF]$crop, [System.Drawing.GraphicsUnit]::Pixel)

        # Centered brand title: XPods
        $sf = New-Object System.Drawing.StringFormat
        $sf.Alignment = [System.Drawing.StringAlignment]::Center
        $sf.LineAlignment = [System.Drawing.StringAlignment]::Near

        $titleFont = New-Object System.Drawing.Font('Segoe UI', (26.0 * $scale), [System.Drawing.FontStyle]::Bold, [System.Drawing.GraphicsUnit]::Pixel)
        $titleBrush = New-Object System.Drawing.SolidBrush([System.Drawing.Color]::FromArgb(255, 15, 23, 42))
        $g.DrawString('XPods', $titleFont, $titleBrush, [System.Drawing.RectangleF]::new(0, $h * 0.65, $w, 40.0 * $scale), $sf)
        $titleBrush.Dispose()
        $titleFont.Dispose()

        # Subtitle: AirPods for Windows
        $subFont = New-Object System.Drawing.Font('Segoe UI', (12.0 * $scale), [System.Drawing.FontStyle]::Regular, [System.Drawing.GraphicsUnit]::Pixel)
        $subBrush = New-Object System.Drawing.SolidBrush([System.Drawing.Color]::FromArgb(255, 71, 85, 105))
        $g.DrawString('AirPods for Windows', $subFont, $subBrush, [System.Drawing.RectangleF]::new(0, $h * 0.755, $w, 24.0 * $scale), $sf)
        $subBrush.Dispose()
        $subFont.Dispose()
        $sf.Dispose()

        # Minimal Windows 11 accent pill (#0067C0)
        $pillW = 28.0 * $scale
        $pillH = 3.0 * $scale
        $pillPath = New-RoundedRectPath (($w - $pillW) / 2.0) ($h * 0.83) $pillW $pillH ($pillH / 2.0)
        $pillBrush = New-Object System.Drawing.SolidBrush([System.Drawing.Color]::FromArgb(255, 0, 103, 192))
        $g.FillPath($pillBrush, $pillPath)
        $pillBrush.Dispose()
        $pillPath.Dispose()

        # Crisp 1px right-edge hairline separator (#E2E8F0)
        $sepBrush = New-Object System.Drawing.SolidBrush([System.Drawing.Color]::FromArgb(255, 226, 232, 240))
        $g.FillRectangle($sepBrush, $w - 1, 0, 1, $h)
        $sepBrush.Dispose()
    } finally {
        $g.Dispose()
    }
    return $bmp
}

function Render-Header([int]$size, [float]$scale, [System.Drawing.Bitmap]$pod, [System.Drawing.Rectangle]$crop) {
    $bmp = New-Object System.Drawing.Bitmap($size, $size, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    try {
        $g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::AntiAlias
        $g.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
        $g.CompositingQuality = [System.Drawing.Drawing2D.CompositingQuality]::HighQuality
        $g.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality

        # Pure white background to blend into Inno Setup 6 header bar
        $g.Clear([System.Drawing.Color]::White)

        # Soft rounded card (#F1F6FD fill, 1px #D8E4F5 border)
        $inset = 3.0 * $scale
        $cardSize = $size - ($inset * 2.0)
        $radius = 11.0 * $scale
        $cardPath = New-RoundedRectPath $inset $inset $cardSize $cardSize $radius
        $cardFill = New-Object System.Drawing.SolidBrush([System.Drawing.Color]::FromArgb(255, 241, 246, 253))
        $cardPen = New-Object System.Drawing.Pen([System.Drawing.Color]::FromArgb(255, 203, 217, 236), [Math]::Max(1.0, 1.0 * $scale))
        $g.FillPath($cardFill, $cardPath)
        $g.DrawPath($cardPen, $cardPath)
        $cardPen.Dispose()
        $cardFill.Dispose()
        $cardPath.Dispose()

        # AirPods product image centered with generous inner padding
        $pad = 7.0 * $scale
        $maxW = $cardSize - ($pad * 2.0)
        $maxH = $cardSize - ($pad * 2.0)
        $ratio = [Math]::Min($maxW / $crop.Width, $maxH / $crop.Height)
        $drawW = $crop.Width * $ratio
        $drawH = $crop.Height * $ratio
        $drawX = $inset + ($cardSize - $drawW) / 2.0
        $drawY = $inset + ($cardSize - $drawH) / 2.0
        $g.DrawImage($pod, [System.Drawing.RectangleF]::new($drawX, $drawY, $drawW, $drawH),
                     [System.Drawing.RectangleF]$crop, [System.Drawing.GraphicsUnit]::Pixel)
    } finally {
        $g.Dispose()
    }
    return $bmp
}

$podBmp = New-Object System.Drawing.Bitmap($podPath)
try {
    $crop = Get-OpaqueBounds $podBmp
    Write-Host "Loaded $podPath ($($podBmp.Width)x$($podBmp.Height), opaque bounds $($crop.Width)x$($crop.Height) at $($crop.X),$($crop.Y))"

    $s200 = Render-Sidebar 328 628 2.0 $podBmp $crop
    Save-Bmp24 $s200 (Join-Path $outDir 'wizard-sidebar-200.bmp') 'wizard-sidebar-200.png'
    $s200.Dispose()

    $s100 = Render-Sidebar 164 314 1.0 $podBmp $crop
    Save-Bmp24 $s100 (Join-Path $outDir 'wizard-sidebar-100.bmp') 'wizard-sidebar-100.png'
    $s100.Dispose()

    $h200 = Render-Header 110 2.0 $podBmp $crop
    Save-Bmp24 $h200 (Join-Path $outDir 'wizard-header-200.bmp') 'wizard-header-200.png'
    $h200.Dispose()

    $h100 = Render-Header 55 1.0 $podBmp $crop
    Save-Bmp24 $h100 (Join-Path $outDir 'wizard-header-100.bmp') 'wizard-header-100.png'
    $h100.Dispose()
} finally {
    $podBmp.Dispose()
}

foreach ($name in 'wizard-sidebar-100.bmp', 'wizard-sidebar-200.bmp', 'wizard-header-100.bmp', 'wizard-header-200.bmp') {
    $p = Join-Path $outDir $name
    $b = New-Object System.Drawing.Bitmap($p)
    try {
        Write-Host ("{0,-24} {1}x{2}  {3}  {4:N1} KB" -f $name, $b.Width, $b.Height, $b.PixelFormat, ((Get-Item $p).Length / 1KB))
    } finally {
        $b.Dispose()
    }
}
