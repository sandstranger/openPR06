# Record Video

> [!NOTE]
> Built-in video capture is inherited from the openQ4 engine and exposed in openPR06's retained Options menu. See [release status](release-status.md).

openPR06 can record gameplay, HUD, menus, and console output with full game audio directly to video. By default it outputs MP4 (H.264 video, AAC audio) at your window's resolution and 60 frames per second.

## Start and stop

Bind **Record Video** in **Options > Controls > Miscellaneous** (or bind `toggleVideo` in the console) to start and stop recording with a single key:

```text
bind F10 toggleVideo
```

Or control recording directly from the console:

```text
recordVideo
stopVideo
```

`recordVideo myclip` sets the base filename; without a name openPR06 names the file after the active map and timestamp, such as `roadhouse_20261214-184016.mp4`.

When recording finishes, the console prints the saved path and an on-screen capture notice appears (with an **Open Folder** action in retained menus). By default, videos are written to your system Videos folder under `openPR06` (`Videos\openPR06` on Windows, `~/Videos/openPR06` on Linux, `~/Movies/openPR06` on macOS), or `user/videos` in portable mode. Set `fs_videoPath` to `savepath` to write under `basepr/videos` inside your save folder (`%LOCALAPPDATA%\openPR06` on Windows, `~/.local/share/openpr06` on Linux, `~/Library/Application Support/openPR06` on macOS), or choose any custom folder in **Options > Game Options > Files & Storage**. Run `openVideosFolder` in the console to open the active destination.

Audio playback continues normally while recording; starting or stopping briefly switches the audio capture path.

## Frame timing

In single-player and render-demo playback, openPR06 records frame-exact ticks whenever the target frame rate divides 60 (60, 30, 20, etc.): if encoding cannot keep up in real time, the simulation slows down rather than dropping frames. In online multiplayer, or at frame rates that do not divide 60 (such as 24 or 120), capture follows wall-clock time. `com_videoTiming` selects `auto` (default), `fixed`, or `realtime`.

## Formats

| `com_videoFormat` | Video | Sound | Requirements |
| --- | --- | --- | --- |
| `mp4` (default) | H.264, or HEVC / AV1 via `com_videoCodec` | AAC | Built-in Media Foundation on Windows; FFmpeg on Linux/macOS |
| `mkv` | H.264, HEVC, AV1, VP9, or ProRes | AAC | FFmpeg |
| `webm` | VP9 or AV1 | Opus | FFmpeg |
| `mov` | H.264, HEVC, or ProRes 422 HQ (`com_videoCodec prores`) | AAC | FFmpeg |
| `avi` | Motion JPEG | Uncompressed PCM | Built-in (no external tools) |
| `gif` | Animated GIF (max 30 fps, 480p height) | None | FFmpeg |

On Windows, MP4 uses Microsoft Media Foundation. Windows N editions need the Media Feature Pack. For formats that need **FFmpeg**, put `ffmpeg` beside the game or in a directory on your system's `PATH`. You can also choose a copy at launch with `+set com_videoFFmpeg "C:\Tools\ffmpeg\bin\ffmpeg.exe"` or `+set com_videoFFmpeg /usr/bin/ffmpeg`. Use an absolute local path. The game ignores this setting in configuration files.

Run `videoEncoders` in the console to check which encoders the game found. If FFmpeg is missing, formats that need it fall back to Motion JPEG AVI.

## Settings

Common controls live in **Options > Game Options > System** under **Video Capture**:

| Menu row | Setting | Choices |
| --- | --- | --- |
| Video Format | `com_videoFormat` | MP4, MKV, WebM, MOV, AVI, GIF |
| Video Quality | `com_videoQuality` | `1` to `100` |
| Video Frame Rate | `com_videoFPS` | 24, 30, 60, 120 |
| Video Resolution | `com_videoHeight` | Window Size, 480p, 720p, 1080p, 1440p, 2160p |
| Record Sound | `com_videoAudio` | On / Off (GIF has no sound) |
| Video Timing | `com_videoTiming` | Automatic, Frame-Exact, Real Time |

Additional console variables:

| Setting | Default | What it does |
| --- | --- | --- |
| `com_videoCodec` | `auto` | `h264`, `hevc`, `av1`, `vp9`, `prores`, or `mjpeg` |
| `com_videoBitrate` | `0` | Fixed bitrate in kbit/s (overrides `com_videoQuality`) |
| `com_videoAudioBitrate` | `192` | Audio bitrate in kbit/s |
| `com_videoHardware` | `1` | Allow GPU hardware encoders (NVENC, AMF, Quick Sync, VideoToolbox) |
| `com_videoEncoder` | `auto` | Force `mediafoundation`, `ffmpeg`, or `builtin` |
| `com_videoPreset` | `auto` | Software H.264/HEVC preset (e.g. `veryfast`, `slow`) |
| `com_videoFFmpeg` | empty | Launch only. Absolute local path to `ffmpeg` or its directory |
| `fs_videoPath` | `system` | Output root: `system`, `savepath`, or an absolute path |
| `com_videoFolder` | `videos` | Legacy subfolder name when saving under `savepath` |

## Demos and notes

- Classic `aviGame` and `aviDemo <name>` share the same encoder settings and step at `com_aviDemoTics` game tics per video frame (30 fps at default `2`, 60 fps at `1`).
- Multi-view demos are not available on PREY's v7 game API (see [Multi-View Demos](multiview-demos.md)).
- Works with both OpenGL and Vulkan (except OpenGL with `r_frontBuffer 1`, which cannot read frames back).
- Resizing the window while recording scales subsequent frames to the starting capture size; recording continues across level transitions while skipping loading screens.
