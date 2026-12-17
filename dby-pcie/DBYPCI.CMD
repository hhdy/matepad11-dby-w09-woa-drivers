@echo off
rem Startup wrapper: run the qcppx install once, after the shell is up.
if exist C:\dbydiag\qcppx_done.txt goto :eof
ping -n 26 127.0.0.1 >nul
call C:\dbydiag\install_qcppx.cmd
