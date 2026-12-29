#include "loop_rigger/midi_io/MidiMessageCodec.h"

#include <algorithm>

namespace loop_rigger::midi_io {
namespace {

int clampMidiValue(int value) noexcept
{
    return std::max(0, std::min(127, value));
}

} // namespace

std::optional<control::MidiEvent> decodeMidiPacket(const MidiPacket& packet) noexcept
{
    const auto status = static_cast<int>(packet[0]);
    const auto kind = status & 0xf0;
    const auto channel = status & 0x0f;
    const auto number = clampMidiValue(packet[1]);
    const auto value = clampMidiValue(packet[2]);

    if (kind == 0xb0) {
        return control::MidiEvent{control::MidiMessageType::ControlChange, channel, number, value};
    }
    if (kind == 0x90) {
        return control::MidiEvent{control::MidiMessageType::Note, channel, number, value};
    }
    if (kind == 0x80) {
        return control::MidiEvent{control::MidiMessageType::Note, channel, number, 0};
    }
    return std::nullopt;
}

MidiPacket encodeMidiPacket(const control::MidiBinding& binding, int value) noexcept
{
    const auto kind = binding.type == control::MidiMessageType::Note ? 0x90 : 0xb0;
    return MidiPacket{
        static_cast<unsigned char>(kind | std::max(0, std::min(15, binding.channel))),
        static_cast<unsigned char>(clampMidiValue(binding.number)),
        static_cast<unsigned char>(clampMidiValue(value)),
    };
}

} // namespace loop_rigger::midi_io
