@echo off
rem Compila GenieHook.dll y GenieEffect.exe en build\. Con "build.cmd test" compila tambien el medidor de flash.
rem Localiza Visual C++ con vswhere, asi que no hace falta abrir una consola especial.
setlocal
cd /d "%~dp0"
set "VSW=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%i in (`"%VSW%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VS=%%i"
if not defined VS echo No se encontro Visual C++ & exit /b 1
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul
if not exist build mkdir build
rem Alguna app puede tener aun cargada la DLL anterior: se aparta y se borra en la siguiente compilacion.
del /q build\GenieHook.old*.dll 2>nul
if exist build\GenieHook.dll ren build\GenieHook.dll GenieHook.old%RANDOM%.dll
cl /nologo /EHsc /std:c++17 /O2 /MT /W3 /utf-8 /DNDEBUG /LD src\hook.cpp /Fo:build\ /Fe:build\GenieHook.dll || exit /b 1
cl /nologo /EHsc /std:c++17 /O2 /MT /W3 /utf-8 /DNDEBUG src\main.cpp /Fo:build\ /Fe:build\GenieEffect.exe /link /SUBSYSTEM:WINDOWS /MANIFEST:EMBED || exit /b 1
if not "%1"=="test" goto fin
for %%t in (test testbuttons) do cl /nologo /EHsc /std:c++17 /O2 /MT /utf-8 /D_CRT_SECURE_NO_WARNINGS tools\%%t.cpp /Fo:build\ /Fe:build\%%t.exe || exit /b 1
:fin
echo Listo: build\GenieEffect.exe
