@echo off
echo Importing DBY-W09 Test Driver CA (public cert only, SHA-1: 235BD4CDD2173AF4109F7F944599755972F2E847)...
certutil -addstore -f Root "%~dp0DBY-W09-Test-Driver-CA.cer"
certutil -addstore -f TrustedPublisher "%~dp0DBY-W09-Test-Driver-CA.cer"
echo Done.
pause
