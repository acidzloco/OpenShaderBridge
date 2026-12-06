@echo off
rem Build the GUI installer as a single self-contained exe.
rem The shim DLL is embedded as a resource named "shim.bin", so the resulting installer can be
rem moved anywhere and needs no companion files.
setlocal

set CSC=%WINDIR%\Microsoft.NET\Framework64\v4.0.30319\csc.exe
if not exist "%CSC%" (
  echo ERROR: .NET Framework 4.x csc.exe not found at %CSC%
  exit /b 1
)

set ROOT=%~dp0..
set SHIM=%ROOT%\d3d12-shim\build\d3d12.dll
if not exist "%SHIM%" (
  echo ERROR: shim not built: %SHIM%
  echo        build it first:  cmake --build d3d12-shim\build
  exit /b 1
)

echo Using shim: %SHIM%
for %%I in ("%SHIM%") do echo   size: %%~zI bytes

"%CSC%" /nologo /target:winexe /platform:x64 /optimize+ ^
  /out:"%~dp0osb_install.exe" ^
  /resource:"%SHIM%",shim.bin ^
  /r:System.dll /r:System.Core.dll /r:System.Drawing.dll /r:System.Windows.Forms.dll ^
  "%~dp0src\osb_install.cs"

if errorlevel 1 (
  echo BUILD FAILED
  exit /b 1
)

rem Console flavour of the same source, for CI and auditors: the self-test output lands on stdout
rem instead of a file path nobody can predict. The GUI build stays the shipping artifact.
"%CSC%" /nologo /target:exe /platform:x64 /optimize+ ^
  /out:"%~dp0osb_install_c.exe" ^
  /resource:"%SHIM%",shim.bin ^
  /r:System.dll /r:System.Core.dll /r:System.Drawing.dll /r:System.Windows.Forms.dll ^
  "%~dp0src\osb_install.cs"

if errorlevel 1 (
  echo CONSOLE BUILD FAILED
  exit /b 1
)
echo.
echo Built: %~dp0osb_install.exe  (GUI)
echo        %~dp0osb_install_c.exe  (console, for --selftest and CI)
echo Self-test:  osb_install_c.exe --selftest
endlocal
