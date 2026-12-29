#pragma once

#include "loop_rigger/control/ControlMapping.h"

#include <array>
#include <optional>

namespace loop_rigger::midi_io {

using MidiPacket = std::array<unsigned char, 3>;

std::optional<control::MidiEvent> decodeMidiPacket(const MidiPacket& packet) noexcept;
MidiPacket encodeMidiPacket(const control::MidiBinding& binding, int value) noexcept;

} // namespace loop_rigger::midi_io
