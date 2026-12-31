@echo off
setlocal
call "C:\Program Files (x86)\Microsoft Visual Studio\2019\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
if errorlevel 1 exit /b 1
cl.exe /nologo /std:c++17 /O2 /MT /W4 /EHsc /LD "%~dp0dllmain.cpp" /Fo:"%~dp0dllmain.obj" /link /IMPLIB:"%~dp0MasterSystemMode.lib" /OUT:"%~dp0..\MasterSystemMode.dll" kernel32.lib
if errorlevel 1 exit /b 1
del /q "%~dp0dllmain.obj" "%~dp0MasterSystemMode.lib" "%~dp0MasterSystemMode.exp" 2>nul
echo Build succeeded: MasterSystemMode.dll
