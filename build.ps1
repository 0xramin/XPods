# Builds XPods (strict C99 + yappologistic/CUI), runs tests, stages .build\publish,
# and optionally packs dist\XPods-Setup.exe with Inno Setup 6.
param(
    [switch]$SkipNative,
    [switch]$SkipInstaller,
    [switch]$SkipTests,
    [string]$Version = '1.0.0'
)
$ErrorActionPreference = 'Stop'

$Version = $Version -replace '^[vV]', ''
if ($Version -notmatch '^\d+\.\d+\.\d+$') {
    throw "Invalid version '$Version' (expected X.Y.Z)"
}
$root = $PSScriptRoot
$build = Join-Path $root '.build'
$cmakeBuild = Join-Path $root 'build'
$shell = (Get-Process -Id $PID).Path

function Invoke-Script([string]$Script) {
    & $shell -NoProfile -File (Join-Path $root $Script)
    if ($LASTEXITCODE -ne 0) {
        throw "$Script failed ($LASTEXITCODE)"
    }
}

function Find-VcVars64 {
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    if (Test-Path $vswhere) {
        $install = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        if ($install) {
            $cand = Join-Path $install 'VC\Auxiliary\Build\vcvars64.bat'
            if (Test-Path $cand) { return $cand }
        }
    }
    $editions = 'Community', 'Professional', 'Enterprise', 'BuildTools'
    foreach ($ed in $editions) {
        $cand = "${env:ProgramFiles}\Microsoft Visual Studio\2022\$ed\VC\Auxiliary\Build\vcvars64.bat"
        if (Test-Path $cand) { return $cand }
    }
    throw 'Could not locate Visual Studio 2022 vcvars64.bat'
}

if (-not $SkipNative) {
    $nativeBin = Join-Path $build 'native\bin'
    $fetched = 'dpdfnet2_48khz_hr', 'dpdfnet8_48khz_hr', 'fastenhancer48k_t', 'fastenhancer48k_b', 'fastenhancer48k_s',
        'fastenhancer48k_m', 'fastenhancer48k_l', 'gtcrn_simple', 'fevd_gtcrn_spec'
    $native = @(
        @{ Script = 'native\build-ffmpeg.ps1'; Outputs = 'avcodec-61.dll', 'avutil-59.dll', 'swresample-5.dll' },
        @{ Script = 'native\build-rnnoise.ps1'; Outputs = 'rnnoise.dll' },
        @{ Script = 'native\build-deepfilter.ps1'; Outputs = 'deepfilter.dll', 'DeepFilterNet3_onnx.tar.gz' },
        @{ Script = 'native\build-webrtc-apm.ps1'; Outputs = 'webrtc_apm.dll' },
        @{ Script = 'native\fetch-models.ps1'; Outputs = @('onnxruntime.dll') + ($fetched | ForEach-Object { "models\$_.onnx" }) },
        @{ Script = 'native\export-models.ps1'; Outputs = 'models\nsnet2_48k.onnx' }
    )
    foreach ($step in $native) {
        foreach ($output in $step.Outputs) {
            if (-not (Test-Path (Join-Path $nativeBin $output))) {
                Invoke-Script $step.Script
                break
            }
        }
    }
}

$vcvars = Find-VcVars64
Write-Host "Using vcvars64: $vcvars"
cmd /c "call `"$vcvars`" >nul && cd /d `"$root`" && cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DXPODS_VERSION_OVERRIDE=$Version && cmake --build build --parallel"
if ($LASTEXITCODE -ne 0) {
    throw "CMake build failed ($LASTEXITCODE)"
}

if (-not $SkipTests) {
    foreach ($t in 'xpods_tests.exe', 'xpods_core_tests.exe', 'xpods_audio_tests.exe', 'xpods_ui_tests.exe') {
        $exe = Join-Path $cmakeBuild $t
        Write-Host "--- Running $t ---"
        & $exe
        if ($LASTEXITCODE -ne 0) {
            throw "$t failed ($LASTEXITCODE)"
        }
    }
}

function Copy-FileSafe([string]$Src, [string]$Dst) {
    try {
        Copy-Item -Force $Src $Dst -ErrorAction Stop
    } catch {
        Write-Warning "Skipped locked file $Dst ($($_.Exception.Message))"
    }
}

function Copy-StagedFiles([string]$Dest, [string]$Label) {
    if ($Label -ne 'portable') {
        try {
            if (Test-Path $Dest) {
                Remove-Item $Dest -Recurse -Force -ErrorAction Stop
            }
        } catch {
            Write-Warning "Could not clean $Dest (a file may be in use, e.g. XPods.exe running). Skipping $Label staging."
            return $false
        }
    }
    New-Item -ItemType Directory -Force $Dest | Out-Null
    Copy-FileSafe (Join-Path $cmakeBuild 'xpods.exe') (Join-Path $Dest 'XPods.exe')
    Copy-FileSafe (Join-Path $cmakeBuild 'xpods-svc.exe') (Join-Path $Dest 'XPods.Service.exe')
    Copy-FileSafe (Join-Path $cmakeBuild 'xpods_native.dll') (Join-Path $Dest 'xpods_native.dll')
    Copy-FileSafe (Join-Path $root 'LICENSE') (Join-Path $Dest 'LICENSE.txt')
    Copy-FileSafe (Join-Path $root 'THIRD-PARTY-NOTICES.txt') (Join-Path $Dest 'THIRD-PARTY-NOTICES.txt')

    $nativeBin = Join-Path $build 'native\bin'
    if (Test-Path $nativeBin) {
        Get-ChildItem -Path $nativeBin -Filter '*.dll' -File | ForEach-Object {
            Copy-FileSafe $_.FullName (Join-Path $Dest $_.Name)
        }
        $dfn = Join-Path $nativeBin 'DeepFilterNet3_onnx.tar.gz'
        if (Test-Path $dfn) {
            Copy-FileSafe $dfn (Join-Path $Dest 'DeepFilterNet3_onnx.tar.gz')
        }
        $modelsSrc = Join-Path $nativeBin 'models'
        if (Test-Path $modelsSrc) {
            $modelsDst = Join-Path $Dest 'models'
            New-Item -ItemType Directory -Force $modelsDst | Out-Null
            Get-ChildItem -Path $modelsSrc -Filter '*.onnx' -File | ForEach-Object {
                Copy-FileSafe $_.FullName (Join-Path $modelsDst $_.Name)
            }
        }
    }

    $assetsSrc = Join-Path $root 'assets'
    if (Test-Path $assetsSrc) {
        $amSrc = Join-Path $assetsSrc 'models'
        if (Test-Path $amSrc) {
            $amDst = Join-Path $Dest 'assets\models'
            New-Item -ItemType Directory -Force $amDst | Out-Null
            $amFiles = Get-ChildItem -Path $amSrc -Filter '*.png' -File
            $amBytes = 0L
            foreach ($f in $amFiles) {
                Copy-FileSafe $f.FullName (Join-Path $amDst $f.Name)
                $amBytes += $f.Length
            }
            Write-Host ("  assets\models: {0} PNG(s), {1:N1} KB" -f $amFiles.Count, ($amBytes / 1KB))
        }
        $aaSrc = Join-Path $assetsSrc 'anim'
        if (Test-Path $aaSrc) {
            $aaDst = Join-Path $Dest 'assets\anim'
            New-Item -ItemType Directory -Force $aaDst | Out-Null
            $aaFiles = Get-ChildItem -Path $aaSrc -Filter '*.wpa' -File
            $aaBytes = 0L
            foreach ($f in $aaFiles) {
                Copy-FileSafe $f.FullName (Join-Path $aaDst $f.Name)
                $aaBytes += $f.Length
            }
            Write-Host ("  assets\anim: {0} WPA(s), {1:N1} KB" -f $aaFiles.Count, ($aaBytes / 1KB))
        }
    }
    return $true
}

$publish = Join-Path $build 'publish'
if (Copy-StagedFiles $publish 'publish') {
    Write-Host "Staged publish directory: $publish"
    Get-ChildItem -Path $publish -File | ForEach-Object {
        Write-Host ("  {0}: {1:N1} KB" -f $_.Name, ($_.Length / 1KB))
    }
}

$portable = Join-Path $build 'portable'
if (Copy-StagedFiles $portable 'portable') {
    $portableSrc = Join-Path $root 'portable'
    foreach ($pf in 'portable.txt', 'enable-bluetooth-service.cmd', 'disable-bluetooth-service.cmd') {
        $srcFile = Join-Path $portableSrc $pf
        if (Test-Path $srcFile) {
            Copy-Item -Force $srcFile (Join-Path $portable $pf)
        }
    }
    $usbipSrc = Join-Path $build 'deps\USBip-0.9.8.1-x64.exe'
    if (Test-Path $usbipSrc) {
        $depsDst = Join-Path $portable 'deps'
        New-Item -ItemType Directory -Force $depsDst | Out-Null
        Copy-Item -Force $usbipSrc (Join-Path $depsDst 'USBip-0.9.8.1-x64.exe')
    }
    Write-Host "Staged portable directory: $portable"
    Get-ChildItem -Path $portable -File | ForEach-Object {
        Write-Host ("  {0}: {1:N1} KB" -f $_.Name, ($_.Length / 1KB))
    }
    if (Test-Path (Join-Path $portable 'deps\USBip-0.9.8.1-x64.exe')) {
        $u = Get-Item (Join-Path $portable 'deps\USBip-0.9.8.1-x64.exe')
        Write-Host ("  deps\{0}: {1:N1} KB" -f $u.Name, ($u.Length / 1KB))
    }
}

if (-not $SkipInstaller) {
    Invoke-Script 'native\fetch-usbip.ps1'

    $innoKey = 'Microsoft\Windows\CurrentVersion\Uninstall\Inno Setup 6_is1'
    $candidates = foreach ($key in "HKLM:\SOFTWARE\$innoKey", "HKLM:\SOFTWARE\WOW6432Node\$innoKey", "HKCU:\SOFTWARE\$innoKey") {
        $location = (Get-ItemProperty $key -ErrorAction Ignore).InstallLocation
        if ($location) {
            Join-Path $location 'ISCC.exe'
        }
    }
    $candidates = @($candidates) + "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe", "$env:ProgramFiles\Inno Setup 6\ISCC.exe"
    $iscc = $candidates | Where-Object { Test-Path $_ } | Select-Object -First 1
    if (-not $iscc) {
        if ($env:GITHUB_ACTIONS -eq 'true') {
            throw 'Inno Setup 6 (ISCC.exe) not found.'
        }
        Write-Warning "Inno Setup 6 not found. Publish directory is ready at $publish. Install with: winget install JRSoftware.InnoSetup"
        return
    }
    & $iscc /Qp "/DAppVersion=$Version" (Join-Path $root 'installer\XPods.iss')
    if ($LASTEXITCODE -ne 0) {
        throw "ISCC failed ($LASTEXITCODE)"
    }
    $setup = Get-Item (Join-Path $root 'dist\XPods-Setup.exe')
    Write-Host ("Built {0} ({1:N1} KB)" -f $setup.FullName, ($setup.Length / 1KB))
}
