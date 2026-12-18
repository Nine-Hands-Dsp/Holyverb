@echo off
REM Holyverb - compilation locale Windows (Visual Studio 2022 + CMake + Git requis)
cd /d "%~dp0"
cmake -B build -G "Visual Studio 17 2022" -A x64 || goto :err
cmake --build build --config Release || goto :err
echo.
echo OK : build\Holyverb_artefacts\Release\VST3\Holyverb.vst3
echo A copier dans C:\Program Files\Common Files\VST3\
pause
exit /b 0
:err
echo ECHEC de la compilation
pause
exit /b 1
