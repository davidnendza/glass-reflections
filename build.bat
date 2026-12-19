@echo off
rem Builds glass_reflections.dll with Ninja and the MSVC x64 tools.
rem   SWML_SDK_DIR  the SWML SDK folder (the one with SwmlMod.cmake), from https://github.com/kiVts/swml (sdk/)
rem   VCVARS        vcvars64.bat of your Visual Studio / Build Tools install
rem Needs CMake and Ninja on PATH (pip install cmake ninja works).
rem   build.bat       release build into build\ (what tools\package.py ships)
rem   build.bat dev   development build into build_dev\ (debug views, live.ini tuning, frame trace)
if "%SWML_SDK_DIR%"=="" set "SWML_SDK_DIR=C:/code/Stormworks/vendor/swml/sdk"
if "%VCVARS%"=="" set "VCVARS=C:\Program Files (x86)\Microsoft Visual Studio\2019\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
call "%VCVARS%" >nul || exit /b 1
cd /d "%~dp0"
set "OUT=build" & set "DEV=OFF"
if /i "%~1"=="dev" (set "OUT=build_dev" & set "DEV=ON")
if not exist %OUT%\build.ninja python -m cmake -S . -B %OUT% -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_MAKE_PROGRAM=ninja -DSWML_SDK_DIR="%SWML_SDK_DIR%" -DGLASS_DEV=%DEV% || exit /b 1
python -m cmake --build %OUT% || exit /b 1
