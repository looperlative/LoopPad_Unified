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

Edit `/data/config/wpa_supplicant.conf` on the device:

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
wpa_passphrase=<generated on first boot>
wpa_key_mgmt=WPA-PSK
rsn_pairwise=CCMP
```

Key fields to change:

| Field           | Description                              |
|-----------------|------------------------------------------|
| `ssid`          | Network name visible to clients          |
| `wpa_passphrase`| Password (8–63 characters)              |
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

### Persist across reboots

`switch-network-mode` writes `ap` to `/data/config/network_mode`. The `S10network`
init script reads that file at boot and calls `switch-network-mode ap` automatically.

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
- `hostapd.conf` — SSID `LoopPad`, with a **random passphrase generated on first
  boot**, unique to this device. No two devices share one and none is in this
  repo. Find it in any of three places:
  - `looppad-ap-password.txt` on the card's FAT boot partition (readable from
    any PC — the only route if you have no monitor and no network yet)
  - the boot console, and `/var/log/messages`
  - `/data/config/hostapd.conf` on the device, where you can change it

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
