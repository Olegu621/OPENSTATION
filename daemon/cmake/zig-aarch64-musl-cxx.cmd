@echo off
setlocal
if not defined OPENSTATION_ZIG if exist "G:\toolchains\zig-windows-x86_64-0.13.0\zig.exe" set "OPENSTATION_ZIG=G:\toolchains\zig-windows-x86_64-0.13.0\zig.exe"
if not defined OPENSTATION_ZIG set "OPENSTATION_ZIG=zig.exe"
"%OPENSTATION_ZIG%" c++ -target aarch64-linux-musl %*
