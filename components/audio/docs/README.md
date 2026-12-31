# Audio Component

The `audio` component owns SDK-independent audio processing, loop tape storage,
and host graph execution.

Current scope:

- deterministic offline block-processing smoke support;
- block peak/RMS measurement helpers;
- fixed-length loop tapes, record/play transitions, and destructive recording
  by default. Overdub on a playing tape adds input at the current phase
  without resizing it. The write mode stays fixed throughout each take;
- allocation-free input capture with bounded history through
  `RollingInputBuffer`, prepared before audio starts;
- ordered message-to-audio state transfer through the bounded lock-free
  `RealtimeStateQueue` and compact `RealtimeAudioState` value type;
- rate-limited audio-to-UI tape phase and recording coverage through
  `RealtimeTelemetryQueue`, without exposing sample storage;
- host graph specifications, runtime routing, and feedback compensation;
- no dependency on JUCE, plugin hosting, Python, or GUI code.

`LoopTapeEngine::prepareRecording()` allocates and clears candidate storage on
the control thread before a recording command is published. `synchronize()`
atomically promotes that storage at an audio block boundary. Neither
`synchronize()` nor `processTrackSample()` allocates, frees, or locks. If
preparation is not ready, the track passes live input for monitoring without
overwriting its old tape. `reclaimUnusedStorage()` releases retired candidate
buffers from the control thread after the audio thread has completed the swap.

The product keeps eight seconds of stereo input history. When a recording
transition reaches the audio thread, `LoopTapeEngine` copies at most the
previous audio block into the corresponding shared-transport tape positions.
This compensates command-delivery latency without moving the start to another
beat, changing tape length, or wrapping pre-roll before transport sample zero.
Longer musical look-back and onset-aware quantization remain separate policy.

The realtime queue is single-producer/single-consumer. The producer reserves a
slot before mutating core state and publishes the resulting audio snapshot
afterward. The audio thread consumes every snapshot in order at block start, so
short-lived transitions such as Clear followed by Record are not collapsed.

Telemetry is produced at approximately 30 Hz and consumed by the message
thread. `TrackTapeTelemetry::phase()` follows shared transport modulo physical
tape length; `recordedFraction()` reports actual written sample coverage. These
values drive only targeted Record-button repaints.

JUCE/VST adapters should convert their native buffers at the boundary and keep
plugin-specific logic outside this component.
## Tape resampling

Arm Resample L after Select T, or Resample all for every playing bank.
With no selection L takes the current bank. Record chooses the first free tape;
Record T chooses an explicit empty tape. Repeat Record or use Stop Rec to finish.
Use the next recording length and shared tape phase; writing continues across wraps.

The local tap prints track level, balance and polarity before the bank strip.
All uses the monitored tape sum before host inserts and master, without live
inputs, pads or the destination. Dynamic ducking on the destination still applies.
Unlike the historical FL scripts (looper_mux before b86f826), other banks
are faded to zero instead of deleted. Restore their faders to recover playback.
Local sources and sources in the destination bank retain tapes at zero gain.
