# Network Boot Windows Deployment

Install a custom Windows image on many PCs over the local network. A PC network-boots, shows up on a web page, waits until you choose an image, and then installs Windows without anyone touching it.

![PXE Deployment Monitor](docs/monitor-list.png)

> **Warning: this erases disks.** When an image is assigned to a PC, disk 0 of that PC is wiped without another question. Try it on a spare PC first, and unplug extra disks you want to keep.

## How it works

```
PC network-boots
  TinyPXE sends iPXE               undionly.kpxe (Legacy) or ipxe-x86_64.efi (UEFI)
  iPXE asks the monitor            GET /boot?mac=...  and waits there until an image is assigned
  iPXE loads WinPE                 wimboot + boot.wim over HTTP
  WinPE runs deploy.cmd            opens the image share, partitions disk 0, applies the image,
                                   copies unattend.xml, writes the boot files, restarts
  Every step is reported           GET /status?mac=...&stage=...
```

One script handles both kinds of PC: UEFI gets a GPT disk, Legacy gets an MBR disk. Half of the disk becomes C: (Windows), the rest D: (Data).

## What is in this repository

| Folder | What it is |
|---|---|
| `monitor` | The web page and its server (Node.js, Express, SQLite) |
| `winpe` | The scripts that go inside `boot.wim` |
| `tinypxe` | The iPXE script and the TinyPXE settings to change |
| `share` | The answer file that skips the Windows setup questions |
| `usb-enable-pxe` | A USB stick that switches network boot on in the BIOS |
| `usb-deploy` | A USB stick that starts the deployment without network boot |

Not included, because they are not mine to share: Windows, `boot.wim`, TinyPXE, iPXE and wimboot. The steps below say where to get them.

## What you need

- A Windows PC as the server, with a fixed IP address, on a wired network. The examples use `192.168.1.10`.
- [Tiny PXE Server](http://erwan.labalec.fr/tinypxeserver/)
- [iPXE](https://ipxe.org): `undionly.kpxe` and `ipxe-x86_64.efi`
- [wimboot](https://github.com/ipxe/wimboot/releases)
- [Node.js](https://nodejs.org) 22.13 or newer
- A Windows 11 ISO, and a licence for every PC you install
- The network driver for your PCs, if WinPE does not have it

Replace `192.168.1.10` with your server's address in `tinypxe/winpe.ipxe`, `winpe/config.cmd` and `usb-deploy/Make-DeployUSB.ps1`.

## Setup

### 1. Make the Windows image

1. Install Windows on one PC. At the first setup screen press **Ctrl+Shift+F3** (Audit Mode).
2. Install your programs, drivers and updates. Restart until no update is pending.
3. Unplug the network cable, so the Store does not update apps in the background. An updated app can make Sysprep fail.
4. `manage-bde -status C:` must say "Fully Decrypted". If not: `manage-bde -off C:` and wait.
5. Run Sysprep. The PC switches off:
   ```
   C:\Windows\System32\Sysprep\sysprep.exe /generalize /oobe /shutdown
   ```
6. **Do not let it start Windows again.** Boot it from a Windows 11 USB stick, press **Shift+F10**, and use `diskpart` and `list volume` to find the drive letters. Then capture to a second drive:
   ```
   DISM /Capture-Image /ImageFile:E:\install.wim /CaptureDir:C:\ /Name:"Windows" /Compress:max
   ```

### 2. Share the images

1. Put `install.wim` in `D:\Images` on the server.
2. Copy `share/unattend.example.xml` to `D:\Images\unattend.xml`. Change the account name (`user`) and the password (`CHANGE-ME`).
3. Create a separate Windows account for the share, and give it **read-only** access. In PowerShell as administrator:
   ```powershell
   New-LocalUser pxeuser -Password (Read-Host -AsSecureString 'Password')
   New-SmbShare -Name images -Path D:\Images -ReadAccess pxeuser
   icacls D:\Images /grant "pxeuser:(OI)(CI)RX"
   ```

### 3. Prepare WinPE (`boot.wim`)

Copy `winpe/config.example.cmd` to `winpe/config.cmd` and fill it in. Copy `sources\boot.wim` from the Windows ISO to `D:\WinPE\boot.wim`. Then, as administrator, from this folder:

```
mkdir D:\WinPE\mount
DISM /Mount-Wim /WimFile:D:\WinPE\boot.wim /Index:2 /MountDir:D:\WinPE\mount
copy /Y winpe\startnet.cmd D:\WinPE\mount\Windows\System32\
copy /Y winpe\deploy.cmd   D:\WinPE\mount\Windows\System32\
copy /Y winpe\config.cmd   D:\WinPE\mount\Windows\System32\
copy /Y C:\Windows\System32\curl.exe D:\WinPE\mount\Windows\System32\
DISM /Image:D:\WinPE\mount /Add-Driver /Driver:D:\NICdrivers /Recurse
DISM /Unmount-Wim /MountDir:D:\WinPE\mount /Commit
```

- **Use index 2.** It is the one that boots. Changes to index 1 have no effect.
- Index 2 of the ISO file opens Windows Setup. If you see Setup instead of the script, remove `setup.exe` from the root and from `sources` of the mounted image, and make sure there is no `Windows\System32\winpeshl.ini`.
- The script reads the PC's details with `wmic`. Check that `Windows\System32\wbem\WMIC.exe` is in the image.

### 4. Set up TinyPXE

1. Unpack it to `D:\TinyPXE` and change the lines shown in `tinypxe/config.changes.ini` in its `config.ini`.
2. Fill `D:\TinyPXE\files` like this:
   ```
   undionly.kpxe
   ipxe-x86_64.efi
   winpe.ipxe              from this repository
   wimboot
   wimboot-pe\BCD          from the ISO: boot\BCD
   wimboot-pe\boot.sdi     from the ISO: boot\boot.sdi
   wimboot-pe\boot.wim     the one from step 3
   ```
3. Run `pxesrv.exe` as administrator. Allow it through the firewall.

**Keep ProxyDHCP on** if your router gives out IP addresses. With it off, TinyPXE becomes a second DHCP server on your network.

### 5. Start the monitor

```
cd monitor
npm install
set SERVER_IP=192.168.1.10
set IMAGES_DIR=D:\Images
npm start
```

Open `http://192.168.1.10:9000`. To run it as a Windows service, use `npm run install-service` as administrator instead of `npm start`. Allow port 9000 through the firewall.

| Variable | Default | |
|---|---|---|
| `SERVER_IP` | `192.168.1.10` | Address the PCs use to reach the server |
| `IMAGES_DIR` | `D:\Images` | Folder with the `.wim` files |
| `PORT` | `9000` | Port of the page. `deploy.cmd` and `winpe.ipxe` use 9000 too |
| `TINYPXE_PORT` | `8080` | HTTP port of TinyPXE |

Optional: the **Start TinyPXE** button runs a scheduled task named `TinyPXE`. Create it as administrator, signed in as the user who is normally logged in on the server:

```powershell
$a = New-ScheduledTaskAction -Execute 'D:\TinyPXE\pxesrv.exe' -WorkingDirectory 'D:\TinyPXE'
$p = New-ScheduledTaskPrincipal -UserId "$env:COMPUTERNAME\$env:USERNAME" -LogonType Interactive -RunLevel Highest
$s = New-ScheduledTaskSettingsSet -MultipleInstances IgnoreNew -ExecutionTimeLimit ([TimeSpan]::Zero)
Register-ScheduledTask -TaskName TinyPXE -Action $a -Principal $p -Settings $s
```

### 6. Install a PC

1. Switch on network boot in the PC's BIOS, and switch Secure Boot off.
2. Start it from the network. It shows up on the page as **Waiting**.
3. Choose an image and press **Assign**. The rest runs by itself.

![History of one PC](docs/pc-history.png)

When it is done, the assignment is cleared, so the PC is not installed again. If network boot stays **first** in the boot order, the PC waits at "Waiting for assignment" every time it starts. Put the disk first, or use the boot menu for network boot.

## The two USB sticks

**`usb-enable-pxe`: switches network boot on in the BIOS.** Copy the `EFI` folder to a FAT32 stick and start the PC from it in UEFI mode, with Secure Boot off. It reads the BIOS's own settings pages, finds the network boot setting by name, saves a backup on the stick, and changes it. After that it puts the network entry first in the boot order. If anything looks unusual, it stops and changes nothing.

It changes BIOS settings, so use it at your own risk. It has rules for two mini PC models and a general list of common names for others. The settings part has been used on one of those two models. The boot order part has only been tested in an emulator.

Build it yourself with `build.sh` (needs [zig](https://ziglang.org)). `build.sh test` builds a self-test that runs in QEMU.

**`usb-deploy`: starts the deployment without network boot.** Run `Make-DeployUSB.cmd`. It downloads `boot.wim` from your server and makes a stick that starts it in UEFI or Legacy mode. **It erases the stick.** It has not been used on a real PC yet.

## When something goes wrong

| What you see | Usual cause |
|---|---|
| `PXE-E79` or a size error | A Legacy PC got the UEFI file. Check `[arch]` and `filename` in `config.ini` |
| "Network never came up" | WinPE has no driver for the network card. For Realtek, the NDIS driver (`rt640x64.inf`) worked and the newer `rtcx21x64.inf` did not |
| Your script changes have no effect | You changed index 1 of `boot.wim`. Change index 2, and copy the file to `wimboot-pe` again |
| Stays at "No image assigned yet" | `curl.exe` is missing in `boot.wim`, or the monitor cannot be reached |
| `failed-mapshare` | Wrong share name, account or password in `config.cmd` |
| Sysprep fails | Read `C:\Windows\System32\Sysprep\Panther\setupact.log`. It names the app that blocks it |

## Security

Use this only on a network you trust.

- The monitor has no sign-in. Anyone on the network can assign an image, which erases a PC.
- `boot.wim` is sent over plain HTTP and contains the share password. That is why the share account must be read-only.
- `unattend.xml` holds the password of the new Windows account in plain text. Change that password after the installation.
- `config.cmd` and `unattend.xml` are in `.gitignore`. Do not commit them.
