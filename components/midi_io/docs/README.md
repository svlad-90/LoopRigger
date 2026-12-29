# MIDI I/O

`midi_io` owns the operating-system MIDI device boundary. Its public API uses
the controller component's MIDI events and bindings without exposing JUCE.

The JUCE input callback only decodes messages and writes them to a fixed SPSC
queue. The product message thread drains that queue, maps events to host
commands, and sends LED feedback. A callback may wake the product's asynchronous
message-thread updater after an event is queued; it must not execute musical
state changes on the MIDI callback thread. Device discovery, opening, closing, and
output are message-thread operations. Queue overflow drops input events and is
reported through `droppedInputEvents()`; it never blocks the MIDI callback.
`inputDiagnostics()` distinguishes operating-system callback traffic from
messages accepted by the Note/CC decoder and exposes the latest packet as a
packed size/status/data diagnostic value. Its counters are atomic and do not
add allocation or locking to the MIDI callback.

`MidiFeedbackDiff` collapses a feedback snapshot to one value per MIDI address
and reports only values that were not successfully sent before. This prevents
stable controller state from producing periodic traffic and keeps a malformed
profile with duplicate addresses from alternating values every UI timer tick.
