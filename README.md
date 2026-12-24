# OC Spaghetti

OpenCreator plugin for the **Flashforge Creator 5 / 5 Pro**: detects failed prints ("spaghetti",
detached parts) from the printer camera and pauses, cancels or alerts. Everything runs **on the
printer**, in native C, with no cloud and no Python.

It uses the **PrintGuard** detection models by Oliver Bravery (Standard and Light) on
**NCNN built with MSA**, the SIMD unit of the Creator's XBurst2 CPU: about 4 times faster than a
generic MIPS build.

| Model | Time per frame (Creator 5, MSA) | RAM while printing |
|---|---|---|
| Standard (more accurate) | ~0.6 s | ~25 MB |
| Light (faster) | ~0.25 s | ~27 MB |

The model is loaded only while a print is running and is freed afterwards. The daemon runs at the
lowest CPU priority (`nice 19`), so Klipper always comes first.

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

With OpenCreator Notifier 0.8.0+ the "OpenCreator Notifier" card sends your own text, with optional risk, file,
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
