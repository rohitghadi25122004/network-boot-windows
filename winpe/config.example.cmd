:: Copy to config.cmd, fill in, and put it in boot.wim next to deploy.cmd.
:: Never commit config.cmd: it holds the share password.

:: the PC that runs TinyPXE, the monitor and the image share
set SERVER=192.168.1.10

:: share with the .wim files and unattend.xml, and a READ-ONLY account for it
set SHARE=images
set SHARE_USER=pxeuser
set SHARE_PASS=CHANGE-ME

:: account whose old profile is removed from the image, the same name as in unattend.xml.
:: Leave empty to keep every profile.
set CLEANUSER=user
