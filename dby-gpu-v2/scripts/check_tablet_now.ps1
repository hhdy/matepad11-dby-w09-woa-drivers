$ping = Test-Connection -ComputerName 192.168.31.102 -Count 1 -Quiet -ErrorAction SilentlyContinue
Write-Output "ping=$ping"
& 'E:\platform-tools\adb.exe' devices -l
