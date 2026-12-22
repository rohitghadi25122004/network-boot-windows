@echo off
setlocal enabledelayedexpansion

:: =====================================================================
::  deploy.cmd - automatic UEFI / Legacy
::  PC network-booted in UEFI mode   : GPT disk, UEFI boot files
::  PC network-booted in Legacy mode : MBR disk, BIOS boot files
::  Both: C: = half (Windows), D: = rest (Data)
:: =====================================================================

:: settings: SERVER, SHARE, SHARE_USER, SHARE_PASS, CLEANUSER
if not exist "%~dp0config.cmd" (
    echo config.cmd is missing next to deploy.cmd. Nothing was changed.
    pause
    exit /b 1
)
call "%~dp0config.cmd"
set MON=http://%SERVER%:9000/status

:: ---- machine info (cleaned: no CR, no spaces) ----
for /f "tokens=2 delims==" %%a in ('wmic nic where "NetEnabled=true" get MACAddress /value') do (
    for /f "delims=" %%b in ("%%a") do if not defined MAC set MAC=%%b
)
for /f "tokens=2 delims==" %%a in ('wmic csproduct get Name /value') do (
    for /f "delims=" %%b in ("%%a") do set MODEL=%%b
)
for /f "tokens=2 delims==" %%a in ('wmic csproduct get IdentifyingNumber /value') do (
    for /f "delims=" %%b in ("%%a") do set SERIAL=%%b
)
if defined MAC set "MAC=!MAC: =!"
if defined MODEL set "MODEL=!MODEL: =_!"
if defined SERIAL set "SERIAL=!SERIAL: =_!"

echo Waiting for network...
set count=0
:waitloop
ping -n 1 %SERVER% >nul 2>&1
if %errorlevel%==0 goto netready
set /a count+=1
if %count% GEQ 20 goto netfail
ping -n 2 127.0.0.1 >nul
goto waitloop

:netfail
echo.
echo Network never came up after 20 tries. Check adapter/driver.
ipconfig
set STAGE=failed-network
goto fail

:netready
curl -s "%MON%?mac=%MAC%&stage=booted&model=%MODEL%&serial=%SERIAL%" >nul 2>&1

:: ---- WAIT here until server assigns an image ----
echo Asking server which image to apply...
curl -s "%MON%?mac=%MAC%&stage=waiting-image" >nul 2>&1
:imageloop
set WIMNAME=
for /f %%i in ('curl -s "http://%SERVER%:9000/image?mac=%MAC%"') do set WIMNAME=%%i
if not defined WIMNAME (
    echo No image assigned yet for %MAC%. Checking again in 10 seconds...
    ping -n 11 127.0.0.1 >nul
    goto imageloop
)
echo Assigned image: %WIMNAME%
curl -s "%MON%?mac=%MAC%&stage=image-assigned&image=%WIMNAME%" >nul 2>&1

:: ---- from here on: fully automatic ----
echo Mapping share...
net use Z: /delete /y >nul 2>&1
net use Z: \\%SERVER%\%SHARE% /user:%SERVER%\%SHARE_USER% "%SHARE_PASS%" /persistent:no
if errorlevel 1 (
    set STAGE=failed-mapshare
    goto fail
)
curl -s "%MON%?mac=%MAC%&stage=share-mapped" >nul 2>&1

if not exist Z:\%WIMNAME% (
    echo %WIMNAME% NOT FOUND on share.
    dir Z:\
    set STAGE=failed-wim-missing
    goto fail
)

:: ---- how did this PC boot? 0x1 = Legacy BIOS, 0x2 = UEFI ----
:: If it cannot be read, stop here: nothing has been erased yet.
wpeutil UpdateBootInfo >nul 2>&1
set FWTYPE=
for /f "tokens=3" %%a in ('reg query HKLM\System\CurrentControlSet\Control /v PEFirmwareType 2^>nul') do set FWTYPE=%%a
set FW=
if /i "%FWTYPE%"=="0x1" set FW=BIOS
if /i "%FWTYPE%"=="0x2" set FW=UEFI
if not defined FW (
    echo Could not tell if this PC booted UEFI or Legacy. Value: "%FWTYPE%"
    set STAGE=failed-firmware-type
    goto fail
)
set STYLE=GPT
if "%FW%"=="BIOS" set STYLE=MBR
echo Booted as: %FW%   Disk will be: %STYLE%

:: ---- read disk 0 size ----
echo list disk > X:\listdisk.txt
set DISKSIZE=
set UNIT=
for /f "tokens=1,2,4,5" %%a in ('diskpart /s X:\listdisk.txt') do (
    if "%%a"=="Disk" if "%%b"=="0" (
        set DISKSIZE=%%c
        set UNIT=%%d
    )
)
if not defined DISKSIZE (
    echo Could not read disk 0 size.
    diskpart /s X:\listdisk.txt
    set STAGE=failed-disksize
    goto fail
)
if /i "%UNIT%"=="TB" set /a DISKSIZE=DISKSIZE*1024

:: ---- half for Windows (C:), rest for Data (D:), 516 MB = boot partitions ----
set /a WINMB=(DISKSIZE*1024-516)/2
echo Disk 0 = %DISKSIZE% GB  ^|  %STYLE%  ^|  C: Windows = %WINMB% MB  ^|  D: Data = rest

if "%FW%"=="BIOS" goto layout_mbr

:layout_gpt
(
echo select disk 0
echo clean
echo convert gpt
echo create partition efi size=500
echo format quick fs=fat32 label=System
echo assign letter=S
echo create partition msr size=16
echo create partition primary size=%WINMB%
echo format quick fs=ntfs label=Windows
echo assign letter=W
echo create partition primary
echo format quick fs=ntfs label=Data
echo assign letter=T
echo exit
) > X:\partition.txt
goto run_diskpart

:layout_mbr
if %DISKSIZE% GTR 2047 (
    echo Disk 0 is larger than 2 TB. Legacy/MBR cannot use it.
    set STAGE=failed-mbr-2tb
    goto fail
)
(
echo select disk 0
echo clean
echo convert mbr
echo create partition primary size=500
echo format quick fs=ntfs label=System
echo assign letter=S
echo active
echo create partition primary size=%WINMB%
echo format quick fs=ntfs label=Windows
echo assign letter=W
echo create partition primary
echo format quick fs=ntfs label=Data
echo assign letter=T
echo exit
) > X:\partition.txt

:run_diskpart
diskpart /s X:\partition.txt
if errorlevel 1 (
    set STAGE=failed-diskpart
    goto fail
)
curl -s "%MON%?mac=%MAC%&stage=partitioned&disk=%DISKSIZE%&message=%FW%-%STYLE%" >nul 2>&1

echo Applying image %WIMNAME%...
curl -s "%MON%?mac=%MAC%&stage=applying" >nul 2>&1
DISM /Apply-Image /ImageFile:Z:\%WIMNAME% /Index:1 /ApplyDir:W:\
if errorlevel 1 (
    set STAGE=failed-dism
    goto fail
)
curl -s "%MON%?mac=%MAC%&stage=applied" >nul 2>&1

:: ---- remove the old user profile that came with the image ----
:: unattend.xml deletes the old account and creates it again, so Windows
:: builds a fresh C:\Users\<name> at first sign-in. Problems here do not stop
:: the deployment.
if not defined CLEANUSER goto profile_end
echo Removing old profile of %CLEANUSER%...
if exist "W:\Users\%CLEANUSER%" rd /s /q "W:\Users\%CLEANUSER%"
set PL=HKLM\OFFSW\Microsoft\Windows NT\CurrentVersion\ProfileList
reg load HKLM\OFFSW W:\Windows\System32\config\SOFTWARE >nul 2>&1
for /f "delims=" %%k in ('reg query "%PL%" 2^>nul') do (
    for /f "tokens=2,*" %%a in ('reg query "%%k" /v ProfileImagePath 2^>nul') do (
        if /i "%%b"=="C:\Users\%CLEANUSER%" reg delete "%%k" /f >nul
    )
)
reg unload HKLM\OFFSW >nul 2>&1
set CLEANRESULT=clean
if exist "W:\Users\%CLEANUSER%" set CLEANRESULT=old-folder-still-there
curl -s "%MON%?mac=%MAC%&stage=user-profile&message=%CLEANRESULT%" >nul 2>&1
:profile_end

:: ---- skip OOBE pages (no "create user" screen) ----
if exist Z:\unattend.xml (
    mkdir W:\Windows\Panther 2>nul
    copy /Y Z:\unattend.xml W:\Windows\Panther\unattend.xml >nul
    echo Unattend file copied.
)

bcdboot W:\Windows /s S: /f %FW%
if errorlevel 1 (
    set STAGE=failed-bcdboot
    goto fail
)

curl -s "%MON%?mac=%MAC%&stage=done&message=%FW%-%STYLE%" >nul 2>&1
echo.
echo All steps succeeded. Rebooting in 10 seconds...
ping -n 11 127.0.0.1 >nul
wpeutil reboot
exit /b

:fail
curl -s "%MON%?mac=%MAC%&stage=%STAGE%" >nul 2>&1
echo.
echo ===== FAILED: %STAGE% =====
echo Shutting down in 60 seconds...
ping -n 61 127.0.0.1 >nul
wpeutil shutdown
exit /b
