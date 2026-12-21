@echo off
setlocal
rem Ninja reads UTF-8 rules. MSVC must emit /showIncludes in the same code page.
for /f "tokens=2 delims=:" %%P in ('chcp') do set "oldcp=%%P"
if not defined oldcp exit /b 1
chcp 65001 >nul || exit /b 1
call :build %*
set "status=%errorlevel%"
chcp %oldcp% >nul
exit /b %status%

:build
if /i not "%~1"=="x64" exit /b 2
if "%~2"=="" exit /b 2
if /i not "%VSCMD_ARG_TGT_ARCH%"=="%~1" (
  echo Open a Visual Studio developer prompt for %~1 first.
  exit /b 3
)
if /i not "%~3"=="Win10" if /i not "%~3"=="Win11" exit /b 2
set "edition=%~3"
set "VSLANG=1033"
set "box=%~dp0.."
set "out=%~f2"
rem MSVC link.exe can read a UTF-8 Ninja response file using the Windows ANSI code page.
rem Give Ninja an ASCII path to the same SDK, including when the original box has a Chinese name.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0build-path.ps1" "%box%" "%out%"
if errorlevel 1 exit /b 1
powershell -NoProfile -ExecutionPolicy Bypass -File "%out%\inputs\build-kit\prepare-libraw.ps1" -Sdk "%out%\libraw-sdk"
if errorlevel 1 exit /b 1
set "box=%out%\inputs"
set "build=%out%\%edition%\app-%~1"
set "stage=%out%\%edition%\portable-%~1"
if not defined IPPVIEW_CMAKE set "IPPVIEW_CMAKE=cmake"
if not defined IPPVIEW_JXL_SOURCE exit /b 2
set "ippstill_source="
if exist "%out%\ippstill-inputs\heif_view.cpp" set "ippstill_source=%out%\ippstill-inputs"
"%IPPVIEW_CMAKE%" -S "%box%\source" -B "%build%" -G Ninja -DIPPVIEW_EDITION=%edition% "-DIPPVIEW_JXL_SOURCE:PATH=%IPPVIEW_JXL_SOURCE%" "-DIPPVIEW_LIBRAW_ROOT:PATH=%out%\libraw-sdk" "-DIPPVIEW_M1_CORE:PATH=%out%\m1-core" -DCMAKE_BUILD_TYPE=Release "-DIPPVIEW_IPPSTILL_SOURCE:PATH=%ippstill_source%" -C "%box%\build-kit\%~1.cmake"
if errorlevel 1 exit /b 1
rem Repair old zero-dependency objects once. Do not stage an untracked build.
set "main_obj=CMakeFiles/ippview.dir/src/app/main.cpp.obj"
set "rebuild="
if exist "%build%\%main_obj%" (
  ninja -C "%build%" -t deps "%main_obj%" | findstr /i /l /e "app.h" >nul
  if errorlevel 1 set "rebuild=--clean-first"
)
"%IPPVIEW_CMAKE%" --build "%build%" --target ippview --parallel 6 %rebuild%
if errorlevel 1 exit /b 1
ninja -C "%build%" -t deps "%main_obj%" | findstr /i /l /e "app.h" >nul
if errorlevel 1 (
  echo Missing app.h in Ninja dependencies.
  exit /b 1
)
"%IPPVIEW_CMAKE%" --install "%build%" --prefix "%stage%"
if errorlevel 1 exit /b 1
rem Stage the pinned archive reader alongside the newly built viewer.
for %%F in (portable.flag LICENSE) do (
  copy /y "%box%\build-kit\runtime\%~1\%%F" "%stage%\%%F" >nul || exit /b 1
)
set "reader=%box%\build-kit\runtime\%~1\ippview-archive-reader.exe"
if exist "%reader%" (
  copy /y "%reader%" "%stage%\codecs\" >nul || exit /b 1
  exit /b 0
)
set "GOTOOLCHAIN=local"
set "GOOS=windows"
set "CGO_ENABLED=0"
set "GOARCH=amd64"
pushd "%box%\source\components\archive-reader" || exit /b 1
go build -mod=readonly -trimpath -ldflags="-s -w" -o "%stage%\codecs\ippview-archive-reader.exe" .
set "result=%errorlevel%"
popd
exit /b %result%
