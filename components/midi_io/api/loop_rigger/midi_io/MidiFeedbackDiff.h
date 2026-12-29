#pragma once

#include "loop_rigger/control/ControlMapping.h"

#include <memory>
#include <vector>

namespace loop_rigger::midi_io {

struct MidiFeedbackValue {
    control::MidiBinding binding;
    int value = 0;
};

class MidiFeedbackDiff {
public:
    MidiFeedbackDiff();
    ~MidiFeedbackDiff();
    MidiFeedbackDiff(MidiFeedbackDiff&&) noexcept;
    MidiFeedbackDiff& operator=(MidiFeedbackDiff&&) noexcept;

    MidiFeedbackDiff(const MidiFeedbackDiff&) = delete;
    MidiFeedbackDiff& operator=(const MidiFeedbackDiff&) = delete;

    std::vector<MidiFeedbackValue> changes(const std::vector<MidiFeedbackValue>& desired) const;
    void markSent(const MidiFeedbackValue& feedback);
    void reset();

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace loop_rigger::midi_io
