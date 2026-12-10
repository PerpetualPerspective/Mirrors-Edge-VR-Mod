MIRROR'S EDGE VR - v0.4.0-alpha

Native stereo rendering and 6-DOF head tracking for Mirror's Edge (2008), with
controller-driven hands, guns, melee, locomotion, and parkour.
Tested on Quest over Steam Link; motion interactions remain experimental.

INSTALLATION

1. Install the Microsoft Visual C++ Redistributable (x86) if you do not
   already have it: https://aka.ms/vs/17/release/vc_redist.x86.exe
2. Extract this ZIP. Do not run the launcher or installer from inside the ZIP.
3. Double-click "Mirrors Edge VR Launcher.bat" (recommended) to auto-detect
   your Mirror's Edge folder, install or update directly from GitHub
   (https://github.com/PerpetualPerspective/Mirrors-Edge-VR-Mod), open settings
   or logs, and launch in VR. Existing mevr.ini settings are always preserved.
   (Alternatively, double-click "Install Mirrors Edge VR.bat" to install the
   bundled files directly.)
4. Connect your headset with Steam Link and start SteamVR (see SteamVR /
   Steam Link setup below), then launch Mirror's Edge.

Manual install: copy the three files in the "files" folder into the game's
Binaries folder, beside MirrorsEdge.exe.

To uninstall, run "Uninstall Mirrors Edge VR.bat". It removes the mod files and
asks whether to keep your mevr.ini. The mod does not replace game assets;
automatic resolution can update the game's user settings. Do not edit the
installation's TdGame\Config files: the game checks their integrity.

Resolution defaults to Auto. Quit and relaunch after the first connected run
so the recorded headset size takes effect. If gameplay stays flat afterward,
quit and relaunch once; keep the log if this repeats.

If loading a chapter freezes, turn PhysX off in the game's settings. This was
also reported without the mod; the underlying cause remains unresolved.

REQUIREMENTS

Game:     Mirror's Edge (2008) for Windows, not Catalyst.
Headset:  Quest over Steam Link with SteamVR 2.17.2+ (tested). Other headsets
          and runtimes are untested (see SUPPORTED RUNTIMES).
Runtime:  Microsoft Visual C++ 2015-2022 Redistributable, x86:
          https://aka.ms/vs/17/release/vc_redist.x86.exe
          The x64 package alone is insufficient.
OS:       Windows 10 or 11.
Input:    Touch controllers, an XInput gamepad, or keyboard and mouse.

SUPPORTED RUNTIMES

Steam Link + SteamVR     Tested (Quest). Uses SteamVR's 32-bit OpenXR
2.17.2+:                 runtime (steamxr_win32.json).
Virtual Desktop (VDXR):  Untested in this release.
Meta Link / Air Link:    Untested. Meta's own 32-bit OpenXR runtime failed in
                         xrCreateSession in earlier tests.

SteamVR / Steam Link setup:
1. Update SteamVR to 2.17.2 or newer (beta branch if stable is older).
2. SteamVR Settings > OpenXR: press "Set SteamVR as OpenXR Runtime", then
   restart SteamVR. This registers the 32-bit runtime this game needs.
3. Start SteamVR first. For Quest, connect with the Steam Link app and wait
   until the headset and controllers track.
4. Launch Mirror's Edge from Steam, normally (not as administrator), and
   load a level.
5. Keep SteamVR's per-app resolution at 100% to start; it multiplies the
   mod's Auto resolution.

Menus on SteamVR: SteamVR keeps the Touch menu button for its dashboard.
Hold Y for one second for VR settings. For the game's pause menu (in gameplay,
flat menus, or cutscenes), hold the left thumbstick click for 0.8 s; a short
click is the in-game menu in flat menus (or cutscene skip); in gameplay
the in-game menu / objectives is on B. Quest controllers over
Steam Link use the Touch layout. Index and Vive have suggested bindings too
(not yet hardware-tested); SteamVR's controller binding UI can rebind every
action.

Troubleshooting: the mod picks the 32-bit runtime itself before OpenXR starts.
A 64-bit XR_RUNTIME_JSON inherited from a SteamVR launch is switched to the
32-bit sibling for this process only, and 32-bit API layers that cannot load
(ReShade, OBS, or a missing/64-bit DLL) are turned off for this process. Look
for [xr-runtime] lines in mevr.log.
- Flat, log says "NO USABLE 32-BIT OPENXR RUNTIME" (also shown on screen):
  update SteamVR and press "Set SteamVR as OpenXR Runtime", or use VDXR.
- VR starts on the wrong runtime: the other runtime is registered as the
  32-bit one; press "Set SteamVR as OpenXR Runtime" or close the other one.
- "elevated" warning: do not run the game or Steam as administrator.
- Buttons wrong or missing: check the logged interaction profile and reset
  the game's bindings in SteamVR's controller binding UI.

CONTROLS - TOUCH CONTROLLERS

Left controller:
  Thumbstick          Move / strafe
  Thumbstick click    Hold 0.8 s: native pause menu (quit to the main menu
                      from there). A tap does nothing in gameplay, so
                      clicking it while running opens nothing
  Trigger             Crouch / slide; fires a tracked left-hand pistol instead
  Grip                Jump with Hand tracking off; grip with it on
  X                   Reaction Time
  Y                   Short press: weapon action; hold 1 second: VR settings
  Menu                Native pause menu (SteamVR keeps it for its dashboard;
                      hold the thumbstick click there instead)

Right controller:
  Thumbstick L/R      Turn; Smooth or Snap in VR settings
  Thumbstick up/down  With Hand tracking on: jump / hold to crouch or slide
                      With Hand tracking off: native look axis
  Thumbstick click    Weapon zoom, where supported
  Trigger             Attack / fire; tracked guns use the holding hand's trigger
  Grip                Quick-turn / look behind with Hand tracking off;
                      grip with it on
  A                   Use / interact
  B                   Back / in-game menu and objectives, including the
                      tutorial menu

Center the stick between snaps or repeated jump/quick-turn inputs.
With a tracked left-hand pistol, the right trigger no longer fires it.

Motion features:
  Hand tracking and arm swing both default to On. Turn either off under
  Hands and movement if preferred. This tracks controllers, not bare hands.
  Guns, Melee, and Motion parkour have separate switches.

  Pickup:  Put your hand on a gun on the floor and squeeze that grip. A
           small rumble and a blue box mark the gun under your hand.
           It goes into the hand that took it. With empty hands, Y
           picks up the nearest gun lying around you. With a gun in
           hand Y throws it away, except in the 0.8 s after a pickup.
  Dual:    With a pistol drawn, pick up a second pistol with the other
           hand. Its trigger fires it; releasing its grip throws it.
           (DualWield in mevr.ini; left trigger won't crouch meanwhile.)
  Throw:   Release the holding grip while moving the controller. A pistol
           acquired with Y needs an initial squeeze to arm release-to-drop.
  Punch:   Make a fist and hit the enemy with it. The fist must reach
           their body at 2 m/s or more (PunchSpeed); pull back before the
           next punch. Any free hand, also while the other holds a gun.
           Crouched, it lands as the game's own crouched punch.
  Kick:    Not physical - kicking with your real legs does nothing.
           Press the right trigger while jumping for the game's jump
           kick (it also kicks while sliding).
  Throw at enemies: a thrown gun that strikes an enemy at 3.5 m/s or
           more (ThrowHitSpeed) hits them once.
  Two-hand aim: Squeeze the free grip on the gun's fore-end to steer the
           barrel with both hands and roughly halve recoil; release to let
           go. With a pistol, grip at the gun hand to cup it. A stocked
           gun's butt at your cheek or shoulder lowers recoil further.
  Pump/bolt: After each shot, pull the latched fore-end hand back about
           8 cm and forward (shotguns), or (Barrett) let go with the
           trigger hand, squeeze on the bolt handle above the grip, pull
           it straight back about 12 cm and push it home. Let go halfway
           and the bolt stays open. The trigger waits until then.
  Disarm:  Extend both hands and squeeze both grips together. The game's
           normal disarm conditions must be met.
  Run:     Swing your arms with Arm swing locomotion enabled.
  Jump:    With Arm swing locomotion enabled, swing both arms up fast from
           any height, or raise both hands overhead. A jump made while
           falling fires on touchdown (0.15 s). Choose Thrust, Overhead or
           Button under Hands and movement > Parkour feel.
  Crouch:  Enable Physical crouching in Comfort; also requires arm swing.
           Recenter while standing, then drop your head quickly to
           crouch/slide. A slow look down does not crouch (Quick squat to
           slide can be turned off).
  Vibration: pulses for grabs, wall runs, landings and ziplines; strength
           0-200% under Parkour feel. Optional tick per arm swing.
  Parkour: Grip ledges/pipes and move hand over hand. Push down while gripping
           to pull up from a ledge. Grip a bar with both hands and pump
           forward/back to swing; release both grips to leave it.
           Grabbing a pipe keeps your view (no automatic camera pan). On a
           narrow ledge walk the movement stick moves you sideways.
  Free grip: close a hand on any real edge (ledge, wall top, crate, rail,
           bar) or a pipe and it holds until you open it; move your hands to
           climb, two hands on two things works (pipe to pipe too; hands rest
           on the pipe's side), push
           yourself up until your hands are below your hips to glide up onto
           a top (only where you could really stand; crouched into vents).
           Open both hands to let go with your throw; jump just before or
           after letting go for a launch, toward where you look. Not during
           wall runs. Physical interactions > Free grip.
  Vent exits: crouched, you can step off the end of a vent (no more
           invisible wall at the mouth).
  Walls: Faith no longer puts a hand on a wall by herself; your hands
           stay yours.
  Taking hits and firing: the view no longer jumps up when Faith is hit
           or fires a gun, and a landing roll no longer drops the view
           through the floor.
  Free look: the game no longer limits where you can look while ledge
           walking, sliding, crouching, balancing, hanging or climbing;
           only cutscenes take the view.

Menus on the flat screen:
  Title and main menus, pause, loading screens, and videos appear on a flat
  virtual screen over a dark background; stereo gameplay switches back
  automatically. The screen stays where it appeared, so look around it freely;
  the game camera does not follow your head meanwhile. It is placed in front of
  you again after gameplay and when you recenter.
  Either thumbstick    Move between items; left/right changes options
  A or either trigger  Select
  B                    Back
  Grips                Previous/next page on the chapter shelf
  A control held through a switch is ignored until released. Distance, width,
  height, head-locked mode and menu controls: Calibration and menu > Flat screen.
  In-engine cutscenes (and tutorial camera stops) play on the same screen by
  default, exactly as the game directs them (your hands and body too). Gameplay controls do nothing then: B or a left stick click tap sends
  the game's skip (pad Back; the Training intro still plays in full), Menu or
  holding left stick click 0.8 s pauses. Afterwards stereo resumes where Faith ended up, facing her direction.
  Cutscenes = Stereo on the Flat screen page (CutsceneMode = stereo) plays them
  in stereo instead: only your headset turns the view (the scene never pans or
  shakes your head) and you ride along with the scene camera. A full body holds
  its legs in her last standing pose in scenes.
  NoCulling = on in mevr.ini stops scenery dropping out of view in scenes, at a
  real frame-rate cost (off by default).
  Launch logos: add SkippableMovies=StartupMovie under [FullScreenMovie] in
  Documents\EA Games\Mirror's Edge\TdGame\Config\TdEngine.ini, and any pad
  button then skips the whole logo reel. The mod does not edit that file.

Every firearm is tracked, each with its own weight, recoil and two-hand hold:
pistols, Taser, SMGs, rifles, the Minimi, the pump shotguns and the Barrett.
Heavy guns droop in one hand and lag behind fast moves. Guns > All guns off
keeps only Colt1911 and Glock18c tracked, as before; other weapons then
retain native handling. Contextual animations and eligibility checks remain
game-owned. mevr.ini keys and defaults: GunTracking = on, GunCycle = on,
GunWeight = 100, GunRecoil = 100, GunHaptics = 100 (the last three 0..200%),
EnemyGunDrops = on (every armed enemy drops its gun on death).

Standard gamepads retain native bindings, with hold-Y for VR settings.
Auto switches input source on fresh activity; Gamepad mode suspends motion
features while keeping their preferences and headset tracking.

VR SETTINGS

Hold Y for one second to open or close. Either stick up/down selects a row;
left/right adjusts it. A or right trigger confirms; B goes back. B on the main
page or Done closes the panel. Release inputs and center sticks to resume play.
Settings save automatically to the active mevr.ini.

Hands and movement:       Hand tracking, arm swing, guns, melee, parkour,
                          body visibility (hands only by default; forearms or full body)
                          (hands only: the body shows briefly during kicks so they hit)
                          (full body stays under your head with independent torso facing,
                          adjustable Body forward offset, and big-gap hide to hands-only;
                          BodyFollowHead = off in mevr.ini shows it where the game animates it)
  > Guns:                 Guns, all guns, gun weight/recoil/rumble (0-200%), pump/bolt by hand
  > Parkour feel:         Jump gesture, swing effort, stick walk only, quick squat, vibration
    > Parkour assists:    Experimental jump power, wall-jump, mantle, smoothing
      > Physical interactions: Door barge, beam balance input/gain/buzz,
                          landing roll, buttons and valves by hand (all on by default)
Comfort:                  Physical crouching, balance, camera locks (default on),
                          body-anchored view (default on), reticle
  > Comfort extras:       Speed/fall vignette, seated mode, one-time gesture hints
Graphics and performance: Frame cap, resolution, flares, FPS, UI size/height,
                          flat draw distance (default on; keeps the sky drawn)
Controllers and turning:  Auto/Quest/Gamepad, move heading, southpaw, Smooth/Snap, speed/angle
Calibration and menu:     Recenter, height & posture (standing calibration, seated offset,
                          floor align, reset), gun alignment/reset, panel size, flat screen,
                          defaults

Turn off the game's vertical sync. The default cap is Unlimited: the VR
runtime paces frames to the headset refresh. Your PC must still reach it; if
not, lower the SteamVR render resolution. A numeric cap is still available,
such as 60 FPS at 120 Hz.

Resolution defaults to Auto, sizing a 16:9 frame from the headset's requested
eye width. Quit and relaunch after the first connected run to apply it. The
headset size is cached during a run for the next launch; changing the headset
or Virtual Desktop render scale also needs a restart. Higher resolution costs
performance. Resolution, lens flares, and D3D9Ex are restart settings.
Choose Off to use the game's chosen resolution instead. Existing saved Off
or custom resolution settings are preserved when updating.

Comfort's animation pitch/roll/yaw locks default to On so scripted moves keep your view level.

Physical interactions: sprint straight at a door the game can barge and you go
through it (or shove it with an open hand); on a beam, lean the way you want
to go - tilt your head, hold your arms out like a pole and dip one hand, or
shift your weight - and the hand on the side you are tipping buzzes; squat
during a big drop to roll out of the landing; reach an open hand out slowly
to press a button or turn a valve (step away part-way and the wheel waits for
you to grab it again).
The release retains the tuned pistol alignment and bar-swing settings.
This release has Debug Overlay off and Detailed Logging on.
The example and compiled fallback use these same diagnostic defaults.

Keyboard shortcuts:
  Page Up       Recenter (also available in Calibration and menu)
  Hold Pause    Exit the game cleanly
  F6            Rescan if stereo fails after a level loads

KNOWN LIMITATIONS

- Light effects showing up in view: some light sources have a glare/flare
  effect that is just a screen effect on a flat screen, but in VR it can appear
  as a visible shape in your view. A fix is in progress.
- No sound when the game starts: click out of the game window (Alt+Tab to the
  desktop) and then back into it; sound returns once the game regains focus.

Motion interactions are experimental, and many animations take back control of
the arms. Stereo UI/effect fixes cover observed rendering paths; other scenes
may still need work. Glass reflections use one shared reflection image for both
eyes. Recent tutorial, reticle, and pipe-exit fixes need broader headset testing.
Performance depends on the scene and resolution.

REPORTING A BUG

https://github.com/letsgosportsteam/mirrors-edge-vr-mod/issues

Attach %LOCALAPPDATA%\MirrorsEdgeVR\mevr.log and include the mod version,
headset, runtime, controller type, motion settings, and reproduction steps.

With Detailed Logging enabled, mevr.log also records the OpenXR loader,
32-bit runtime/layer registrations, manifest and DLL checks, and captured
startup errors. Keep the complete log when VR fails to start. OpenXR errors
include names and numbers. Restart the game after correcting a startup problem;
VR initialization is attempted only once per launch.

Full instructions and development notes:
https://github.com/letsgosportsteam/mirrors-edge-vr-mod

LICENCE

MIT - the project and third-party notices are included as comments in mevr.ini.
Mirror's Edge is a trademark of Electronic Arts Inc. This project is not
affiliated with or endorsed by EA or DICE, contains no game code or assets,
and requires a legally obtained copy of the game.
