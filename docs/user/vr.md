# Virtual reality (OpenXR)

> [!NOTE]
> Inherited from openQ4 and not yet checked against PREY. This page describes what the engine code does; PREY behavior stays validation-pending until the [rebase status ledger](../dev/prey-rebase/status-ledger.md) records evidence for it.

openPR06's engine carries openQ4's OpenXR support for PC VR headsets. It draws
the game in stereo at your headset's resolution, tracks your head, turns a
motion controller's aim into player input, and shows the HUD, menus, loading
screens and video cinematics on floating screens in front of you.

VR mode is **experimental**. It has been checked only against openQ4's
simulated OpenXR runtime (`tools/tests/openxr_vr_prey_smoke.py`), not on a real
headset. Nobody has yet played PREY's wall-walking, gravity changes, portals or
spirit walk in a headset.

OpenXR is built into the SDL3 client on Windows and Linux (Meson option
`openxr`, on by default when it can be built). Dedicated servers never include
it.

## What PREY's game module does in VR

openQ4 built part of its VR support into its Quake 4 game code. openPR06 ports
the core of it into PREY's game module (`hhPlayerView`, `hhPlayer`, `hhWeapon`):

- your own first-person view is drawn once per eye, in stereo, from your
  tracked head;
- the head tracking follows PREY's gravity: on a wall-walk or after a gravity
  flip, your play space turns with your character, so "up" in the headset is
  your character's up;
- you hear from where your head is;
- the comfort vignette darkens the edges of your view while the stick moves
  or turns you;
- aiming with the controller (`vr_aimMode 1`), you hold your gun in your
  weapon hand, full size, and your shots leave from it along the controller's
  aim (see [Weapon position](#weapon-position)); in menus, a visible pointer
  beam extends from the weapon hand to the floating menu screen while the
  world aim marker stands down;
- a red dot marks where your shot lands, at the target's depth, in place of
  the crosshair; `vr_aimLaser 2` adds a beam from the gun's muzzle;
- your weapon hand's controller kicks with each shot, and both controllers
  shake when you're hit;
- the rifle's scope magnifies both eyes;
- view bob, screen shake and the view's weapon kick stay out of the eyes. The
  low-health tint, spirit walk's tint, view overlays and fades go into the
  eyes; screen blobs and the HUD go on the floating HUD.

These play flat on the floating screen instead: cutscenes and other scripted
cameras, third person (`pm_thirdPerson`), the death view, and riding the
shuttle or any other vehicle.

Still missing next to openQ4:

- a left-handed hold: with `vr_leftHanded 1` the gun moves to your left
  hand, but PREY's view models aren't mirrored, so a gun that draws Tommy's
  hand (the wrench, the crawler grenade) still draws a right hand;
- your own body in the headset (`vr_body`), including arms reaching to the
  gun in your hand;
- physical crouching: the engine flags a crouched head, but PREY's game
  doesn't read the flag, so use your crouch button;
- room-scale collision feedback;
- stereo in vehicles, and the effects that capture the screen (motion blur,
  scratch overlays), which stand down in the eyes.

## What you need

- A PC VR headset and an **OpenXR runtime that supports OpenGL or Vulkan**,
  set as the system's active OpenXR runtime:
  - **SteamVR** (Valve Index, HTC Vive, Pimax, Bigscreen and many others);
  - the **Meta Quest Link** PC app for Quest headsets over Link or Air Link;
  - **Monado** on Linux.

  Windows Mixed Reality's own runtime does not support OpenGL. On a WMR
  headset, run the game through SteamVR instead.
- Either renderer: **OpenGL** (the default) or **Vulkan** (`r_renderApi
  vulkan`). On Vulkan the runtime picks the GPU your headset is attached to,
  so turning VR on for the first time restarts the renderer once.
- On Linux, either renderer works on an X11 desktop. On a Wayland desktop,
  use Vulkan, or OpenGL with a runtime that can bind it there (Monado can;
  SteamVR cannot, so with SteamVR start openPR06 with the environment variable
  `OPENPR06_FORCE_X11=1` to run it through XWayland).

## Turning VR on

1. Start your headset and its OpenXR runtime (for example SteamVR).
2. Open **Options -> Game Options -> Virtual Reality** in the retained menu and
   set **VR Mode** to **On** (or **Automatic**), or enter `vr_enable 1` at the
   console. VR starts at once. The setting is saved, so the next launch starts
   in VR on its own. You can also launch with `+set vr_enable 1`.

The **Options -> Game Options -> Virtual Reality** tab exposes VR mode,
headset detection, play space, recenter and height calibration, aim mode, aim
laser, left-handed mode, weapon aim pitch/yaw, movement direction, turn mode,
snap turn angle, comfort vignette, room scale, haptics, VR HUD size, headset
3D audio (HRTF), and the **Separate VR Config Profile** controls. The console
settings below cover everything on that page plus finer tuning options.

When VR is on, the desktop window shows what your left eye sees. To turn VR
off again, enter `vr_enable 0`.

If the headset isn't connected yet, openPR06 waits for it and starts VR as soon
as it appears.

In single player, taking the headset off or opening your runtime's own menu
(the SteamVR dashboard, the Meta menu) pauses the game on the pause menu.
Resume from the menu when you're back. Set `vr_pauseOnFocusLoss 0` to keep
the game running instead. Multiplayer can't pause, so there the game carries
on.

If you quit SteamVR, or the runtime closes VR some other way, the game carries
on in its desktop window (paused on the menu in single player). Enter
`vr_restart` to go back into VR; it looks for the runtime and the headset at
once. `vr_enable` stays on, so the next launch starts in VR as usual.

If an XR frame or session fails, the engine clears held VR controls and
returns to desktop rendering. Session failures retry after three seconds; a
stopped or lost runtime waits for `vr_restart`. openQ4 checked this recovery
with a simulated OpenXR runtime; real-headset qualification remains open.

The ordinary `screenshot` command captures a desktop view during VR gameplay.
On OpenGL, for a developer capture of the last rendered eye, use
`screenshot image _vrEyeColor0 "screenshots/vr-left.tga"` or `_vrEyeColor1` for the
right eye. These are engine render-target captures.
Use `screenshot image _vrScreenColor "screenshots/vr-hud.tga"` to capture the
separate HUD surface. The Vulkan renderer keeps its eye targets to itself, so
those image names exist only on OpenGL.

If the desktop window is minimized or hidden behind the headset's own
display, the headset keeps rendering; only the desktop mirror waits for the
window to come back.

## Controls

Controllers act like a gamepad, so your gamepad bindings apply and you can
rebind them like any gamepad button. The weapon hand is the right hand; set
`vr_leftHanded 1` to swap the triggers, grips and sticks.

Menus open on a floating screen in front of you. Point your weapon-hand
controller at the screen: a dot shows where it points, and the trigger clicks
there like a mouse. The sticks also work in menus.

By default you aim with the controller in your weapon hand: its direction
becomes your view angles, the way a mouse's would. Set `vr_aimMode 0` to aim
with your head instead. With `vr_twoHanded 1`, holding your off hand in front
of your weapon hand and squeezing its grip aims from your rear hand through
your front hand.

| Setting | Default | What it does |
| --- | --- | --- |
| `vr_aimMode` | 1 | 1 aim with the weapon-hand controller, 0 aim with your head |
| `vr_aimLaser` | 1 | 0 no marker, 1 laser dot, 2 laser dot and a beam |
| `vr_twoHanded` | 1 | 1 the off-hand grip held in front aims with both hands |
| `vr_leftHanded` | 0 | 1 puts the weapon hand on the left |
| `vr_hapticStrength` | 1 | vibration strength from 0 (off) to 1 |

## Weapon position

While you aim with the controller, each gun appears full size in your weapon
hand, with its barrel along your controller's aim and the laser. A gun whose
model draws Tommy's hand is held by that hand's wrist; the others are held
under and behind their barrel. Shots leave from the gun's muzzle; a muzzle
pushed into a wall fires from your side of it. If a gun doesn't sit
naturally, nudge it relative to the controller:

| Setting | Default | Direction |
| --- | --- | --- |
| `vr_weaponOffsetX` | 0 | along the controller's aim, in game units |
| `vr_weaponOffsetY` | 0 | to the controller's left |
| `vr_weaponOffsetZ` | 0 | up |
| `vr_weaponPitch` | 0 | **Weapon Aim Pitch**: tilts hand-aimed weapons, shots, laser sight and menu pointer in degrees (-45 to 45); positive tilts down |
| `vr_weaponYaw` | 0 | **Weapon Aim Yaw**: turns hand-aimed weapons, shots, laser sight and menu pointer in degrees (-30 to 30); positive turns left |

Aiming with your head (`vr_aimMode 0`), the gun stays ahead of your eyes as on
the desktop.

## Comfort

- Turning is done in steps (snap turn) by default.
- While the stick moves you or turns you smoothly, the edges of your view
  darken around a clear centre (the comfort vignette); walking about your
  room never triggers it.
- Menus, loading screens, video cinematics and PREY's in-game cutscenes appear
  on the floating screen instead of moving your view.

With `vr_roomScale 1`, the steps you take in your room reach the game as
ordinary movement input, and leaning moves only your head, up to
`vr_headOffsetLimit` from your character.

| Setting | Default | What it does |
| --- | --- | --- |
| `vr_turnMode` | 0 | 0 snap turn, 1 smooth turn |
| `vr_snapTurnAngle` | 45 | degrees per snap turn |
| `vr_smoothTurnSpeed` | 120 | smooth turn speed, degrees per second |
| `vr_moveDirection` | 0 | 0 walk where you look, 1 walk where the off-hand controller points |
| `vr_stickDeadzone` | 0.2 | thumbstick deadzone |
| `vr_comfortVignette` | 0.5 | how strongly the comfort vignette narrows your view, from 0 (off) to 1 (a black edge around a 60 degree clear centre) |
| `vr_roomScale` | 1 | 1 your steps about the room move your character, 0 it stays put |
| `vr_headOffsetLimit` | 16 | how far you can lean from your character before the view stops (game units) |

Use `vr_recenter` to make your current position and direction the front. It
helps to bind it to a key, for example `bind F12 vr_recenter`. Your
headset's own recenter (for example holding the Oculus button) does the same,
at the moment the headset applies it, so the view doesn't jump.

### Seated or standing

`vr_playSpace` decides where your height is measured from:

- **Standing** (`2`) measures your height from the floor your headset knows.
  Recentering while you crouch, sit or lean only turns and moves the front: it
  never moves the floor. The engine learns your standing eye height the first
  time it recenters; to measure it again, stand up straight and enter
  `vr_calibrateHeight`, or set it in metres with `vr_standingHeight`.
- **Seated** (`1`) measures your height from where you recentered: wherever
  your head is then becomes standing height, which suits playing in a chair.
- **Automatic** (`0`), the default, stands when your headset knows where the
  floor is and sits when it doesn't.

If you choose Standing and your runtime knows no floor, the engine says so and
plays seated. `vr_status` shows the play space in use, your standing eye
height and the size of your play area.

| Setting | Default | What it does |
| --- | --- | --- |
| `vr_playSpace` | 0 | 0 automatic, 1 seated, 2 standing |
| `vr_standingHeight` | 0 | standing play: your eye height above the floor in metres; 0 learns it at the next recenter |

## Display

| Setting | Default | What it does |
| --- | --- | --- |
| `vr_renderScale` | 1.0 | multiplies the headset's recommended resolution (0.5-2.0; apply with `vr_restart`) |
| `vr_worldScale` | 39.37 | game units per metre; lower makes the world feel bigger |
| `vr_hudDistance` | 1.4 | HUD distance in metres |
| `vr_hudWidth` | 2.0 | **VR HUD Size**: width in metres of the floating VR HUD layer (0.8-3.0 in the settings, up to 4.0 in the console); a saved 1.2 is upgraded to 2.0 once |
| `vr_hudHeightOffset` | -0.1 | HUD height relative to your eyes, in metres, when you aim with the controller (head aiming centres the HUD so its crosshair lines up) |
| `vr_screenDistance` | 2.5 | menu and cinematic screen distance in metres |
| `vr_screenWidth` | 3.0 | menu and cinematic screen width in metres |
| `vr_mirror` | 1 | desktop window: 0 black, 1 left eye, 2 the floating screen |

The floating screen and the HUD take the shape of the game window, so menus
look the same as on your monitor.

Mirrors and other reflective surfaces show each eye its own reflection.
Screens in the world are drawn once per frame for both eyes, which saves CPU
time without changing what you see; `r_vrStereoGuiShare 0` draws them for
each eye separately.

Temporal anti-aliasing works in VR when you ask for it with `r_temporalAA 1`:
each eye keeps its own history, and a fast head turn starts the history again
instead of smearing. The automatic setting (`r_temporalAA 2`) leaves it off in
VR, because the headset already renders at its own resolution. Dynamic
resolution stays off in VR. MSAA (`r_multiSamples`) and SMAA work as well. See
[Temporal AA and dynamic resolution](temporal-presentation.md).

## Multiplayer

Your aim reaches the server the same way a mouse's does, so a VR player can
join an openPR06 server without anything extra on the server. The server can't
see your hand, so it fires your shots from your view, as on the desktop; only
your own game draws them leaving the gun in your hand.

## Separate VR settings profile

By default (`vr_separateConfig 1`), openPR06 keeps your VR graphics, renderer, headset audio device, comfort and controller settings separate from your desktop setup, so switching between monitor play and a headset does not clobber either configuration.

- **Shared base (`openPR06Config.cfg`)** keeps everything that belongs to both modes: language, player name and multiplayer preferences, subtitles, save and screenshot folders, `vr_*` options, keyboard and mouse bindings, and your flatscreen baseline.
- **VR overlay (`openPR06_vr.cfg`)** sits beside it and stores only VR-scoped settings: graphics and performance preset options, renderer backend and device (`r_renderApi`, `r_renderDevice`), headset audio output (`s_deviceName`, `s_openALHRTF`), comfort and HUD tweaks, and `JOY1` to `JOY32` controller bindings.
- **First-time VR safe defaults:** the first time VR starts with no VR overlay yet, openPR06 starts from your desktop baseline and turns off double vision, underwater distortion, cinematic shake, CRT, stereoscopic 3D, motion blur, ray tracing and HDR output inside VR, leaving your desktop config untouched. Command-line `+set` overrides still take precedence.
- **Optional `autoexec_vr.cfg`:** place one beside `openPR06Config.cfg` to run extra console commands whenever a VR session begins.
- **Profile tools:** manage the profile from **Options -> Game Options -> Virtual Reality** (**Separate VR Config Profile**, **Copy Desktop to VR**, **Reset VR Profile**) or with the `vr_profile` console command (`status`, `copy`, `reset`, or `simulate <0|1>` to test the VR profile on the desktop). Set `vr_separateConfig 0` to share a single config across both modes.

## Troubleshooting

Enter `vr_status` in the console to see the runtime, headset, session state,
resolution and refresh rate the engine is using. `vr_debug 1` logs session
events.

- **"no runtime is available"**: no OpenXR runtime is installed or active.
  Set one as active in its own settings, for example in SteamVR under
  Settings > OpenXR.
- **"supports neither OpenGL nor Vulkan"**: the active runtime can't render
  either. Switch to SteamVR or Meta Quest Link.
- **"does not support Vulkan"** or **"does not support OpenGL"**: switch
  `r_renderApi` to the other renderer and restart.
- **"cannot bind it ... native Wayland"**: your runtime can't use OpenGL on a
  Wayland desktop. Use `r_renderApi vulkan`, or start openPR06 with
  `OPENPR06_FORCE_X11=1`.
- **"the runtime did not create the Vulkan renderer's device"**: the runtime
  refused to make the Vulkan device for your headset, so VR stays off;
  `vr_restart` tries again.
- **The image looks washed out**: the runtime didn't offer an sRGB image
  format. Report your headset and runtime.
