@echo off
setlocal
cd /d "%~dp0"
if defined VSCMD_ARG_TGT_ARCH if /i "%VSCMD_ARG_TGT_ARCH%"=="x64" goto compile
for /f "usebackq tokens=*" %%v in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSROOT=%%v"
if not defined VSROOT (echo Install Visual Studio C++ x64 Build Tools. & exit /b 1)
call "%VSROOT%\VC\Auxiliary\Build\vcvars64.bat" || exit /b 1
:compile
if not exist ..\build mkdir ..\build
cl /nologo /std:c++20 /EHsc /O2 /MT /arch:AVX2 test.cpp /Fo..\build\geometry_test.obj /Fe..\build\zero-geometry-test.exe || exit /b 1
fxc /nologo /T cs_5_0 /E main /O3 /Fh ..\build\geometry_shader.h /Vn geometry_shader trace.hlsl || exit /b 1
for %%s in (vs ps) do fxc /nologo /T %%s_5_0 /E %%s /O3 /Fh ..\build\zero_%%s.h /Vn zero_%%s composite.hlsl || exit /b 1
del /q ..\build\light_*.h 2>nul
for %%s in (invert leaves reduce light smooth1 smooth2 probe) do fxc /nologo /T cs_5_0 /E %%s /O3 /Fh ..\build\light_%%s.h /Vn light_%%s depth_light.hlsl || exit /b 1
for %%s in (shrink blend) do fxc /nologo /T ps_5_0 /E %%s /O3 /Fh ..\build\light_%%s.h /Vn light_%%s depth_light_game.hlsl || exit /b 1
fxc /nologo /T vs_5_0 /E vs /O3 /Fh ..\build\light_vs.h /Vn light_vs depth_light_game.hlsl || exit /b 1
(for %%s in (invert leaves reduce light smooth1 smooth2 probe shrink blend vs) do @echo #include "light_%%s.h") > ..\build\light_shaders.h
cl /nologo /std:c++20 /EHsc /O2 /MT /arch:AVX2 depth_light_test.cpp /Fo..\build\depth_light_test.obj /Fe..\build\zero-570-light-test.exe d3d11.lib dxgi.lib || exit /b 1
cl /nologo /std:c++20 /EHsc /O2 /MT /arch:AVX2 d3d_test.cpp /Fo..\build\d3d_test.obj /Fe..\build\zero-d3d-capture-test.exe d3d11.lib dxgi.lib || exit /b 1
..\build\zero-geometry-test.exe ..\build\geometry-reflection.ppm || exit /b 1
..\build\zero-d3d-capture-test.exe || exit /b 1
..\build\zero-570-light-test.exe || exit /b 1
if /i not "%~1"=="center" exit /b 0
if not exist ..\sdk\include\reshade.hpp (echo Missing ReShade SDK for Control Center. Geometry tests completed. & exit /b 1)
copy /Y START.txt ..\build\START.txt >nul || exit /b 1
cl /nologo /std:c++20 /EHsc /O2 /MT /arch:AVX2 /LD /I..\sdk\include probe.cpp d3d11.lib dxgi.lib /Fo..\build\probe.obj /link /OUT:..\build\ZERO.addon64 || exit /b 1
"%WINDIR%\Microsoft.NET\Framework64\v4.0.30319\csc.exe" /nologo /target:winexe /platform:x64 /out:..\build\ZeroControlCenter.exe Center.cs || exit /b 1
start "" /wait ..\build\ZeroControlCenter.exe --test
exit /b %errorlevel%
