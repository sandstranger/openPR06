# Level Editor (Experimental)

> [!NOTE]
> The built-in experimental level editor is inherited from the openQ4 engine. It can inspect, edit, save, and build `.map` files under `basepr/`, though full PREY entity/portal editing parity has not yet been signed off. See [release status](release-status.md).

openPR06 includes an in-engine experimental level editor for inspecting and editing `.map` files. You can edit brushes, patches, and entities in 2D and 3D views, run `dmap`, and launch a play-test window directly from the workspace. It works on both OpenGL and Vulkan across Windows, Linux, and macOS.

The editor is experimental: it preserves unknown map syntax without stripping it, but it is not a full replacement for Prey's original Radiant editor.

## Opening the editor

Run `editorExperimental` in the console, or launch straight into the editor in windowed mode:

```text
openPR06-client_x64 +set r_fullscreen 0 +editorExperimental
```

The editor UI ships in `basepr/pak0.pk4`, so run from a complete staged/installed openPR06 folder. Use **Return to menu** to return to the PREY main menu.

## Quick workflow

1. Enter a map path in **Map** relative to `maps/` (for example `game/roadhouse`, `.map` optional) and click **Open**, or click **New** for an empty map.
2. Edit brushes, patches, and entities in the 2D/3D viewports.
3. Enter a target path in **Map** and click **Save** — saves always write to `fs_savepath/basepr/maps/`, never modifying your retail PREY archives.
4. Click **Build** to compile the saved map via `dmap`, then **Play** to launch an isolated test window.

## Workspace overview

- **File toolbar:** **New**, **Open**, **Save**, **Save copy**, **Undo**, **Redo**, **Build**, **Play**, **Stop**, **Close map**, and **Return to menu**.
- **View toolbar:** **3D**, **Top**, **Front**, **Side**, **Quad**, **Grid -** / **Grid +** (`0.125` to `1024` units), **Validate**, **Frame**, and **Panels**.
- **Edit toolbar:** **Lock** (texture lock), **Brush**, **Patch**, **Duplicate**, **Delete**, **Group**, **Ungroup**, **Turn left**, **Turn right**, and **Snap**.

### Viewport controls

| Action | 3D view | Top, Front, Side |
| --- | --- | --- |
| Click | Select (`Shift` toggles) | Select (`Shift` toggles) |
| Drag | — | Move selection in grid steps |
| `Ctrl` + drag | — | Draw a new brush one grid step deep |
| Right drag | Orbit (`Shift` pans) | Pan |
| Mouse wheel | Zoom | Zoom toward cursor |
| Arrow keys | — | Nudge by one grid step |
| `F` | Frame selection | Frame selection |
| `Delete` | Delete selection | Delete selection |

### Docked panels

- **Browser:** Lists map **Entities**, **Maps**, entity **Classes**, **Materials**, **Models**, and **Sounds** indexed asynchronously in the background.
- **Inspector:** Shows typed properties and descriptions from entity definitions, validates values on **Apply**, and supports **Rename** with automatic reference updates (`target`, `bind`, etc.).
- **Tools:** Creates point entities, applies materials, manages `editor_layer` visibility/locking, and saves/inserts prefabs under `fs_savepath/basepr/prefabs/`.
- **Problems:** Shows validation and compiler diagnostics linked to the offending entity or brush.

## Saving, backups, and recovery

- Maps save under `fs_savepath/basepr/maps/`, keeping the previous revision as `.map.bak`.
- Viewport layout and camera state save per map under `fs_savepath/basepr/editor_experimental/views/`.
- Unsaved edits write automatic recovery snapshots to `fs_savepath/basepr/editor_experimental/recovery/` every 2 minutes and on exit (`mapEdit recover <map>`).
- **Build** runs `dmap` in a separate dedicated-server process and replaces `.proc`, `.cm`, and `.aas*` outputs atomically only on success.
- **Play** opens an isolated client window (`devmap` for single-player maps, `spawnServer` for `mp/` maps) leaving your editor state untouched.

## Settings and console commands

| Setting | Default | What it does |
| --- | --- | --- |
| `editorExperimental_autoSaveSeconds` | `120` | Interval in seconds between recovery snapshots (`0` disables) |
| `editorExperimental_externalCheckSeconds` | `3` | Interval in seconds to detect external file edits (`0` disables) |
| `editorExperimental_buildTimeout` | `3600` | Maximum seconds before aborting a `dmap` build |
| `editorExperimental_playArgs` | `""` | Extra command-line flags passed to the **Play** window |
| `editorExperimental_layout` | `""` | Saved panel layout string (**Panels** resets it) |

`mapEdit` is an alias for `editorExperimental` (`editorExperimental help` lists all scripted subcommands, including `open`, `entities`, `select`, `move`, `rotate`, `brush`, `group`, `layer`, `rename`, `validate`, `save`, `build`, `buildstatus`, and `play`).
