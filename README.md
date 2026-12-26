# OC Spaghetti

<img src="https://repository-images.githubusercontent.com/1504799706/b2ff8b31-99b2-4e4a-9bbf-aed744947c43" alt="OC Spaghetti" width="700">

OpenCreator plugin for the **Flashforge Creator 5 / 5 Pro**: detects failed prints ("spaghetti",
detached parts) from the printer camera and pauses, cancels or alerts. Everything runs **on the
printer**, in native C, with no cloud and no Python.

- **Based on [PrintGuard](https://github.com/oliverbravery/PrintGuard)**: it uses its detection models.
- **An alternative to [Creator 5 AI (c5-ai)](https://github.com/FlashForge-C5-Modding-Group/c5-ai)**: one or
  the other, never both. If c5-ai is installed, the installer asks to remove it; if you say no,
  OC Spaghetti is not installed.
- **Works with [OpenCreator Notifier](https://github.com/pappicio/opencreator_notifier)**: alerts with the
  photo on Telegram, Discord, email, ntfy and more, **15 providers** in all.

## Where it comes from

The detection models (Standard and Light) come from **PrintGuard** by Oliver Bravery. The weights are
unmodified, only converted from ONNX to NCNN. Around them, OC Spaghetti is a native C daemon with its own web
page, made for the Creator 5: the models run on [NCNN](https://github.com/Tencent/ncnn) **built with MSA**,
the SIMD unit of the Creator's XBurst2 CPU, about 4 times faster than a generic MIPS build.

| Model | Time per frame (Creator 5, MSA) | RAM while printing |
|---|---|---|
| Standard (more accurate) | ~0.6 s | ~25 MB |
| Light (faster) | ~0.25 s | ~27 MB |

The model is loaded only while a print is running and is freed afterwards. The daemon runs at the
lowest CPU priority (`nice 19`), so Klipper always comes first.

## Alternative to c5-ai: only one can be installed

> **WARNING: OC Spaghetti and [Creator 5 AI (c5-ai)](https://github.com/FlashForge-C5-Modding-Group/c5-ai)
> cannot be installed together.** They do the same job: both read the printer camera and both can act on
> the print, so you would get double alerts and double pauses, and spend CPU and RAM twice. Choose one.

If c5-ai (plugin id `sep-ai`) is on the printer, also when it is disabled, the installer stops and asks:

```text
[OC Spaghetti] Creator 5 AI (c5-ai) is already installed.
Remove Creator 5 AI (c5-ai) and go on? Its settings and photos are kept. [y/N]:
```

- **`y`**: runs `oc-plugin remove sep-ai --keep-data`, then goes on with the installation.
- **`n`, or just Enter**: c5-ai stays as it is and OC Spaghetti is **not** installed.
- **No terminal to ask on**: OC Spaghetti is not installed. Run `oc-plugin remove sep-ai`, then install again.

An update of OC Spaghetti never removes anything: if it finds c5-ai it only prints a warning.
The check is made when OC Spaghetti is installed. **c5-ai does not check for OC Spaghetti**, so to go back
to c5-ai remove this one first:

```sh
oc-plugin remove oc-spaghetti
oc-plugin install sep-ai
```

## Install

On the Creator, over SSH, in SoC or in tunneled mode (never on the SBC):

```sh
oc-plugin install https://github.com/pappicio/oc-spaghetti
```

Update with `oc-plugin update oc-spaghetti`, remove with `oc-plugin remove oc-spaghetti`: settings and
alert snapshots stay in `/usr/data/opencreator/oc_spaghetti_data` (delete it to start from zero).

First steps:

1. Open `http://<printer IP>:8793/` and check that the camera image is live.
2. Drag the 4 corners of the watched zone onto the bed.
3. Leave the action on **Alert only** for a few prints and look at the history.
4. If there are no false alarms, choose pause, cancel or your G-code.

## Features

- Watches only while Klipper is really printing (not during heating and homing before the first layer).
- Alert when the risk stays above the threshold for N frames in a row (default 0.75 x 3, like PrintGuard).
- Actions: **alert only**, **pause**, **pause and nozzle heaters off after N minutes** (bed kept warm),
  **cancel**, **custom G-code**. Cooldown between alerts, and the pause is retried if Klipper does not take it.
- Optional pause if the camera drops out or the image freezes.
- "Ignore until the print ends", stop/start detection, resume from the page.
- Watched zone with 4 free corners dragged on the live camera (follows the bed in perspective): it is straightened to a rectangle before the model, wide zones are split into overlapping squares.
- Live risk, last frames chart, 24 h history, alert snapshots (up to 40 per print).
- Works in SoC and in tunneled mode (Moonraker of the SBC from api-server's `remote_host`).
- Page in Italian/English (Auto).

Web page: `http://<printer IP>:8793/` (also in the Mainsail menu).
Settings: `/usr/data/opencreator/oc_spaghetti_data/config.json`; snapshots in `alerts/`.

## Notifications

OC Spaghetti connects to **[OpenCreator Notifier](https://github.com/pappicio/opencreator_notifier)**, which
delivers the alerts through **15 providers**:

Bark, Discord, Email (SMTP), Google Chat, Gotify, Home Assistant, Matrix, Mattermost, Microsoft Teams, ntfy,
Prowl, Pushover, Pushsafer, Slack, Telegram.

```sh
oc-plugin install https://github.com/pappicio/opencreator_notifier
```

Set up your providers in the notifier page. The notifier is optional: without it OC Spaghetti still detects,
pauses and cancels, it just does not send messages to your phone.

With version 0.8.0+ the "OpenCreator Notifier" card of the OC Spaghetti page sends your own text, with optional risk, file,
layer, print time, action and the frame of the alert, and can run a macro. Nothing to create in the notifier.
The action (pause, cancel...) never goes through the notifier, so it works even if that is off.
The alert is also written in the console with `RESPOND`; with *pause* the notifier may send its usual
"paused" notification too.

## Experimental

Like every vision model it can miss failures and give false alarms (PrintGuard's own test:
the Light model caught 10 of 20 failed prints with no false alarm on 70 good ones). **It does not
replace watching your printer.** Start with "Alert only", check the history on a few prints, then
choose the action. No responsibility is taken for damage or failed prints.

## Build (Ubuntu VM with the Ingenic toolchain)

```sh
sh build.sh        # NCNN (MSA) once, then scripts/oc-spaghetti
```

## Licence

AGPL-3.0-only (LICENSE). Credits and third-party licences in NOTICE:

- Detection models: **PrintGuard** Standard and Light, (C) 2026 Oliver Bravery,
  https://github.com/oliverbravery/PrintGuard, AGPL-3.0-only with attribution (models/LICENSE-PrintGuard.md).
  The weights are unmodified, only converted from ONNX to NCNN (fp32).
- NCNN by Tencent, BSD 3-Clause (licenses/LICENSE-ncnn.txt). stb_image by Sean Barrett, public domain.

## What it installs or checks

The OpenCreator plugins work together, so installing or updating any of them checks that these are present on both
machines, and installs the missing ones:

| Machine | Plugin | What it is for |
|---|---|---|
| Creator 5 (SoC) | [opencreator-mdns](https://github.com/pappicio/opencreator-mdns) | the name `opencreatorsoc.local` |
| Creator 5 (SoC) | [api-server](https://github.com/pappicio/api-server) | dashboard of the Creator, SoC / tunneled switch, sync with the SBC |
| SBC | [oc-plugin manager for SBC](https://github.com/pappicio/oc-plugin-manager-for-SBC-) | `oc-plugin` on the SBC: installs and starts its plugins |
| SBC | [oc-tunneled-mode-monitor](https://github.com/pappicio/oc-tunneled-mode-monitor) | dashboard of the SBC, SoC / tunneled switch, sync with the Creator |
| SBC | [oc-tunneled-mdns](https://github.com/pappicio/oc-tunneled-mdns) | the name `opencreatorsbc.local` |

For itself, this plugin also installs or checks:

- if Creator 5 AI (`sep-ai`) is installed it asks to remove it: only one of the two can work
- the Mainsail menu entry

- **At install** it asks if an SBC is connected. If yes, it asks IP address (suggested when `opencreatorsbc.local` answers), user `[pi]`,
  SSH port `[22]` and password. Without an SBC, only the Creator side is installed.
- What is already there is never touched. The password goes to `ssh` only and is not stored.
- **An update** asks for the other machine only if something is missing there.
- If the other machine is off or the password is wrong, this plugin is installed all the same.
- During a print nothing of this is installed. To run the check later, from the plugin folder: `sh scripts/oc-peer.sh`
- **Uninstalling** removes only this plugin, never the ones in the table.
