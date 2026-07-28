@echo off
rem tcc.bat - TCC with portable POSIX headers + WinAPI auto-enabled
"D:\work\tinycc\tcc.exe" -I "D:\work\tinycc\portable" -I "D:\work\tinycc\include\winapi" %*
