#pragma once
#include <cstdint>
#include "libs/cmsis/Core/Include/cmsis_gcc.h"

// ============================================================================
// Scheduler - periodic callbacks in two execution contexts.
//
// Register from setup() (or anywhere):
//
//     auto led    = chip.scheduler.every(500, [](){ chip.PA10.toggle(); });
//     auto status = chip.scheduler.every(500, print_status);
//     auto cfg    = chip.scheduler.every(200, fn, user_data);
//
//     auto ctrl   = chip.scheduler.every(1, control, Scheduler::RUN_AS_ISR);
//
// Overloads (mode defaults to LOOP):
//   every(ms, fn)              fn is callable with ()  (no-capture lambda or
//                              void(*)() function pointer)
//   every(ms, fn, user)        fn is callable with (void*) - the user pointer
//                              carries captures/arguments
//   every(ms, fn, mode)        explicit RunMode
//   every(ms, fn, user, mode)
//
// RunMode::LOOP (default) - cooperative scheduler:
//   chip.scheduler.tick() fires whatever is due; call it once per loop()
//   iteration. Callbacks run in loop context: I2C/ADC/USB/printf are all
//   safe and may take as long as they need. All LOOP callbacks due in the
//   same pass fire at once, in slot order. Nothing fires while the loop is
//   blocked in delay().
//
// RunMode::RUN_AS_ISR - true ISR scheduler:
//   Fired from the 1 ms SysTick ISR (VectorTable.cpp), which preempts the
//   loop - these run even while the loop is blocked in delay() or stuck
//   inside a slow LOOP-mode callback. Strict contract: the callback must
//   finish well under 1 ms and must not block (no delay(), no long I2C
//   transfers). SysTick is not preempted by peripheral ISRs, so an
//   overrunning ISR callback delays everything else.
//
//   Same-period RUN_AS_ISR registrations are staggered: each new one is
//   phase-shifted by period/8 per existing same-period sibling, so e.g. two
//   100 ms ISR timers fire at +0 ms and +12 ms instead of both at +100 ms.
//   Periods below 8 ms cannot be staggered (the offset rounds to 0) - all
//   1 kHz callbacks share every tick, so keep those minimal.
//
// The first fire is `ms` after registration (plus the ISR stagger offset).
// If a tick was missed (e.g. a long-running callback), the deadline fires
// once and the phase catches up - no burst of catch-up calls. Millis
// arithmetic is wraparound-safe.
//
// Registration (every()/cancel()) is IRQ-safe; each tick pass is
// re-entrancy guarded (a pass is skipped if the previous one is still
// running). The two pools have independent guards, so a slow LOOP callback
// can never block an ISR tick.
//
// The time source is injectable (defaults to millis() from chip/time.h) so
// the tick math can be unit-tested on the host.
// ============================================================================

unsigned long millis(); // defined in chip/time.h (included by Chip.h)

class EveryHandle {
public:
    EveryHandle() noexcept = default;
    bool valid() const noexcept { return slot_ != 0; }
    bool cancel() noexcept;

private:
    friend class Scheduler;
    explicit EveryHandle(uint8_t slot) noexcept : slot_(slot) {}
    uint8_t slot_ = 0;
};

class Scheduler {
public:
    static constexpr uint8_t kMaxTimers = 8;

    using Fn0 = void (*)();
    using Fn1 = void (*)(void*);
    using MillisFn = uint32_t (*)();

    enum RunMode : uint8_t {
        LOOP = 0,       // run from tick() in loop(); may block arbitrarily
        RUN_AS_ISR = 1, // run from the 1 ms SysTick ISR; must finish < 1 ms
    };

    // Time source override (shared by all Scheduler instances).
    static void set_millis(MillisFn fn) noexcept { s_millis = fn; }

    EveryHandle every(uint32_t ms, Fn0 fn, RunMode mode = LOOP) noexcept {
        // IRQ-masked: tick()/tick_isr() must not observe a half-initialized
        // slot, and isr_stagger() below scans the slots.
        uint32_t prim = __get_PRIMASK();
        __disable_irq();
        EveryHandle result;
        for (uint8_t i = 0; i < kMaxTimers; i++) {
            Slot& s = s_slots[i];
            if (s.kind) continue;
            s.kind = 1;
            s.f0 = fn;
            s.user = nullptr;
            s.period = ms;
            s.mode = mode;
            s.next = s_millis() + isr_stagger(ms, mode); // phase anchor
            result = EveryHandle(i + 1);
            break;
        }
        __set_PRIMASK(prim);
        return result; // invalid handle if out of slots
    }

    EveryHandle every(uint32_t ms, Fn1 fn, void* user, RunMode mode = LOOP) noexcept {
        uint32_t prim = __get_PRIMASK();
        __disable_irq();
        EveryHandle result;
        for (uint8_t i = 0; i < kMaxTimers; i++) {
            Slot& s = s_slots[i];
            if (s.kind) continue;
            s.kind = 2;
            s.f1 = fn;
            s.user = user;
            s.period = ms;
            s.mode = mode;
            s.next = s_millis() + isr_stagger(ms, mode); // phase anchor
            result = EveryHandle(i + 1);
            break;
        }
        __set_PRIMASK(prim);
        return result;
    }

    // Fire due LOOP-mode callbacks. Call once per loop() iteration.
    // RUN_AS_ISR callbacks fire from the SysTick ISR via tick_isr().
    void tick() noexcept { run(false); }

    // Fire due RUN_AS_ISR-mode callbacks. Called automatically from the
    // 1 ms SysTick ISR (VectorTable.cpp); not normally called by user code.
    void tick_isr() noexcept { run(true); }

private:
    friend class EveryHandle;

    // Phase offset for RUN_AS_ISR registrations: spread same-period ISR
    // timers across the period so they don't all land on the same tick.
    // Periods < kMaxTimers ms cannot be staggered (offset rounds to 0).
    // Must be called with IRQs masked (scans s_slots).
    static uint32_t isr_stagger(uint32_t ms, RunMode mode) noexcept {
        if (mode != RUN_AS_ISR || ms == 0) return 0;
        uint32_t n = 0;
        for (uint8_t i = 0; i < kMaxTimers; i++) {
            const Slot& s = s_slots[i];
            if (!s.kind || s.mode != RUN_AS_ISR || s.period != ms) continue;
            n++;
        }
        // ms * n / kMaxTimers, split to avoid 32-bit overflow.
        return (ms / kMaxTimers) * n + ((ms % kMaxTimers) * n) / kMaxTimers;
    }

    static void run(bool isr) noexcept {
        volatile bool& busy = isr ? s_busy_isr : s_busy_loop;
        if (busy) return; // previous pass (or its callback) still running
        busy = true;
        const uint32_t now = s_millis();
        for (uint8_t i = 0; i < kMaxTimers; i++) {
            Slot& s = s_slots[i];
            if (!s.kind) continue;
            if ((s.mode == RUN_AS_ISR) != isr) continue; // other pool

            if (s.period == 0) {
                if (now == s.next) continue; // already fired this ms
                s.next = now;
            } else {
                // Due when now >= next + period. Signed diff: millis wrap stays
                // safe, and a future `next` anchor (ISR stagger) reads as
                // "not due" instead of wrapping to "due". Requires period
                // < 2^31 ms (~24.8 days).
                if ((int32_t)(now - s.next - s.period) < 0) continue;
                // Catch up the phase without bursting.
                while ((int32_t)(now - s.next - s.period) >= 0) s.next += s.period;
            }
            if (s.kind == 1) s.f0();
            else             s.f1(s.user);
        }
        busy = false;
    }

    struct Slot {
        union { Fn0 f0; Fn1 f1; };
        void* user;
        uint32_t period;
        uint32_t next;
        uint8_t kind;   // 0 = free, 1 = fn0, 2 = fn1
        RunMode mode;   // execution context (LOOP or RUN_AS_ISR)
    };

    static Slot s_slots[kMaxTimers];
    static MillisFn s_millis;
    static volatile bool s_busy_loop;
    static volatile bool s_busy_isr;
};

inline Scheduler::Slot Scheduler::s_slots[Scheduler::kMaxTimers] = {};
inline Scheduler::MillisFn Scheduler::s_millis = []() -> uint32_t {
    return static_cast<uint32_t>(millis());
};
inline volatile bool Scheduler::s_busy_loop = false;
inline volatile bool Scheduler::s_busy_isr = false;

inline bool EveryHandle::cancel() noexcept {
    if (!valid()) return false;
    uint32_t prim = __get_PRIMASK();
    __disable_irq();
    Scheduler::Slot& s = Scheduler::s_slots[slot_ - 1];
    bool ok = s.kind != 0;
    if (ok) {
        s.kind = 0;
        slot_ = 0;
    }
    __set_PRIMASK(prim);
    return ok;
}