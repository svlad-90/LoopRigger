#pragma once

namespace loop_rigger::control {

// Message thread only. Supply monotonic milliseconds for both edges.
class ClearLooperGesture {
public:
    bool update(int looper, bool pressed, double now) noexcept
    {
        expire(looper, now);
        if (!pressed) {
            led_ = led_ == first ? waiting : 0;
            return false;
        }
        if (led_ == waiting) {
            led_ = confirmed;
            return true;
        }
        if (led_ == 0) {
            bank_ = looper;
            deadline_ = now + 1000.0;
            led_ = first;
        }
        return false;
    }

    void expire(int looper, double now) noexcept
    {
        if (looper != bank_ || (led_ == waiting && now >= deadline_))
            led_ = 0;
        if (led_ == first && now >= deadline_)
            led_ = held;
    }

    // FL's idle palette entry is different from hardware blackout (CC value 0).
    enum { idle = 24, first = 25, waiting = 13, confirmed = 1 };
    int led() const noexcept { return led_ == held ? first : (led_ == 0 ? idle : led_); }

private:
    static constexpr int held = -1;
    int bank_ = -1;
    int led_ = 0;
    double deadline_ = 0;
};

} // namespace loop_rigger::control
