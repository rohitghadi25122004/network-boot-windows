wpeinit
netcfg -winpe
wpeutil InitializeNetwork
echo.
echo Starting deployment in 10 seconds. Press Ctrl+C to cancel.
ping -n 11 127.0.0.1 >nul
call deploy.cmd
