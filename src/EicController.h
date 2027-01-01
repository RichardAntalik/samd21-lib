#pragma once
#include <cstdint>

#include "libs/cmsis/samd21a/include/samd21e18a.h"

// ============================================================================
// EicController - External Interrupt Controller (EIC) edge-detect interrupts.
//
// Attached through Pin::on_falling()/on_rising()/on_change() with captureless
// lambdas or function pointers. Callbacks run in EIC interrupt context - keep
// them short and non-blocking. The pin itself must still be configured as a
// digital input (use_in()/use_in_pullup()); on_*() also routes the pin to the
// EIC (PMUX Function A) before programming the controller.
//
// The EIC has 16 lines (EXTINT0-15) shared by several pins (e.g. PA00 and
// PA16 both drive EXTINT0 - see PIN_MAP[].extint). One callback per line.
// ============================================================================

class EicController {
public:
    enum Sense : uint32_t {
        RISE   = 1,   // Rising-edge detection
        FALL   = 2,   // Falling-edge detection
        CHANGE = 3,   // Both-edges detection
    };

    using Callback = void (*)();

    static constexpr uint8_t MAX_LINES = EIC_EXTINT_NUM;

    // Register a callback for one EXTINT line and set its edge sense.
    static void attach(uint8_t extint, Sense sense, Callback fn);

    // Called from EIC_Handler: clears pending flags and runs callbacks.
    static void dispatch();

private:
    static void bring_up();

    // Indexed by EXTINT line number (sparse - a line with no callback stays null)
    inline static Callback s_callbacks[MAX_LINES] = {};
};