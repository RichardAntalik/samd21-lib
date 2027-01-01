#include "EicController.h"

extern "C" { void NVIC_EnableIRQ(IRQn_Type irq); }

void EicController::bring_up() {
    PM->APBAMASK.reg |= PM_APBAMASK_EIC;  // EIC APB clock enable (CMSIS symbol)
    GCLK->CLKCTRL.reg = EIC_GCLK_ID | GCLK_CLKCTRL_GEN(0) | GCLK_CLKCTRL_CLKEN;
    while (GCLK->STATUS.reg & GCLK_STATUS_SYNCBUSY) {}
    // Datasheet init order: CONFIG/INTENSET are programmed while the EIC is
    // disabled; attach() re-enables it (CTRL.ENABLE is write-synchronized).
    EIC->CTRL.reg &= ~EIC_CTRL_ENABLE;
    while (EIC->STATUS.reg & EIC_STATUS_SYNCBUSY) {}
    NVIC_EnableIRQ(EIC_IRQn);
}

void EicController::attach(uint8_t extint, Sense sense, Callback fn) {
    if (extint >= MAX_LINES || !fn) return;

    bring_up();  // idempotent: clock masks and the NVIC enable are all |=

    // 8 EXTINTs per CONFIG register, 4 bits each: SENSE[2:0] + FILTEN
    const uint8_t reg = extint >> 3;
    const uint32_t shift = (extint & 7) * 4;
    EIC->CONFIG[reg].reg = (EIC->CONFIG[reg].reg & ~(0xFu << shift))
                         | (static_cast<uint32_t>(sense) << shift);

    EIC->INTENSET.reg |= (1u << extint);
    s_callbacks[extint] = fn;

    // Enable after configuration; wait out the write synchronization.
    EIC->CTRL.reg |= EIC_CTRL_ENABLE;
    while (EIC->STATUS.reg & EIC_STATUS_SYNCBUSY) {}
}

void EicController::dispatch() {
    const uint32_t flags = EIC->INTFLAG.reg;
    EIC->INTFLAG.reg = flags;  // W1C
    for (uint8_t i = 0; i < MAX_LINES; i++) {
        if (((flags >> i) & 1u) && s_callbacks[i]) s_callbacks[i]();
    }
}

// Strong definition - overrides the weak Default_Handler alias in VectorTable.cpp
extern "C" void EIC_Handler(void) {
    EicController::dispatch();
}