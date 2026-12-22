<#  Make-DeployUSB.ps1
    Makes a USB stick that starts the deployment without network boot in the BIOS.
    The PC starts the same setup program from the stick that it normally gets by network boot.
    It then appears on the monitor page and waits for an image.

    Run on a Windows PC in the same network, with TinyPXE online.
    Set your server address in the param line below, then double-click Make-DeployUSB.cmd.
    EVERYTHING on the chosen stick is erased. Only USB drives can be chosen.
    -TestFolder <folder> builds the same files in a folder and touches no drive.  #>
param([string]$Server = 'http://192.168.1.10:8080', [string]$TestFolder)
$ErrorActionPreference = 'Stop'

function Get-UsbStick {
    Get-Disk | Where-Object { $_.BusType -eq 'USB' -and -not $_.IsBoot -and -not $_.IsSystem -and $_.Size -ge 1.8GB -and $_.Size -le 260GB }
}

function Copy-BootFiles([string]$Root, [string]$Wim) {
    foreach ($d in 'boot', 'sources', 'EFI\Boot', 'EFI\Microsoft\Boot') { New-Item -ItemType Directory -Force (Join-Path $Root $d) | Out-Null }
    $b = "$env:SystemRoot\Boot"
    Copy-Item "$b\PCAT\bootmgr" "$Root\bootmgr"                       # Legacy start
    Copy-Item "$b\DVD\PCAT\BCD" "$Root\boot\BCD"
    Copy-Item "$b\DVD\PCAT\boot.sdi" "$Root\boot\boot.sdi"
    Copy-Item "$b\EFI\bootmgfw.efi" "$Root\EFI\Boot\bootx64.efi"      # UEFI start
    Copy-Item "$b\DVD\EFI\BCD" "$Root\EFI\Microsoft\Boot\BCD"
    Copy-Item $Wim "$Root\sources\boot.wim"
    if ((Get-FileHash $Wim).Hash -ne (Get-FileHash "$Root\sources\boot.wim").Hash) { throw 'The setup program was not copied correctly. Try another stick.' }
}

# 1. get the setup program first, so nothing is erased when the server is not reachable
$tmp = Join-Path $PSScriptRoot 'boot.wim'
$url = "$Server/wimboot-pe/boot.wim"
Write-Host "Getting the setup program from $url"
$size = [int64](& curl.exe -sI --max-time 10 $url | Select-String '^Content-Length:\s*(\d+)' | ForEach-Object { $_.Matches[0].Groups[1].Value } | Select-Object -Last 1)
if ($size -lt 1) { throw "The server does not answer. Be on the same network, start TinyPXE, and check the server address. Nothing was changed." }
& curl.exe -f --progress-bar -o $tmp $url
if ($LASTEXITCODE -or (Get-Item $tmp).Length -ne $size) { Remove-Item $tmp -ErrorAction SilentlyContinue; throw 'The download was not complete. Nothing was changed. Try again.' }
$head = [byte[]]::new(5); $fs = [IO.File]::OpenRead($tmp); [void]$fs.Read($head, 0, 5); $fs.Close()
if ([Text.Encoding]::ASCII.GetString($head) -ne 'MSWIM') { Remove-Item $tmp; throw 'The server sent something that is not a setup program. Nothing was changed.' }

if ($TestFolder) { Copy-BootFiles $TestFolder $tmp; Remove-Item $tmp; Write-Host "Test files are in $TestFolder"; return }

# 2. choose the stick
if (-not ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole('Administrators')) { throw 'Start this with Make-DeployUSB.cmd (it asks for administrator).' }
$sticks = @(Get-UsbStick)
if (-not $sticks) { throw 'No USB stick found (2 GB to 256 GB). Plug one in and try again.' }
$sticks | Format-Table @{n = 'Number'; e = { $_.Number } }, @{n = 'Name'; e = { $_.FriendlyName } }, @{n = 'Size GB'; e = { [math]::Round($_.Size / 1GB, 1) } },
    @{n = 'Drive'; e = { ($_ | Get-Partition -ErrorAction SilentlyContinue | Where-Object DriveLetter | ForEach-Object { "$($_.DriveLetter):" }) -join ' ' } } | Out-Host
$n = Read-Host 'Number of the stick to ERASE'
$disk = $sticks | Where-Object { "$($_.Number)" -eq $n.Trim() }
if (-not $disk) { throw 'That number is not in the list. Nothing was erased.' }
if ((Read-Host "Everything on '$($disk.FriendlyName)' will be deleted. Type ERASE to continue") -cne 'ERASE') { throw 'Stopped. Nothing was erased.' }

# 3. prepare it: MBR + active FAT32 starts on Legacy and on UEFI PCs
$mb = [int][math]::Min(16000, [math]::Floor($disk.Size / 1MB) - 16)
$free = [char[]](90..68) | Where-Object { -not (Test-Path "$($_):\") } | Select-Object -First 1
$dp = Join-Path $env:TEMP 'deployusb.txt'
"select disk $($disk.Number)", 'clean', 'convert mbr noerr', "create partition primary size=$mb", 'format quick fs=fat32 label=DEPLOY', 'active', "assign letter=$free", 'exit' | Set-Content $dp -Encoding ASCII
& diskpart.exe /s $dp | Out-Host
$bad = $LASTEXITCODE; Remove-Item $dp
if ($bad -or -not (Test-Path "$($free):\")) { throw 'Preparing the stick failed. Unplug it, plug it in and try again.' }
& bootsect.exe /nt60 "$($free):" /force /mbr | Out-Host
if ($LASTEXITCODE) { throw 'Making the stick startable failed.' }
Write-Host 'Copying files...'
Copy-BootFiles "$($free):" $tmp
Remove-Item $tmp
Write-Host "`nDONE. Eject drive $($free): before unplugging it." -ForegroundColor Green
