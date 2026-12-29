#include "loop_rigger/midi_io/MidiFeedbackDiff.h"
#include "loop_rigger/midi_io/MidiMessageCodec.h"

#include <iostream>
#include <string>

namespace {

int failures = 0;

void expect(bool condition, const std::string& message)
{
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << message << '\n';
    }
}

} // namespace

int main()
{
    using namespace loop_rigger;

    const auto controlChange = midi_io::decodeMidiPacket({0xb2, 74, 99});
    expect(controlChange.has_value(), "control change should decode");
    expect(controlChange->type == control::MidiMessageType::ControlChange, "control change type should be preserved");
    expect(controlChange->channel == 2 && controlChange->number == 74 && controlChange->value == 99, "control change fields should decode");

    const auto noteOff = midi_io::decodeMidiPacket({0x83, 48, 64});
    expect(noteOff.has_value(), "note off should decode");
    expect(noteOff->type == control::MidiMessageType::Note && noteOff->channel == 3, "note channel should decode");
    expect(noteOff->number == 48 && noteOff->value == 0, "note off should normalize to zero velocity");

    expect(!midi_io::decodeMidiPacket({0xe0, 0, 0}).has_value(), "unsupported MIDI messages should be ignored");

    const auto encoded = midi_io::encodeMidiPacket({control::MidiMessageType::ControlChange, 1, 8}, 200);
    expect(encoded[0] == 0xb1 && encoded[1] == 8 && encoded[2] == 127, "feedback should encode and clamp CC values");

    midi_io::MidiFeedbackDiff feedbackDiff;
    const control::MidiBinding sharedAddress{control::MidiMessageType::ControlChange, 0, 33};
    const auto conflicting = feedbackDiff.changes({{sharedAddress, 24}, {sharedAddress, 1}});
    expect(conflicting.size() == 1, "one MIDI address should produce at most one feedback message per cycle");
    expect(conflicting.size() == 1 && conflicting[0].value == 1, "the final desired value should own a duplicated MIDI address");
    if (!conflicting.empty()) {
        feedbackDiff.markSent(conflicting[0]);
    }
    expect(feedbackDiff.changes({{sharedAddress, 24}, {sharedAddress, 1}}).empty(), "stable feedback should not be resent");

    const auto changed = feedbackDiff.changes({{sharedAddress, 37}});
    expect(changed.size() == 1 && changed[0].value == 37, "changed feedback should be emitted once");
    expect(feedbackDiff.changes({{sharedAddress, 37}}).size() == 1, "unsent feedback should remain pending");
    feedbackDiff.markSent(changed[0]);
    expect(feedbackDiff.changes({{sharedAddress, 37}}).empty(), "sent feedback should become stable");

    return failures == 0 ? 0 : 1;
}
