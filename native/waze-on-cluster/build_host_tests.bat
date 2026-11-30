@echo off
setlocal
set "VCDIR=C:\PROGRA~2\MICROS~4\18\BUILDT~1\VC\Tools\MSVC\1451~1.362"
set "KITDIR=C:\PROGRA~2\WI3CF2~1\10"
set "INCLUDE=%VCDIR%\include;%KITDIR%\Include\10.0.26100.0\ucrt;%KITDIR%\Include\10.0.26100.0\um;%KITDIR%\Include\10.0.26100.0\shared"
set "CXX=%VCDIR%\bin\Hostx64\x64\cl.exe"
cd /d "%~dp0"
if not exist build\host mkdir build\host

echo === building fullview_test ===
"%CXX%" /nologo /std:c++14 /EHsc /W3 /wd4996 /wd4244 /Fo:build\host\ /Fe:build\host\fullview_test.exe /I src /I ..\cluster-render\src /I ..\cluster-render\kit test\fullview_test.cpp src\fullview.cpp src\pod_layout.cpp ..\cluster-render\src\config.cpp ..\cluster-render\kit\map_geometry.cpp /link /LIBPATH:%VCDIR%\lib\x64 /LIBPATH:%KITDIR%\Lib\10.0.26100.0\ucrt\x64 /LIBPATH:%KITDIR%\Lib\10.0.26100.0\um\x64
if errorlevel 1 goto :fail

echo === running fullview_test ===
build\host\fullview_test.exe
if errorlevel 1 goto :fail

echo === building pod_layout_test ===
"%CXX%" /nologo /std:c++14 /EHsc /W3 /wd4996 /wd4244 /Fo:build\host\ /Fe:build\host\pod_layout_test.exe /I src test\pod_layout_test.cpp src\pod_layout.cpp /link /LIBPATH:%VCDIR%\lib\x64 /LIBPATH:%KITDIR%\Lib\10.0.26100.0\ucrt\x64 /LIBPATH:%KITDIR%\Lib\10.0.26100.0\um\x64
if errorlevel 1 goto :fail

echo === running pod_layout_test ===
build\host\pod_layout_test.exe
if errorlevel 1 goto :fail

echo === building speed_overlay_test ===
"%CXX%" /nologo /std:c++14 /EHsc /W3 /wd4996 /wd4244 /Fo:build\host\ /Fe:build\host\speed_overlay_test.exe /I src test\speed_overlay_test.cpp src\speed_overlay.cpp /link /LIBPATH:%VCDIR%\lib\x64 /LIBPATH:%KITDIR%\Lib\10.0.26100.0\ucrt\x64 /LIBPATH:%KITDIR%\Lib\10.0.26100.0\um\x64
if errorlevel 1 goto :fail

echo === running speed_overlay_test ===
build\host\speed_overlay_test.exe
if errorlevel 1 goto :fail

echo ALL HOST TESTS PASSED
exit /b 0
:fail
echo BUILD OR TEST FAILED
exit /b 1
