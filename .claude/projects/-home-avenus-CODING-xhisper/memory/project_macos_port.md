---
name: macOS port decision and approach
description: Decision to port xhisper to macOS as native Swift app, development will happen on Mac
type: project
---

Port xhisper dictation tool from Linux (Arch/Wayland) to macOS as a native Swift application.

**Why:** User wants a native binary dictation tool for macOS, inspired by WhisperFlow's UX (floating bar with waveform, push-to-talk with Command key, loading states).

**Decision (2025-04-25):** Full native Swift app. Development will happen on the Mac directly, not cross-compiled from Linux. Working on git branch `macOS`.

**Key requirements:**
- Single .app bundle, menu bar app (no dock icon)
- Floating minimal bar (bottom center) with waveform, stop button, loading state
- Global hotkey (Command or similar) for push-to-talk
- Audio recording via AVFoundation
- Keyboard simulation via CGEvent API
- Transcription via ElevenLabs Scribe / Groq API (same as Linux version)
- No Electron, no wrapping, no Python dependencies at runtime

**How to apply:** All macOS work happens on the `macOS` branch. Do not modify Linux-specific code on `main`.
