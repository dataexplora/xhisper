# xhisper for Windows

Native dictation-at-cursor for Windows. Press a global hotkey to start recording,
press it again to stop — your speech is transcribed (ElevenLabs Scribe) and typed
at the cursor in whatever app has focus.

A single resident `xhisper.exe` (~200 KB, no runtime dependencies, MSVC `/MT`
static build) provides:

- **Push-to-talk key** (default **Right Ctrl**): hold to record, release to
  stop+transcribe; quick-tap then tap again for continuous/latched mode. The key
  is captured globally (a low-level keyboard hook) so it never leaks to apps.
- **Tray icon** whose color reflects state (idle / recording / transcribing) with a
  right-click menu.
- **WhisperFlow-style floating pill** (bottom-center, matching the macOS app):
  minimal when idle, a live **waveform** + **stop button** while recording, and a
  **spinner** while transcribing. Always-on-top, never steals focus. Recovery
  actions (**Retry last recording / Copy last transcription / Open last audio**)
  live in the tray menu.
- **WASAPI** microphone capture → 16 kHz mono, sent to **ElevenLabs Scribe** over
  WinHTTP. Long recordings are split into parallel chunk requests.
- **SendInput Unicode** typing (no clipboard needed; all languages), with an
  optional clipboard-paste mode.
- **Hot-reloadable** config + API keys — edit and save, no restart.
- **Autostart** with Windows (per-user, no admin) and an optional **firewall**
  allow rule, both from the tray menu.
- Single-instance; secrets kept in your user profile.

## Build

Requires Visual Studio 2022 with the C++ desktop workload (MSVC). From this folder:

```bat
build.bat
```

This produces `xhisper.exe` in place. (The script auto-locates `vcvars64.bat`.)

## Setup

1. Run `xhisper.exe` once. On first run it creates:
   - `%APPDATA%\xhisper\xhisperrc` — settings
   - `%APPDATA%\xhisper\env` — API keys
2. Get an ElevenLabs API key (elevenlabs.io → Profile → API Keys) and put it in
   `%APPDATA%\xhisper\env`:
   ```
   ELEVENLABS_API_KEY=sk_your_key_here
   ELEVENLABS_API_KEY_2=sk_optional_backup_key
   ```
   Save — it's picked up immediately (or use tray → *Reload config*).
3. Optional, from the tray menu:
   - **Start with Windows** — per-user autostart.
   - **Whitelist in firewall…** — adds an outbound allow rule (prompts for admin;
     outbound HTTPS is allowed by default regardless).

## Usage

The **Right Ctrl** key drives dictation (same behavior as the Linux/macOS
right-ctrl daemon):

- **Hold** Right Ctrl and speak; **release** to stop and type the text at your
  cursor (push-to-talk).
- **Quick-tap** to start; it records and auto-stops shortly after (the double-tap
  window). Tap again within `double-tap-ms` to enter **continuous/latched mode**
  (keeps recording hands-free) — **tap once more to stop**.
- Or double-click the tray icon, or bind an external key / macro to
  `xhisper.exe --toggle` (simple start/stop).

Change the key with `ptt-key` (`rightctrl`, `leftctrl`, `rightalt`, …) and the
tap window with `double-tap-ms`.
- Tray menu: toggle dictation, floating bar, autostart, firewall, reload config,
  open config folder, quit.

### Command line

| Command | Effect |
|---|---|
| `xhisper.exe` | Start the resident app (or focus the existing instance). |
| `xhisper.exe --toggle` | Start/stop dictation on the running instance. |
| `xhisper.exe --quit` | Quit the running instance. |

## Configuration

See `xhisperrc.default` for all keys. Notable ones:

| Key | Meaning |
|---|---|
| `transcribe-backend` | `elevenlabs` (default) or `groq`. |
| `elevenlabs-language-code` | ISO-639-3 (e.g. `eng`, `ell`); empty = auto-detect. |
| `elevenlabs-chunk-threshold` | Seconds; recordings longer than this are chunked in parallel (0 = off). |
| `silence-threshold` | Peak dBFS below which a take is treated as silence. |
| `recording-target` | Substring of a capture device name to prefer; empty = default. |
| `ptt-key` | Push-to-talk key: `rightctrl` (default), `leftctrl`, `rightalt`, `leftalt`, `rightshift`, `leftshift`. |
| `double-tap-ms` | Tap window for double-tap / continuous latch (default 500). |
| `typing-mode` | `paste` (clipboard Ctrl+V, default, reliable for any language) or `unicode` (per-character SendInput; for terminals that need it). |
| `show-bar` | `1`/`0` for the floating bar. |

### API key failover

Set both `ELEVENLABS_API_KEY` and `ELEVENLABS_API_KEY_2` to enable failover. xhisper
uses one key at a time (the "active" key). If the active key's request fails
(network error or non-2xx response, e.g. an invalid-key or quota error), it
immediately retries the transcription with the other key — and that other key
becomes the active key from then on, until *it* fails, at which point it switches
back. The active key is persisted in `%APPDATA%\xhisper\keystate`, so the choice
survives restarts. A silent take (no speech) is not a failure and never switches
keys. Switches are recorded in the log.

Runtime files (log, last transcription, temp wav) live in `%TEMP%\xhisper\`.
`%TEMP%\xhisper\xhisper.log` is the place to look when something misbehaves.

## Notes / limits

- Built and tested with MSVC 14.4x (VS 2022). x64.
- Groq backend reuses the same multipart path (`whisper-large-v3-turbo`) if you set
  `GROQ_API_KEY` and `transcribe-backend : groq`.
- The floating bar is click-through by design; its position follows the primary
  monitor's work area and updates on display changes.
