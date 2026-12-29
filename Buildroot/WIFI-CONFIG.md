# LoopPad WiFi Configuration

WiFi can operate in two modes: **client** (connects to an existing network) or **AP**
(creates its own network). The mode persists across reboots via `/data/config/network_mode`.

Ethernet (`eth0`) is always a DHCP client and is unaffected by WiFi mode changes.
It is brought up by `/etc/init.d/S11ethernet`, which is entirely separate from
the WiFi scripts — `S10network` and `switch-network-mode` touch `wlan0` only.
Manage it with `/etc/init.d/S11ethernet {start|stop|restart|status}`.

---

## Client Mode

The device connects to an existing WiFi network. DHCP assigns its IP address.

### Configure credentials

In the web page, open Settings, Advanced, WiFi Network. Enter the network name and
password, and press **Save and connect**. **Find networks** lists what is in range,
so that you can pick the name. This also works while the LoopPad is an
access point: it then leaves AP mode and joins the network. The page keeps one
network; a file with several is saved as `wpa_supplicant.conf.old` first. Networks
that accept only WPA3 are not supported.

Below the button the page then shows the LoopPad's WiFi address with a link to it, or
why it could not join (refused, usually a wrong password; not found; no address). If
the page was opened through the WiFi that was switched, it loses its connection before
there is an address. It then links to the LoopPad's name, such as
`http://looppad:8888/`, which works if the router knows the names of its clients.

As an access point, the LoopPad tries to search as well (`iw ... scan ap-force`),
which can interrupt the connection to it. If it cannot, the page shows the list
saved in `/run/looppad-wifi-scan.txt` just before it became an access point.

Or by hand: edit `/data/config/wpa_supplicant.conf` on the device:

```sh
ssh root@<device-ip>
vi /data/config/wpa_supplicant.conf
```

Example for a WPA2 personal network:

```
ctrl_interface=/run/wpa_supplicant
update_config=1
country=US

network={
    ssid="MyHomeNetwork"
    psk="MyWifiPassword"
    key_mgmt=WPA-PSK
}
```

### Switch to client mode

```sh
switch-network-mode client
```

The device will associate and obtain an IP via DHCP. Check the result:

```sh
ip addr show wlan0
```

### Persist across reboots

`switch-network-mode` writes `client` to `/data/config/network_mode`. The `S10network`
init script reads that file at boot and calls `switch-network-mode client` automatically.

---

## AP Mode

The device creates its own WiFi network. Connected clients receive addresses from a
built-in DHCP server. The device itself is always at `192.168.4.1`.

### Configure the access point

Edit `/data/config/hostapd.conf` on the device:

```sh
ssh root@<device-ip>
vi /data/config/hostapd.conf
```

Example:

```
interface=wlan0
driver=nl80211
ssid=LoopPad
hw_mode=g
channel=6
ieee80211n=1
wmm_enabled=1
auth_algs=1
wpa=2
wpa_passphrase=looperlative
wpa_key_mgmt=WPA-PSK
rsn_pairwise=CCMP
```

Key fields to change:

| Field           | Description                              |
|-----------------|------------------------------------------|
| `ssid`          | Network name visible to clients          |
| `wpa_passphrase`| Password (8–63 characters), default `looperlative` |
| `channel`       | WiFi channel (1–11; 6 avoids overlap)   |

### Switch to AP mode

```sh
switch-network-mode ap
```

The device will start broadcasting the configured SSID. Clients that connect will
receive addresses in the `192.168.4.10`–`192.168.4.50` range.

Connect to the LoopPad from another device:

```sh
ssh root@192.168.4.1
```

### From the pad: hold the bank button

In both run modes, holding the bank-select button (bottom-right of the 4x4 pad)
for 3 seconds or more and then releasing it switches to AP mode. A shorter press
opens bank selection as usual. AP mode also moves eth0 to `10.42.1.1/24` with its
own DHCP server, for a direct cable to a computer.

- **pusa mode:** pusalp1 does this, and its WiFi LED shows the state.
- **jack mode:** padd does this through `/usr/bin/looppad-wifi ap`. While WiFi
  is in AP mode the bank-select LED blinks, in its usual bank colour.

The AP passphrase can also be changed with the Looperlative SysEx, but only in
pusa mode. In jack mode, edit `/data/config/hostapd.conf` over ssh.

### AP mode lasts until the next reboot

`switch-network-mode` writes `ap` to `/data/config/network_mode`, and `S10network`
starts the AP from that file at boot. The looper application then switches back
to client mode: pusalp1 every time it starts (pusa mode), padd the first time it
starts in each boot (jack mode, `looppad-wifi boot-reset`). padd restarting
mid-session, e.g. after a Control Surfaces change in the web UI, keeps the AP up.

---

## Switching modes at runtime

Both commands take effect immediately without a reboot:

```sh
switch-network-mode client   # join an existing network
switch-network-mode ap       # become an access point
```

---

## First-boot setup

On first boot, `S05firstboot` copies default config templates to `/data/config/`:

- `wpa_supplicant.conf` — placeholder credentials; **edit before connecting**
- `hostapd.conf` — SSID `LoopPad`, passphrase `looperlative`. On every boot
  `S05firstboot` also resets the passphrase to `looperlative` if it is still one
  nobody chose: the `CHANGEME` placeholder, the old `looppad1234`, or the random
  one an older image generated (recognised by matching the
  `looppad-ap-password.txt` note it left on the boot partition, which is then
  deleted). A passphrase set by the SysEx or by hand is left alone.

To pre-configure WiFi before first boot, mount the data partition on the host and
edit the files directly:

The data partition is **p4** on the A/B layout (it was p3 before). Mount it on a
temporary directory — `/mnt` is usually in use on a dev machine:

```sh
MNT=$(mktemp -d)
sudo mount /dev/sdX4 "$MNT"
sudo vi "$MNT/config/wpa_supplicant.conf"
sudo vi "$MNT/config/hostapd.conf"
sudo umount "$MNT" && rmdir "$MNT"
```
