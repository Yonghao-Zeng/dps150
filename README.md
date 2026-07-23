# dps150

MIDAS frontend for DPS150 programmable power supplies. Talks to up to 4 units over USB serial at 115200 baud and exposes them as periodic MIDAS equipment.

## Build

Requires a MIDAS installation. `MIDASSYS` must point at it — there is no default:

```bash
export MIDASSYS=/path/to/midas
make
```

Output: `dps150_fe` (a MIDAS slow-control frontend).

## Running on WSL (Windows)

USB serial devices do not auto-appear in WSL. Use `usbipd-win` on the Windows side to forward them.

**One-time setup (Windows, admin PowerShell):**

```powershell
winget install usbipd
# Reboot Windows so the USBIP service starts.
```

**Per WSL session:**

```powershell
usbipd list                              # find the DPS150 by description; note its BUSID
usbipd bind --busid <BUSID>              # one-time per device, survives reboots
usbipd attach --wsl --busid <BUSID>      # re-run each WSL session
```

Verify from WSL:

```bash
ls /dev/ttyACM* /dev/ttyUSB*
```

If the device shows but you can't open it:

```bash
sudo usermod -aG dialout $USER
# log out of WSL and back in for the group to take effect
```

If `usbipd list` shows the device as "Not shared" and `bind` fails, Windows is likely holding the driver. Detach with `usbipd unbind --busid <BUSID>`, or use [Zadig](https://zadig.akeo.ie/) to replace the Windows driver with WinUSB.

## ODB layout

Created on first run under `/Equipment/DPS150%02d/`:

```
Settings/Devices/Device<i>/
  SerialPort                            # default = first /dev/ttyACM* or /dev/ttyUSB*
  Vset (V), Iset (A), Output            # setpoints
  Vmon (V), Imon (A), Status            # read back
Variables/
  Vmon_B<i>, Imon_B<i>, Vset_B<i>, Iset_B<i>, Output_B<i>   # history
```

Adding a new device = creating its ODB subtree; no code change required.

Polls every 2000 ms.