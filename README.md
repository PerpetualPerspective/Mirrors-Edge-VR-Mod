# Mirror's Edge VR

A full 6-DOF OpenXR VR mod for **Mirror's Edge (2008 / PC)** with physical hand-driven parkour, roomscale walking, tracked two-handed & dual-wielded weapons, a realistic PIP sniper scope, interactive slow-mo disarms, physical world interactions, and laser-pointer theatre menus.

> **Credits:** Built upon the open-source foundation of [letsgosportsteam/mirrors-edge-vr-mod](https://github.com/letsgosportsteam/mirrors-edge-vr-mod).
>
> **Tested Runtimes:** Confirmed on **Steam Link** (Quest). The upstream mod was originally built on Virtual Desktop; Meta Link / AirLink is untested.

---

## Getting Started

### What you need
- A legitimate PC copy of **Mirror's Edge** (Steam, EA or GOG).
- A VR headset running **SteamVR**. Tested on Quest over **Steam Link**; Virtual Desktop, Meta Link / AirLink and other OpenXR runtimes are untested.
- The **Microsoft Visual C++ Redistributable (x86)**: [vc_redist.x86.exe](https://aka.ms/vs/17/release/vc_redist.x86.exe). Most PCs already have it.

### Install (one-click)
1. Download the release ZIP and **extract it** (don't run the installer from inside the ZIP).
2. Double-click **`Install Mirrors Edge VR.bat`**.
3. Confirm your auto-detected Mirror's Edge `Binaries` folder (or pick it manually).
4. Connect your headset with **Steam Link**, start **SteamVR**, then launch Mirror's Edge normally.

To restore the vanilla game, double-click **`Uninstall Mirrors Edge VR.bat`**.

### Manual install
Copy `d3d9.dll` and `openxr_loader.dll` from the ZIP's `files` folder (and optionally `mevr.ini.example`) into your Mirror's Edge `Binaries` folder, next to `MirrorsEdge.exe`, e.g.:
```text
<SteamLibrary>\steamapps\common\Mirrors Edge\Binaries\
```

---

## Controls (Quest / Touch)
- **Move Arms / Jog in Place:** Sprint (left stick walks/steers; disable `StickWalkOnly` in VR Settings for stick-only sprint)
- **Hold Arms Up:** Catch overhead ziplines (drop hands or crouch to release)
- **Physical Crouch:** Slide (running), **Coil** (mid-air), **Roll** (before landing)
- **Grips:** Grab ledges, pipes, bars, valves, guns, and fore-end two-hand hold (release to throw gun)
- **Triggers:** Shoot (both hands independently when dual-wielding), click in theatre menus
- **Kick (not physical):** kicking with your real legs does nothing. Press the **right trigger while jumping** for the game's jump kick (it also kicks while sliding)
- **Hold Left Thumbstick:** Pause game (SteamVR reserves the Touch Menu button)
- **Hold Y (1s):** Open / close the in-headset **VR Settings** menu

---

## Known Issues

- **Light effects showing up in view:** some light sources have a glare/flare effect that, on a flat screen, is just a screen effect. In VR it can appear as a visible shape in your view. A fix is in progress.
- **No sound when the game starts:** if the game is silent after launching, click out of the game window (Alt+Tab to the desktop) and then back into it. Sound comes back once the game regains focus.

---

## Features

### Full 6-DOF VR & Physical Locomotion
- **Simultaneous Stereo OpenXR Rendering:** Full 6-DOF VR with render-time head pose sync and body-anchored view.
- **1:1 Roomscale Walking:** Playspace acts as ground truth — walking in your room moves Faith's capsule 1:1 with stair step-up and wall collision.
- **Move Arms to Run, Overdrive & Jog-in-Place:** Pump your arms (or jog in place) to sprint, push harder for **Overdrive** speed bursts, and thrust upward to jump.
- **Physical Crouch — Slide, Coil & Roll:**
  - Crouch while running to **slide**.
  - Crouch **mid-air** to **coil** over obstacles.
  - Crouch **right before landing** to **roll** out of big drops.

### Physical Hand-Driven Parkour ("Free Grip")
- **Grab Ledges, Pipes & Swing Bars by Hand:** Reach out and grab ledges (flush palm placement), climb full red pipes and hop pipe-to-pipe, latch onto swing bars, fling/boost, and mantle.
- **Overhead Ziplines:** Hold your arms up overhead to catch a zipline; drop your hands below your head (or crouch) to let go.
- **Motion Beam Balance:** Balance on narrow beams by tilting your head or leaning.

### Tracked Weapons, Dual-Wielding & Realistic Sniper Scope
- **Every Gun Tracked in VR:** Two-handed lever aiming, weapon weight/lag, droop, recoil kick, shoulder bracing, and haptics.
- **Dual-Wielding:** Wield two pistols or full-auto SMGs (MP9 / Glock 18C) simultaneously — aim, fire, and drop/throw each hand independently.
- **Manual Pump & Bolt Action:** Physically rack shotgun pumps with your support hand, and work the **Barrett M95's** straight-pull stay-open bolt.
- **Realistic Sniper Scope:** Working Picture-in-Picture (PIP) optical scope on the Barrett M95 — bring the scope up to your eye to aim through it naturally.
- **Armed Parkour:** Keep full VR hand control to aim and shoot during **wallruns**, **wallrun-jumps**, **hurdle jumps (SpringBoard)**, and **slow-mo slides**.

### Physical Melee, VR Disarms & World Interactions
- **Real VR Punching & Thrown Weapons:** Throw physical punches with velocity tracking, grab guns dropped by enemies (or mid-air), and throw guns at enemies to stagger them.
- **Interactive VR Disarm Takedowns:** Slow-motion, beat-by-beat physical disarm choreography with visual hand prompts — snatch weapons straight out of enemy hands.
- **Hands-On World Interactions:** Push wall/elevator buttons by hand (elevators stay in 3D stereo VR), grab and crank **valve wheels**, and sprint or shove through doors to **Door Barge**.

### Theatre Mode, Laser Menus & Comfort
- **World-Locked Theatre Screen + VR Laser Pointer:** Main menu, Pause menu, loading screens, and cutscenes automatically switch to a world-locked flat screen with VR controller laser pointing (plus stick/button fallback).
- **In-Headset VR Settings Menu:** Tune movement, gun handling, comfort locks (pitch/roll/yaw), vignettes, hands-only/forearms/full-body visibility, and standing/seated height calibration.

---

## Building from Source

Requires **Visual Studio** (x86 C++ build tools) and the **OpenXR Loader SDK** (`x86`).

1. Copy `src\paths.local.ps1.example` to `src\paths.local.ps1` and set `$OpenXrSdk` to your local OpenXR SDK path.
2. Build `d3d9.dll`:
   ```powershell
   powershell -NoProfile -ExecutionPolicy Bypass -File src\build.ps1
   ```
3. *(Optional)* Package a clean playtester ZIP (binary + installer, no `.pdb` or source):
   ```powershell
   powershell -NoProfile -ExecutionPolicy Bypass -File tools\package-release.ps1 -Version v0.3.0-alpha
   ```

---

## License

Copyright 2026 PerpetualPerspective. Licensed under the **Apache License 2.0**: see [`LICENSE`](LICENSE) and [`NOTICE`](NOTICE). If you redistribute this mod or anything built from it, keep the `NOTICE` file with it.

Parts of the code come from [letsgosportsteam/mirrors-edge-vr-mod](https://github.com/letsgosportsteam/mirrors-edge-vr-mod) under the MIT License; that notice is kept in `NOTICE`.

---

## Credits & Third-Party Notices

- **[letsgosportsteam/mirrors-edge-vr-mod](https://github.com/letsgosportsteam/mirrors-edge-vr-mod)** — Original Mirror's Edge VR mod foundation and engine research.
- **MinHook** (Tsuda Kageyu) — BSD 2-Clause License (`third_party/minhook/LICENSE.txt`).
- **OpenXR SDK / Loader** (The Khronos Group Inc.) — Apache License 2.0.

See `THIRD-PARTY-NOTICES.txt` for full notices. Requires a legitimate PC copy of Mirror's Edge; no EA/DICE game code or assets are included.
