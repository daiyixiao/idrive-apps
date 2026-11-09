@echo off
setlocal
set "VCDIR=C:\PROGRA~2\MICROS~4\18\BUILDT~1\VC\Tools\MSVC\1451~1.362"
set "KITDIR=C:\PROGRA~2\WI3CF2~1\10"
set "INCLUDE=%VCDIR%\include;%KITDIR%\Include\10.0.26100.0\ucrt;%KITDIR%\Include\10.0.26100.0\um;%KITDIR%\Include\10.0.26100.0\shared"
set "CXX=%VCDIR%\bin\Hostx64\x64\cl.exe"
cd /d "%~dp0"
if not exist build\host mkdir build\host
set "INC=/I src /I ..\cluster-render\src /I ..\cluster-render\kit /I ..\cluster-render\include /I ..\cluster-render"
set "FLAGS=/nologo /std:c++14 /EHsc /W3 /wd4996 /wd4244 /FID://BMWAPPS//FullMapOnClusterNew//idrive-apps-git//native//waze-on-cluster//test//msvc_shim.h /Fo:build\host\ /c"
for %%F in (src\map_feed.cpp src\map_feeds.cpp src\main.cpp src\fullview.cpp src\atlas_scale.cpp src\freeze_watch.cpp) do (
    echo === compile %%F ===
    "%CXX%" %FLAGS% %INC% %%F || exit /b 1
)
echo COMPILE CHECK PASSED
exit /b 0
