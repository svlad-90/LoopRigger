# Control Component

`control` owns controller widgets, MIDI/widget events, controller profiles,
and mapping those events into `core` commands.

`MidiMapper::hasMidiBinding()` reports whether a physical MIDI address belongs
to the profile independently of command triggering. For example, the zero-value
release of a momentary button is bound even when `mapMidi()` intentionally
suppresses it and returns no command.
