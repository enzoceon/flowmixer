@echo off
setlocal
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 (
    echo Failed to load VS 2022 vcvars64
    exit /b 1
)
cl /nologo /O2 /std:c++20 /EHsc /LD "%~dp0FlowMixerEngine.cpp" /Fe:"%~dp0FlowMixerEngine.dll" /Fo:"%~dp0FlowMixerEngine.obj" ole32.lib mmdevapi.lib avrt.lib propsys.lib psapi.lib mfplat.lib mfreadwrite.lib mfuuid.lib gdi32.lib user32.lib d3d11.lib dxgi.lib d3dcompiler.lib dwmapi.lib
if errorlevel 1 (
    echo Compilation failed
    exit /b 1
)
echo Built FlowMixerEngine.dll successfully!
