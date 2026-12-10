@echo off
rem Builds glass_reflections.dll with Ninja and the MSVC x64 tools.
rem   SWML_SDK_DIR  the SWML SDK folder (the one with SwmlMod.cmake), from https://github.com/kiVts/swml (sdk/)
rem   VCVARS        vcvars64.bat of your Visual Studio / Build Tools install
rem Needs CMake and Ninja on PATH (pip install cmake ninja works).
if "%SWML_SDK_DIR%"=="" set "SWML_SDK_DIR=C:/code/Stormworks/vendor/swml/sdk"
if "%VCVARS%"=="" set "VCVARS=C:\Program Files (x86)\Microsoft Visual Studio\2019\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
call "%VCVARS%" >nul || exit /b 1
cd /d "%~dp0"
if not exist build\build.ninja python -m cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_MAKE_PROGRAM=ninja -DSWML_SDK_DIR="%SWML_SDK_DIR%" || exit /b 1
python -m cmake --build build || exit /b 1
