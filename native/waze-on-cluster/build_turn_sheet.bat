@echo off
setlocal
set "VCDIR=C:\PROGRA~2\MICROS~4\18\BUILDT~1\VC\Tools\MSVC\1451~1.362"
set "KITDIR=C:\PROGRA~2\WI3CF2~1\10"
set "INCLUDE=%VCDIR%\include;%KITDIR%\Include\10.0.26100.0\ucrt;%KITDIR%\Include\10.0.26100.0\um;%KITDIR%\Include\10.0.26100.0\shared"
set "CXX=%VCDIR%\bin\Hostx64\x64\cl.exe"
cd /d "%~dp0"
if not exist build\host mkdir build\host
"%CXX%" /nologo /std:c++14 /EHsc /W3 /wd4996 /wd4244 /Fo:build\host\ /Fe:build\host\turn_sheet.exe /I src tools\turn_sheet.cpp src\speed_overlay.cpp /link /LIBPATH:%VCDIR%\lib\x64 /LIBPATH:%KITDIR%\Lib\10.0.26100.0\ucrt\x64 /LIBPATH:%KITDIR%\Lib\10.0.26100.0\um\x64
if errorlevel 1 exit /b 1
build\host\turn_sheet.exe build\host\turn_sheet.pgm
