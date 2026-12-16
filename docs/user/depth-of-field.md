# Depth of Field for Screenshots and Video

> [!NOTE]
> Inherited from the openQ4 engine. Gameplay depth of field and the capture lens run on OpenGL and Vulkan; full PREY campaign validation is still in progress. See [release status](release-status.md).

openPR06 includes a camera-style depth of field effect for screenshots and video captures: the subject stays sharp while the foreground and background melt into soft, round or bladed bokeh. Its capture console variables (`r_dof*`) are cheats — they work in single-player and in multiplayer only on a server with cheats enabled; joining a non-cheat server resets them.

The weapon wheel and in-world interactive screens also use gameplay depth of field without cheats: toggle **Depth of Field** in **Options > Video > Effects** (`r_depthOfField`, enabled from the Enhanced preset up). With it off, the weapon wheel keeps its lighter fallback blur.

## Quick start

Open the console and type:

```text
r_dof 1
```

The camera focuses on whatever lies under the centre of the screen and eases toward it as you look around. To bring out bokeh highlights, narrow the field of view and open the lens:

```text
fov 40
r_dofFStop 1.4
```

Take a screenshot with `screenshot`, or record video with `recordVideo` (see [Record Video](video-capture.md)). Set `r_dof 0` to turn it off.

## How the lens behaves

The effect models a thin-lens camera on a full-frame (36 mm) sensor. Unless you specify a focal length, it derives the lens from your current field of view:

- A **narrower field of view** (longer lens) yields a shallower depth of field. At the default 90-degree view the lens is wide (~18 mm); at `fov 40` it is roughly 50 mm, and at `fov 20` roughly 100 mm.
- A **smaller f-number** opens the aperture and increases blur. Halving `r_dofFStop` doubles the blur radius.
- A **closer focus distance** blurs the background more strongly.

One world unit counts as one inch.

## Settings

| Variable | Default | What it does |
| --- | --- | --- |
| `r_dof` | `0` | Enables the capture depth-of-field camera |
| `r_dofFocusDistance` | `0` | Focus distance in world units; `0` autofocuses on the depth under the focus point |
| `r_dofFocusX`, `r_dofFocusY` | `0.5`, `0.5` | Autofocus point from the left and top edges (`0` to `1`) |
| `r_dofFocusSpeed` | `4` | How fast autofocus pulls to a new distance (`0` snaps immediately) |
| `r_dofFStop` | `2.8` | Aperture as an f-number |
| `r_dofFocalLength` | `0` | Focal length in millimetres (`0` follows the field of view) |
| `r_dofFocusRange` | `0` | Depth kept sharp on each side of the focus plane, in world units |
| `r_dofBlurScale` | `1` | Multiplies the lens blur beyond physical limits |
| `r_dofNearBlur`, `r_dofFarBlur` | `1`, `1` | Scale blur in front of and behind the focus plane independently |
| `r_dofMaxBlur` | `32` | Maximum blur radius, scaled relative to a 1080p frame |
| `r_dofQuality` | `2` | `0`/`1`/`2` take 32/64/128 half-res samples; `3` takes 192 full-res samples |
| `r_dofBlades` | `0` | Aperture blades: `0` for circular bokeh, `3` to `12` for polygonal bokeh |
| `r_dofBladeRotation` | `0` | Rotates the aperture polygon in degrees |
| `r_dofBladeRoundness` | `0.25` | Curves the blades from straight (`0`) to round (`1`) |
| `r_dofHighlights` | `1` | Boosts bright points blooming into bokeh discs |
| `r_dofHighlightThreshold` | `0.7` | Brightness threshold above which highlights bloom |
| `r_dofDebug` | `0` | Visualizes focus zones (orange near, green in focus, blue far, white autofocus ring) |

## Recipes

A portrait shot with focus locked on a subject:

```text
r_dof 1
fov 30
r_dofFocusDistance 160
r_dofFStop 2
r_dofQuality 3
```

Freeze the action with `g_stopTime 1`, reposition freely with `noclip` and `notarget`, and hide your weapon with `ui_showGun 0` if desired.

Six-bladed cinematic bokeh:

```text
r_dofBlades 6
r_dofBladeRotation 15
r_dofBladeRoundness 0.1
r_dofHighlights 2
```

Rack focus during video capture: set `r_dofFocusSpeed 1.5` and move `r_dofFocusX` / `r_dofFocusY` or step `r_dofFocusDistance` while recording. Use `r_dofDebug 1` to check the focus plane before shooting.

## Notes

- Runs on the desktop OpenGL and Vulkan renderers. The OpenGL ES renderer (Android) and VR headsets do not run depth of field.
- Depth of field sits ahead of motion blur and bloom, so blurred highlights still bloom naturally while the HUD, menus, and console stay crisp.
- `r_skipPostProcess 1` disables depth of field alongside other post-processing stages.
- `r_dofQuality 3` with a large blur radius is expensive; reserve it for screenshots and offline captures.
