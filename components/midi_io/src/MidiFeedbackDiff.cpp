#include "loop_rigger/midi_io/MidiFeedbackDiff.h"

#include <algorithm>
#include <unordered_map>
#include <utility>

namespace loop_rigger::midi_io {
namespace {

int feedbackKey(const control::MidiBinding& binding) noexcept
{
    const auto type = binding.type == control::MidiMessageType::Note ? 1 : 0;
    return type * 32768 + binding.channel * 256 + binding.number;
}

} // namespace

class MidiFeedbackDiff::Impl {
public:
    std::unordered_map<int, int> sentValues;
};

MidiFeedbackDiff::MidiFeedbackDiff()
    : impl_(std::make_unique<Impl>())
{
}

MidiFeedbackDiff::~MidiFeedbackDiff() = default;
MidiFeedbackDiff::MidiFeedbackDiff(MidiFeedbackDiff&&) noexcept = default;
MidiFeedbackDiff& MidiFeedbackDiff::operator=(MidiFeedbackDiff&&) noexcept = default;

std::vector<MidiFeedbackValue> MidiFeedbackDiff::changes(const std::vector<MidiFeedbackValue>& desired) const
{
    std::vector<MidiFeedbackValue> unique;
    unique.reserve(desired.size());
    std::unordered_map<int, std::size_t> indices;
    indices.reserve(desired.size());

    for (const auto& feedback : desired) {
        const auto key = feedbackKey(feedback.binding);
        const auto [iterator, inserted] = indices.emplace(key, unique.size());
        if (inserted) {
            unique.push_back(feedback);
        } else {
            unique[iterator->second] = feedback;
        }
    }

    unique.erase(
        std::remove_if(unique.begin(), unique.end(), [this](const auto& feedback) {
            const auto sent = impl_->sentValues.find(feedbackKey(feedback.binding));
            return sent != impl_->sentValues.end() && sent->second == feedback.value;
        }),
        unique.end());
    return unique;
}

void MidiFeedbackDiff::markSent(const MidiFeedbackValue& feedback)
{
    impl_->sentValues[feedbackKey(feedback.binding)] = feedback.value;
}

void MidiFeedbackDiff::reset()
{
    impl_->sentValues.clear();
}

} // namespace loop_rigger::midi_io
