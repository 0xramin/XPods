param(
    [Parameter(Mandatory = $true)]
    [string]$SourceDir,
    [int]$Step = 1,
    [int]$Fps = 48
)
$ErrorActionPreference = 'Stop'

if ($Step -lt 1) { throw "Step must be >= 1" }
if ($Fps -lt 1 -or $Fps -gt 120) { throw "Fps must be 1..120" }

$root = Split-Path -Parent $PSScriptRoot
$modelsDst = Join-Path $root 'assets\models'
$animDst = Join-Path $root 'assets\anim'

New-Item -ItemType Directory -Force $modelsDst | Out-Null
New-Item -ItemType Directory -Force $animDst | Out-Null

# 1. Copy static PNG renders (12 models)
$staticMap = @(
    @{ Src = 'AirPods-Summary\AirPods-1_0220.png';            Dst = '0220.png' },
    @{ Src = 'AirPods-Summary\AirPods-2_0f20.png';            Dst = '0f20.png' },
    @{ Src = 'AirPods-Summary\AirPods-3_1320.png';            Dst = '1320.png' },
    @{ Src = 'AirPods-Summary\AirPods-4_1920.png';            Dst = '1920.png' },
    @{ Src = 'AirPods-Summary\AirPods-4-ANC_1b20.png';        Dst = '1b20.png' },
    @{ Src = 'Headphones\4c00\3020.png';                      Dst = '3020.png' },
    @{ Src = 'AirPods-Summary\AirPods-Pro-1_0e20.png';        Dst = '0e20.png' },
    @{ Src = 'AirPods-Summary\AirPods-Pro-2-Lightning_1420.png'; Dst = '1420.png' },
    @{ Src = 'AirPods-Summary\AirPods-Pro-2-USBC_2420.png';   Dst = '2420.png' },
    @{ Src = 'AirPods-Summary\AirPods-Pro-3_2720.png';        Dst = '2720.png' },
    @{ Src = 'AirPods-Summary\AirPods-Max_0a20.png';          Dst = '0a20.png' },
    @{ Src = 'AirPods-Summary\AirPods-Max-USBC_1f20.png';     Dst = '1f20.png' }
)

$staticBytes = 0L
foreach ($item in $staticMap) {
    $srcPath = Join-Path $SourceDir $item.Src
    $dstPath = Join-Path $modelsDst $item.Dst
    if (-not (Test-Path -LiteralPath $srcPath)) {
        throw "Missing static asset: $srcPath"
    }
    Copy-Item -LiteralPath $srcPath -Destination $dstPath -Force
    $staticBytes += (Get-Item -LiteralPath $dstPath).Length
}
Write-Host ("Copied {0} static model PNGs ({1:N1} KB total)" -f $staticMap.Count, ($staticBytes / 1KB))

function Get-PngSize([byte[]]$bytes) {
    if ($bytes.Length -lt 24) { throw "PNG too small" }
    # Verify PNG signature: 89 50 4E 47 0D 0A 1A 0A
    if ($bytes[0] -ne 0x89 -or $bytes[1] -ne 0x50 -or $bytes[2] -ne 0x4E -or $bytes[3] -ne 0x47) {
        throw "Invalid PNG signature"
    }
    # Big-endian width (16..19) and height (20..23) in IHDR
    $w = ([uint32]$bytes[16] -shl 24) -bor ([uint32]$bytes[17] -shl 16) -bor ([uint32]$bytes[18] -shl 8) -bor [uint32]$bytes[19]
    $h = ([uint32]$bytes[20] -shl 24) -bor ([uint32]$bytes[21] -shl 16) -bor ([uint32]$bytes[22] -shl 8) -bor [uint32]$bytes[23]
    return @([uint16]$w, [uint16]$h)
}

# 2. Pack 7 .wpa animation bundles
$animMap = @(
    @{ Src = 'Animations\AirPods-2_0f20';     Dst = '0f20.wpa' },
    @{ Src = 'Animations\AirPods-3_1320';     Dst = '1320.wpa' },
    @{ Src = 'Animations\AirPods-4_1920';     Dst = '1920.wpa' },
    @{ Src = 'Animations\AirPods-Pro-1_0e20'; Dst = '0e20.wpa' },
    @{ Src = 'Animations\AirPods-Pro-2_1420'; Dst = '1420.wpa' },
    @{ Src = 'Animations\AirPods-Pro-3_2720'; Dst = '2720.wpa' },
    @{ Src = 'Animations\AirPods-Max_0a20';   Dst = '0a20.wpa' }
)

$animTotalBytes = 0L
foreach ($entry in $animMap) {
    $srcDir = Join-Path $SourceDir $entry.Src
    if (-not (Test-Path -LiteralPath $srcDir)) {
        throw "Missing animation directory: $srcDir"
    }
    $allFrames = Get-ChildItem -LiteralPath $srcDir -Filter '*.png' -File | Sort-Object Name
    if ($allFrames.Count -eq 0) {
        throw "No PNG frames found in $srcDir"
    }
    $selected = @()
    for ($i = 0; $i -lt $allFrames.Count; $i += $Step) {
        $selected += $allFrames[$i]
    }
    $count = $selected.Count
    if ($count -gt 720) {
        throw "Too many frames ($count) in $srcDir"
    }

    $frameData = New-Object 'byte[][]' $count
    for ($i = 0; $i -lt $count; $i++) {
        $frameData[$i] = [System.IO.File]::ReadAllBytes($selected[$i].FullName)
    }

    $dims = Get-PngSize $frameData[0]
    [uint16]$w = $dims[0]
    [uint16]$h = $dims[1]

    $dstPath = Join-Path $animDst $entry.Dst
    $fs = [System.IO.File]::Open($dstPath, [System.IO.FileMode]::Create, [System.IO.FileAccess]::Write, [System.IO.FileShare]::None)
    $bw = New-Object System.IO.BinaryWriter($fs)
    try {
        # 16-byte header
        $bw.Write([byte[]]@(0x57, 0x50, 0x41, 0x31)) # "WPA1"
        $bw.Write([uint16]$w)
        $bw.Write([uint16]$h)
        $bw.Write([uint16]$count)
        $bw.Write([uint16]$Fps)
        $bw.Write([uint32]0) # reserved

        # Index table (frame_count * 8 bytes)
        [uint32]$offset = 16 + ($count * 8)
        for ($i = 0; $i -lt $count; $i++) {
            [uint32]$sz = $frameData[$i].Length
            $bw.Write($offset)
            $bw.Write($sz)
            $offset += $sz
        }

        # Raw PNG payloads
        for ($i = 0; $i -lt $count; $i++) {
            $bw.Write($frameData[$i])
        }
    } finally {
        $bw.Dispose()
        $fs.Dispose()
    }

    $outLen = (Get-Item -LiteralPath $dstPath).Length
    $animTotalBytes += $outLen
    Write-Host ("Packed {0}: {1}x{2}, {3} frames @ {4} fps, {5:N1} KB" -f $entry.Dst, $w, $h, $count, $Fps, ($outLen / 1KB))
}

Write-Host ("Total assets: static {0:N1} KB + anim {1:N1} KB = {2:N1} KB" -f ($staticBytes / 1KB), ($animTotalBytes / 1KB), (($staticBytes + $animTotalBytes) / 1KB))
