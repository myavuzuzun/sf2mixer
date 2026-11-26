# Build and Installation Script for sf2mixer on Windows x64
param(
    [bool]$Install = $true
)

$ErrorActionPreference = "Stop"

Write-Host "==================================================" -ForegroundColor Cyan
Write-Host " Building sf2mixer (Windows x64 VeSTige / VST3)   " -ForegroundColor Cyan
Write-Host " By myavuzuzun                                    " -ForegroundColor Cyan
Write-Host "==================================================" -ForegroundColor Cyan

if (-not (Test-Path "dist")) { New-Item -ItemType Directory -Path "dist" | Out-Null }
if (-not (Test-Path "bin")) { New-Item -ItemType Directory -Path "bin" | Out-Null }

$commonFlags = @(
    "-O3", "-std=c++17", "-Wall", "-Wextra", "-msse2", "-mfpmath=sse", "-Iinclude",
    "-fno-math-errno", "-fno-trapping-math", "-static",
    "-fno-rtti", "-fno-exceptions", "-ffunction-sections",
    "-fdata-sections", "-flto", "-Wl,--gc-sections", "-s",
    "-Wno-null-pointer-subtraction", "-Wno-unused-parameter"
)
$d2dLibs = @("-ld2d1", "-ldwrite", "-lole32", "-lgdi32", "-luser32", "-lcomdlg32", "-lshell32", "-lwinmm")

# 1. Compile sf2mixer legacy plugin DLL via open-source VeSTige header
Write-Host "`n[1/4] Compiling dist/sf2mixer.dll (VeSTige 64-bit)..." -ForegroundColor Yellow
g++ @commonFlags -shared src/vestige/SF2MixerVestige.cpp src/dsp/SF2MixerDSP.cpp src/vestige/SF2MixerVestige.def @d2dLibs -o dist/sf2mixer.dll
if ($LASTEXITCODE -ne 0) { Write-Error "Failed to compile dist/sf2mixer.dll"; exit 1 }
$szDll = (Get-Item "dist\sf2mixer.dll").Length
Write-Host "      -> dist/sf2mixer.dll built successfully! ($([math]::Round($szDll/1KB, 1)) KB)" -ForegroundColor Green

# 2. Compile sf2mixer VST3
Write-Host "[2/4] Compiling dist/sf2mixer.vst3 (VST3 64-bit)..." -ForegroundColor Yellow
g++ @commonFlags -shared src/vst3/SF2MixerVST3.cpp src/dsp/SF2MixerDSP.cpp src/vst3/SF2MixerVST3.def @d2dLibs -o dist/sf2mixer.vst3
if ($LASTEXITCODE -ne 0) { Write-Error "Failed to compile dist/sf2mixer.vst3"; exit 1 }
$szVst3 = (Get-Item "dist\sf2mixer.vst3").Length
Write-Host "      -> dist/sf2mixer.vst3 built successfully! ($([math]::Round($szVst3/1KB, 1)) KB)" -ForegroundColor Green

# 3. Compile Standalone Direct2D Preview
Write-Host "[3/4] Compiling bin/sf2mixer_gui.exe (Standalone Direct2D Preview)..." -ForegroundColor Yellow
g++ @commonFlags -mwindows src/ui/standalone_sf2mixer.cpp src/dsp/SF2MixerDSP.cpp @d2dLibs -o bin/sf2mixer_gui.exe
if ($LASTEXITCODE -ne 0) { Write-Error "Failed to compile bin/sf2mixer_gui.exe"; exit 1 }
$szExe = (Get-Item "bin\sf2mixer_gui.exe").Length
Write-Host "      -> bin/sf2mixer_gui.exe built successfully! ($([math]::Round($szExe/1KB, 1)) KB)" -ForegroundColor Green

# 4. Compile DSP Unit Test
Write-Host "[4/4] Compiling & running bin/test_sf2mixer_dsp.exe..." -ForegroundColor Yellow
g++ -O2 -std=c++17 -Iinclude -I. -Wall -Wextra -Wno-unused-parameter -Wno-null-pointer-subtraction test_sf2mixer_dsp.cpp src/dsp/SF2MixerDSP.cpp -o bin/test_sf2mixer_dsp.exe
if ($LASTEXITCODE -ne 0) { Write-Error "Failed to compile bin/test_sf2mixer_dsp.exe"; exit 1 }

# Unblock compiled binaries for Windows Smart App Control / Defender
Get-ChildItem -Path "dist\*.dll", "dist\*.vst3", "bin\*.exe" -ErrorAction SilentlyContinue | ForEach-Object { Unblock-File $_.FullName -ErrorAction SilentlyContinue }

& .\bin\test_sf2mixer_dsp.exe
if ($LASTEXITCODE -ne 0) { Write-Error "DSP verification failed!"; exit 1 }

# Run Verification Tests
Write-Host "`nRunning VeSTige legacy plugin verification tests..." -ForegroundColor Yellow
powershell -ExecutionPolicy Bypass -File .\test_vestige.ps1
if ($LASTEXITCODE -ne 0) { Write-Error "VeSTige verification failed!"; exit 1 }

Write-Host "Running VST3 verification tests..." -ForegroundColor Yellow
powershell -ExecutionPolicy Bypass -File .\test_vst3.ps1
if ($LASTEXITCODE -ne 0) { Write-Error "VST3 verification failed!"; exit 1 }

# Installation
if ($Install) {
    Write-Host "==================================================" -ForegroundColor Cyan
    Write-Host " Installing sf2mixer into Local DAW Plugin Paths  " -ForegroundColor Cyan
    Write-Host "==================================================" -ForegroundColor Cyan

    $targetLegacyDirs = @(
        "$env:USERPROFILE\Documents\lmms\plugins\vst",
        "$env:APPDATA\LMMS\vst",
        "C:\Program Files\VstPlugins",
        "C:\VstPlugins"
    )
    foreach ($dir in $targetLegacyDirs) {
        if (Test-Path (Split-Path $dir -Parent)) {
            if (-not (Test-Path $dir)) {
                try { New-Item -ItemType Directory -Path $dir -Force | Out-Null } catch {}
            }
            if (Test-Path $dir) {
                try {
                    Copy-Item "dist\sf2mixer.dll" "$dir\sf2mixer.dll" -Force -ErrorAction Stop
                    Write-Host "  -> Installed legacy .dll to $dir\sf2mixer.dll" -ForegroundColor Green
                } catch {
                    Write-Host "  [Notice] Could not copy .dll to $dir ($($_.Exception.Message))." -ForegroundColor Yellow
                }
            }
        }
    }

    $targetVst3Dirs = @(
        "$env:LOCALAPPDATA\Programs\Common\VST3",
        "C:\VstPlugins",
        "C:\Program Files\Common Files\VST3"
    )
    foreach ($dir in $targetVst3Dirs) {
        if (-not (Test-Path $dir)) {
            try { New-Item -ItemType Directory -Path $dir -Force | Out-Null } catch {}
        }
        if (Test-Path $dir) {
            try {
                Copy-Item "dist\sf2mixer.vst3" "$dir\sf2mixer.vst3" -Force -ErrorAction Stop
                Write-Host "  -> Installed VST3 to $dir\sf2mixer.vst3" -ForegroundColor Green
            } catch {
                Write-Host "  [Notice] Could not copy VST3 to $dir ($($_.Exception.Message))." -ForegroundColor Yellow
            }
        }
    }
}

Write-Host "`nBuild complete! sf2mixer (VeSTige .dll & VST3) is ready.`n" -ForegroundColor Green

