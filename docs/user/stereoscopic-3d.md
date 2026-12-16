# Stereoscopic 3D

> [!NOTE]
> Stereoscopic 3D rendering is wired through the engine and PREY's `StereoView` player-view path for desktop OpenGL and Vulkan. Full PREY campaign sign-off is still in progress; see [release status](release-status.md).

openPR06 can render PREY in 3D without a VR headset: on a 3D television or monitor, through video glasses with a side-by-side 3D mode, on a passive polarised display, or with red/cyan anaglyph glasses. Each eye renders the world from its own viewpoint so rooms, portals, and enemies carry real depth while the HUD, menus, and console stay at screen depth so they remain readable.

For an OpenXR headset, see [Virtual Reality](vr.md) instead.

## Turning it on

Open **Options > Video > Effects** (or **Options > Game Options > Virtual Reality**) and choose a **Stereoscopic 3D** layout. Changes apply immediately without restarting:

| Layout | Use it with | What it does |
| --- | --- | --- |
| **Side by Side** | 3D TVs, 3D monitors, autostereoscopic laptops | Squeezes left and right eyes into each half of the screen (left eye on the left). Switch the display to side-by-side 3D mode. |
| **Side by Side (Full)** | Video glasses with a full side-by-side mode (e.g. 3840x1080), double-width displays | Draws each eye at full resolution in half of a double-width window. |
| **Top and Bottom** | 3D TVs and projectors | Squeezes left and right eyes vertically (left eye on top). |
| **Anaglyph (Red/Cyan)** | Red/cyan glasses (red over left eye) | Blends both eyes into one frame with muted colour channels to minimise ghosting. |
| **Interlaced** | Passive (polarised) 3D displays | Alternates scanlines per eye starting with the left eye on row 0. Use fullscreen so scanlines align with the panel. |

## Tuning comfort

- **Stereo Depth** (`r_stereoSeparation`) sets the distance between eyes (`2.5` is natural human scale). Lower it if your eyes feel strained or weapons look doubled; raise it for stronger depth (`0` renders flat).
- **Stereo Convergence** (`r_stereoConvergence`) sets how far ahead the scene meets the screen plane. Objects closer than that pop out of the screen; objects farther back recede into it.
- **Swap Eyes** (`r_stereoSwapEyes`) flips left and right eyes if depth looks inverted, if your display starts with the right eye, or for cross-eyed side-by-side viewing.

## What to expect

- Drawing both eyes reduces frame rate, especially in **Side by Side (Full)** and **Anaglyph**. Lower the performance preset if needed.
- Motion blur, dynamic resolution, and certain screen-space effects turn off while stereo is active; temporal anti-aliasing maintains per-eye history.
- The crosshair sits at screen depth and may look doubled when focusing on very near or very far geometry — look at the target rather than the crosshair.
- Window-sized screenshots capture the active 3D layout; tiled oversized screenshots capture flat.
- Supported on desktop OpenGL and Vulkan. macOS OpenGL, Android (GLES), and Vulkan HDR output fall back to a flat picture and log the reason in the console.

## Console settings

| Setting | Default | Meaning |
| --- | --- | --- |
| `r_stereo3D` | `0` | `0` off, `1` side by side, `2` side by side (full), `3` top and bottom, `4` anaglyph, `5` interlaced |
| `r_stereoSeparation` | `2.5` | Inter-eye distance in game units (`0` to `32`; menu covers `0` to `8`) |
| `r_stereoConvergence` | `128` | Convergence distance to screen plane in game units (`8` to `4096`; menu covers `32` to `512`) |
| `r_stereoSwapEyes` | `0` | `1` swaps left and right eyes |

All four settings are archived in your config. When a VR headset is presenting, OpenXR takes precedence until VR stops.
