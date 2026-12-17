@echo off
rem Launch the LMMS VST3 fork from the standalone dist\ folder
rem (assembled by sync_dist.ps1 after every build). Extra args pass through.
rem Runs in this console on purpose: if LMMS exits with an error, the
rem console stays open (pause below) so the message remains visible.
"%~dp0dist\UtamsSakura.exe" %*
if errorlevel 1 pause
