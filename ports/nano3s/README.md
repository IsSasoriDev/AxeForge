# AxeForge for the Avalon Nano 3S

> **Experimental, not yet run on a Nano 3S.** It is built and tested against a simulator of the
> miner's API (`sim/nano3s_sim.py`) and runs as the RISC-V binary under QEMU. If you have a Nano 3S
> with a debug image, a test report is very welcome.

The Nano 3S is not an ESP32 miner. It runs Linux on a Canaan K230 (RISC-V), and since November
2026 its firmware is open source: [Canaan-Creative/canaan_sdk_for_linux](https://github.com/Canaan-Creative/canaan_sdk_for_linux)
(MIT). So this port isn't the ESP32 firmware built for another board. It is AxeForge as a Linux
program that sits on top of Canaan's miner.

## How it fits

Canaan's firmware runs four processes. AxeForge keeps the three that drive the hardware and
replaces the web server:

| process | what it does | with AxeForge |
|---|---|---|
| `mm_miner` | power rail, fan, watchdog, config | kept |
| `asic_miner` | the A3197S chips | kept |
| `core_miner` | stratum and the miner API | kept |
| `miner_web` | Canaan's web page | **replaced by `axeforged`** |

`axeforged` serves the AxeForge web UI on port 80 and talks to `core_miner` over its trusted
socket `/run/avalon_miner_api.sock`, the same way Canaan's web server does. Nothing in the
mining path changes, so the chips run on Canaan's calibrated, tested driver.

## What works

- **Dashboard**: hashrate against the nominal rate, chip and board temperature, power, fan,
  shares, best share, the hour and 24-hour charts.
- **Work mode** (Tuning): Eco, Standard or Super, the Nano's own power levels. The setting is
  kept: if the mode changes behind AxeForge's back, it is set again within 30 s.
- **Quiet hours**: Eco through the night, then back to your mode.
- **Pools**: the three slots, with enable and disable. Changes take effect after a restart, which
  AxeForge does for you, as Canaan's firmware needs.
- **History**: each boot with Canaan's recorded reason (power-on, watchdog, no pool, low hashrate,
  update...), work mode changes, pool changes, hashing stopped or back.
- **Alerts**: Discord and Telegram for hashing stopped, a new best share and a found block.
- **Live logs** from `miner.log`, **restart**, **backup** of the settings.

Not on the Nano (hidden in its UI): the clock/voltage tuner, screen pages, Wi-Fi setup, firmware
upload, solar/heater, MQTT. Its clocks and voltages come from Canaan's per-chip calibration;
Wi-Fi is set up over Bluetooth with Canaan's app.

Settings live in `/data/userconfig/axeforge.json` and survive Canaan's updates.

## Build

On Linux (or WSL) with `g++-riscv64-linux-gnu`:

```sh
cd ports/nano3s
make dist        # build/axeforge-nano3s.tar.gz: static RISC-V binary, web UI, templates
```

`make` alone builds a native binary for testing:

```sh
python3 sim/nano3s_sim.py 4028 &
./build/axeforged --api tcp:127.0.0.1:4028 --port 8080 --share <dir with skeleton/ and index.html.gz> \
    --data /tmp/af --log /tmp/miner.log
```

## Install

**On a debug image** (Canaan's SDK default build has SSH, `root`/`root`):

```sh
scp build/axeforge-nano3s.tar.gz root@<miner>:/tmp/
ssh root@<miner> 'cd /tmp && tar xzf axeforge-nano3s.tar.gz && sh axeforge/install.sh'
```

`sh axeforge/install.sh --remove` puts Canaan's web page back.

**In the image**: add `meta-axeforge` to Canaan's SDK build and swap the web server:

```
# conf/bblayers.conf
BBLAYERS += "/path/to/AxeForge/ports/nano3s/meta-axeforge"
# conf/local.conf
AXEFORGE_SRC = "/path/to/AxeForge"
IMAGE_INSTALL:append = " axeforge"
IMAGE_INSTALL:remove = "miner-web"
```

then `./build.sh nano3s` and flash `build/images/<name>.kdimg` as the SDK README describes (hold
BOOT, `kburn -m nand`). Flashing replaces the factory firmware; keep the factory image to go back.

Stock Nano 3S units only take updates signed with Canaan's production key, so AxeForge can't be
installed through the stock web page's Upgrade button.

## Layout

```
src/axeforged.cpp   poller, status mapping, settings, quiet hours, History, alerts, routes
src/avalon.cpp      core_miner's API (UNIX socket or TCP)
src/http.cpp        a small HTTP/1.1 server
skeleton/           the API reply shapes of the ESP32 firmware, so the same web UI runs unchanged
sim/                a stand-in for core_miner's API
install/            init script and installer
meta-axeforge/      Yocto layer for Canaan's SDK
```
