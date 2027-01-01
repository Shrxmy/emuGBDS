#requires -Version 7.4
# Builds the pinned SDL3 source using /MT. No runtime DLL is needed by emuGBDS.
$ErrorActionPreference = "Stop"
$Repo = Split-Path -Parent $PSScriptRoot
Import-Module (Join-Path $PSScriptRoot "release.psm1") -Force
$Archive = Join-Path $Repo "build/SDL3-$SdlVersion.zip"
New-Item -ItemType Directory -Force (Join-Path $Repo "build") | Out-Null
if (-not (Test-Path -LiteralPath $Archive)) {
    Invoke-WebRequest -Uri "https://github.com/libsdl-org/SDL/releases/download/release-$SdlVersion/SDL3-$SdlVersion.zip" -OutFile $Archive
}
if ((Get-FileHash -Algorithm SHA256 -LiteralPath $Archive).Hash -ne $SdlSourceHash) { throw "Unexpected SDL3 source archive checksum" }
$Source = Join-Path $Repo "build/sdl3-src"
Expand-Archive -LiteralPath $Archive -DestinationPath $Source -Force
$Build = Join-Path $Repo "build/sdl3-build"
& cmake -S "$Source/SDL3-$SdlVersion" -B $Build -A x64 -DSDL_SHARED=OFF -DSDL_STATIC=ON -DSDL_TEST_LIBRARY=OFF -DSDL_TESTS=OFF -DSDL_EXAMPLES=OFF -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded "-DCMAKE_PROJECT_INCLUDE=$Repo/cmake/TrimSourcePaths.cmake"
if ($LASTEXITCODE -ne 0) { throw "SDL3 configure failed" }
& cmake --build $Build --config Release --target SDL3-static
if ($LASTEXITCODE -ne 0) { throw "SDL3 build failed" }
New-Item -ItemType Directory -Force (Join-Path $Repo "sdl3/lib/x64") | Out-Null
Copy-Item -LiteralPath "$Build/Release/SDL3-static.lib" -Destination "$Repo/sdl3/lib/x64/SDL3-static.lib" -Force
Assert-StaticSdl $Repo
