# Installation

Everything (drivers, srsRAN, Python) runs inside a Docker image. The host
needs Docker with the compose plugin, git, and access to the SDR over USB.

## Docker, compose and git

Tested on Arch Linux. The other commands use each distribution's standard
packages and were not tested with this project.

**Arch Linux / Manjaro**
```bash
sudo pacman -S docker docker-compose docker-buildx git
```

**Ubuntu 22.04 / 24.04**
```bash
sudo apt update
sudo apt install docker.io docker-compose-v2 git
```

**Debian 12**: Debian's own `docker-compose` package is the old v1, so use
Docker's repository: follow <https://docs.docker.com/engine/install/debian/>
(installs `docker-ce` and `docker-compose-plugin`), then:
```bash
sudo apt install git
```

**Fedora**
```bash
sudo dnf install moby-engine docker-compose git
```
(or Docker's own packages: <https://docs.docker.com/engine/install/fedora/>)

**openSUSE Tumbleweed / Leap**
```bash
sudo zypper install docker docker-compose git
```

Then, on every distribution, start Docker and allow your user to use it:
```bash
sudo systemctl enable --now docker
sudo usermod -aG docker $USER
```
Log out and back in (or reboot) so the `docker` group applies to all your
programs; `newgrp docker` only applies to the current terminal.

## Optional host tools

Not needed to run the project (the image has them), but handy to check that
the SDR is seen by the host:

| Distribution | Command |
|---|---|
| Arch | `sudo pacman -S hackrf usbutils` |
| Ubuntu / Debian | `sudo apt install hackrf usbutils` |
| Fedora | `sudo dnf install hackrf usbutils` |
| openSUSE | `sudo zypper install hackrf usbutils` |

```bash
lsusb            # the SDR should be listed
hackrf_info      # HackRF only
```

## GPS receiver (optional)

With a GPS receiver and `gpsd` on the host, every reading gets a GPS position;
otherwise the web app uses the browser's position or one set on the map (see
[Location](webapp.md#location)).

| Distribution | Command |
|---|---|
| Arch | `sudo pacman -S gpsd` |
| Ubuntu / Debian | `sudo apt install gpsd gpsd-clients` |
| Fedora | `sudo dnf install gpsd gpsd-clients` |
| openSUSE | `sudo zypper install gpsd` |

Point gpsd at the receiver (often `/dev/ttyACM0` or `/dev/ttyUSB0`): on
Debian/Ubuntu set `DEVICES="/dev/ttyACM0"` in `/etc/default/gpsd`, on other
distributions in `/etc/gpsd` or `/etc/sysconfig/gpsd`. Then:
```bash
sudo systemctl enable --now gpsd
gpspipe -w -n 10 | grep TPV      # should show "mode":2 or 3 with lat/lon
```
gpsd listens on `127.0.0.1:2947`; the container reaches it through the host
network.

**Receivers with a Prolific PL2303** (USB `067b:2303`, e.g. GlobalSat BU-353
and other SiRF Star III units, `/dev/ttyUSB0`): the gpsd package leaves the
hotplug rule for this generic USB-serial chip commented out, so gpsd drops the
receiver when it is unplugged and does not take it back. Enable it for the
PL2303 only:
```bash
echo 'SUBSYSTEM=="tty", KERNEL=="ttyUSB*", ATTRS{idVendor}=="067b", ATTRS{idProduct}=="2303", SYMLINK+="gps%n", TAG+="systemd", ENV{SYSTEMD_WANTS}+="gpsdctl@%k.service"' | sudo tee /etc/udev/rules.d/61-gpsd-pl2303.rules
sudo udevadm control --reload && sudo systemctl restart gpsd
```
Several sources can be listed, first preferred:
`DEVICES="/dev/ttyUSB0 udp://0.0.0.0:29998"`.

**Keep the GPS receiver away from USB 3.** USB 3 ports, cables and devices
radiate broadband noise around 1.5 GHz, where GPS L1 is (1575 MHz). Next to
the MacBook and the bladeRF (USB 3, ~120 MB/s), two SiRF III receivers saw no
satellite at all for 25 minutes, even outside the window and after cold and
factory resets; on a 2 m USB 2 extension one had a 3D fix in 15 s (4
satellites, SNR 30-35 dB). Without a fix these receivers report their
firmware's default date (June 2026), not an error in the system clock.

**A phone's GPS instead of a receiver** (e.g. on a MacBook, which has no GPS:
its location is Wi-Fi based). On Android, *GPSd Forwarder* (F-Droid, open
source) sends the phone's NMEA by UDP to a host and port. gpsd reads it with:
```bash
# /etc/default/gpsd
DEVICES="udp://0.0.0.0:29998"
GPSD_OPTIONS="-n"
```
If the scanner runs in a VM behind NAT (UTM's *Shared Network*, VM at e.g.
192.168.64.3), the phone cannot reach the VM: point the app at the Mac's IP
(`ipconfig getifaddr en0`, Mac and phone on the same Wi-Fi or the phone's
hotspot) and relay on the Mac with
`socat -u UDP-RECV:29998 UDP-SENDTO:192.168.64.3:29998` (`brew install socat`).
Check with `gpspipe -w -n 5` (TPV with `"mode":3`). Take the app out of
Android's battery optimisation: when it pauses, readings fall back to the
browser position. Measured indoors: 3D fix, ±27-49 m; better outdoors.

## RTL-SDR dongles

The kernel's DVB-T driver grabs RTL2832 dongles; blacklist it so SDR software
can use them:
```bash
echo -e "blacklist dvb_usb_rtl28xxu\nblacklist rtl2832\nblacklist rtl2830" | sudo tee /etc/modprobe.d/blacklist-rtlsdr.conf
sudo modprobe -r dvb_usb_rtl28xxu rtl2832
```
