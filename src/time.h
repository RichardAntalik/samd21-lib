#pragma once
#include "libs/cmsis/Core/Include/cmsis_gcc.h"
#include <cstdint>

// ============================================================================
// Millisecond counter - bumped by the 1 kHz SysTick interrupt.
// SysTick is configured with a 1 ms period in Chip::usb_init(); the handler
// (VectorTable.cpp) increments this counter on every tick.
// ============================================================================
inline volatile uint32_t s_millis_counter = 0;

inline unsigned long millis() {
    return s_millis_counter;
}

// ============================================================================
// Standalone delay function - blocks for the specified number of milliseconds.
// Uses SysTick COUNTFLAG which is already configured with 1ms period in
// Chip::usb_init(). USB event processing runs via SysTick interrupt, so this
// delay works correctly even though it's a busy-wait (interrupts still fire).
// ============================================================================

inline void delay(uint32_t ms) {
    volatile uint32_t flags = SysTick->CTRL;
    while (ms--) {
        do {
            // COUNTFLAG is cleared by reading CTRL, then set on next overflow
        } while (!(SysTick->CTRL & SysTick_CTRL_COUNTFLAG_Msk));
    }
}

// ============================================================================
// Microsecond delay - busy-wait on the DWT cycle counter.
//
// This CMSIS core_cm0plus.h ships no DWT/CoreDebug definitions, so the
// register addresses are used directly; they are architecturally fixed for
// ARMv8-M (DWT 0xE0001000, CoreDebug 0xE000EDF0). Core clock is 48 MHz
// (DFLL48M, set up by Chip::init()). TRCENA must be set before DWT is
// accessible; both enable writes are idempotent. The counter wraps at 2^32
// (~89 s at 48 MHz) - unsigned subtraction keeps the wait wrap-safe.
// ============================================================================

inline void delay_us(uint32_t us) {
    volatile uint32_t *demcr = reinterpret_cast<volatile uint32_t *>(0xE000EDF0UL + 0x0CUL);
    volatile uint32_t *dwt_ctrl = reinterpret_cast<volatile uint32_t *>(0xE0001000UL);
    volatile uint32_t *dwt_cyccnt = reinterpret_cast<volatile uint32_t *>(0xE0001004UL);
    *demcr |= 1UL << 24; // DEMCR.TRCENA: enable trace/DWT access
    *dwt_ctrl |= 1UL;    // CTRL.CYCCNTENA: start the cycle counter
    const uint32_t ticks = us * 48UL; // 48 MHz core clock
    const uint32_t start = *dwt_cyccnt;
    while ((*dwt_cyccnt - start) < ticks) {
    }
}
