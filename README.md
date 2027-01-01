# OC Spaghetti

<img src="https://repository-images.githubusercontent.com/1504799706/b2ff8b31-99b2-4e4a-9bbf-aed744947c43" alt="OC Spaghetti" width="700">

OpenCreator plugin for the **Flashforge Creator 5 / 5 Pro**: detects failed prints ("spaghetti",
detached parts) from the printer camera and pauses, cancels or alerts. Everything runs **on the
printer**, in native C, with no cloud and no Python.

> **Disclaimer:** use this plugin at your own risk. It can miss failed prints, and it can warn about, pause or cancel
> good ones. It is not a safety device: do not rely on it to prevent fire, damage or injury, and do not leave the
> printer unattended because of it. The author takes no responsibility for any damage to the printer, to prints, to
> property or to people, caused by using it or by its not working.
>
> This plugin is provided "as is", without warranty of any kind, express or implied. Whoever installs or uses it does so entirely at
> their own risk and under their own full responsibility. To the maximum extent permitted by law, the author accepts no
> liability of any kind for any damage, loss or injury, direct or indirect, to the printer, to prints, to property, to data or
> to people, arising from installing it, using it or not being able to use it. By installing it you accept these terms.

- **Based on [PrintGuard](https://github.com/oliverbravery/PrintGuard)**: it uses its detection models.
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

## Only one spaghetti detector at a time

This plugin cannot be installed together with `sep-ai`, because both use the same camera. The installer asks which one
to keep, and removes nothing without a yes.

## Printer or SBC?

There is a version for the SBC too, [oc-tunneled-spaghetti](https://github.com/pappicio/oc-tunneled-spaghetti), in Python: nothing runs on the
printer. **Only one of the two is installed**, and this installer asks:

| Printer | With an SBC | Without |
|---|---|---|
| **512 MB** | asks: here or on the SBC | installs here |
| **256 MB** | goes on the SBC, after a yes | stops: not enough memory |

If you choose the SBC, it is installed there from here: without a password after `oc-plugin link`, else over SSH. If the SBC already has
it, this installer says so and stops. Updates never ask and never stop.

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

## On the touchscreen

With [HappyScreen](https://opencreatorcfw.github.io/happyscreen/) 0.8.0 or newer the printer's touchscreen can have a **Spaghetti**
page. Turn on **Add to HappyScreen** in the web page and tick what you want there; it is saved at once. It is off until you want it.
On the screen: **Settings**, **HappyPlugins**, or hold a widget on the home screen and add **Spaghetti**.

- It can show the risk of now and the last alert, switch detection on and off (always, or for this print only), resume a paused
  print (two taps), test the picture of now and send a test notification.
- The choice is kept on the printer, so it is the same for this plugin and for oc-tunneled-spaghetti.
- The page talks with this plugin through Moonraker, never through Klipper, and only while it is open. The API Server of the printer
  (1.25.0 or newer) puts it there and takes it away.

## Notifications

OC Spaghetti connects to **[OpenCreator Notifier](https://github.com/pappicio/opencreator_notifier)**, which
delivers the alerts through **15 providers**:

Bark, Discord, Email (SMTP), Google Chat, Gotify, Home Assistant, Matrix, Mattermost, Microsoft Teams, ntfy,
Prowl, Pushover, Pushsafer, Slack, Telegram.

```sh
oc-plugin install https://github.com/pappicio/opencreator_notifier     # on the printer: SoC and tunneled mode
oc-plugin install https://github.com/pappicio/oc-tunneled-notifier     # or on the SBC
```

One of the two is enough. From 0.4.0 OC Spaghetti finds it by itself at every message, on the printer or on the SBC
(address of the SBC: OpenCreator's link, else `remote_host` of API Server).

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
choose the action. See the disclaimer at the top.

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
| Creator 5 (SoC) | [api-server](https://github.com/pappicio/api-server) | dashboard of the Creator, SoC / tunneled switch, sync with the SBC |
| SBC | [oc-plugin manager for SBC](https://github.com/pappicio/oc-plugin-manager-for-SBC-) | `oc-plugin` on the SBC: installs and starts its plugins |
| SBC | [oc-tunneled-mode-monitor](https://github.com/pappicio/oc-tunneled-mode-monitor) | dashboard of the SBC, SoC / tunneled switch, sync with the Creator |

The two machines find each other with OpenCreator's own link ([oc-plugin link](https://opencreatorcfw.github.io/cfw/rpi-klipper/link/)): mDNS is not needed any more. The plugins opencreator-mdns and oc-tunneled-mdns are removed when all the plugins on both machines are up to date.

For itself, this plugin also installs or checks:

- if `sep-ai` is installed, asks which one to keep
- the Mainsail menu entry
- if you turn it on, its page on the touchscreen (removed with the plugin)

- **At install** it asks if an SBC is connected. If yes, it asks IP address (suggested when the two are linked), user `[pi]`,
  SSH port `[22]` and password. Without an SBC, only the Creator side is installed.
- What is already there is updated only when its repository has a newer version; its settings stay. The password goes to `ssh` only and is not stored.
- **An update** asks for the other machine only if something is missing there or too old.
- If the other machine is off or the password is wrong, this plugin is installed all the same.
- During a print nothing of this is installed. To run the check later, from the plugin folder: `sh scripts/oc-peer.sh`
- **Uninstalling** removes only this plugin, never the ones in the table.
