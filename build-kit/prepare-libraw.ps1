param([Parameter(Mandatory)][string]$Sdk)
$ErrorActionPreference = 'Stop'
if ($env:VSCMD_ARG_TGT_ARCH -ne 'x64') { throw 'Use an x64 MSVC developer prompt.' }
$Sdk = [IO.Directory]::CreateDirectory($Sdk).FullName
$cmake = if ($env:IPPVIEW_CMAKE) { $env:IPPVIEW_CMAKE } else { 'cmake' }
$build = Join-Path $Sdk 'build'
& $cmake -S "$PSScriptRoot/libraw" -B $build -G Ninja '-DCMAKE_BUILD_TYPE=Release' "-DIPPVIEW_LIBRAW_ROOT:PATH=$Sdk"
if ($LASTEXITCODE) { throw 'LibRaw configuration failed.' }
& $cmake --build $build --target ippview-raw --parallel 6
if ($LASTEXITCODE) { throw 'LibRaw build failed.' }
