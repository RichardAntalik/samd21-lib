#pragma once

#include <cstdint>

#include "libs/cmsis/Core/Include/cmsis_gcc.h"
#include "libs/cmsis/samd21a/include/samd21e18a.h"

#include "Types.h"
#include "ResourceManager.h"

enum class AdcGain : uint8_t {
    GAIN_1X   = ADC_INPUTCTRL_GAIN_1X_Val,
    GAIN_2X   = ADC_INPUTCTRL_GAIN_2X_Val,
    GAIN_4X   = ADC_INPUTCTRL_GAIN_4X_Val,
    GAIN_8X   = ADC_INPUTCTRL_GAIN_8X_Val,
    GAIN_16X  = ADC_INPUTCTRL_GAIN_16X_Val,
    GAIN_DIV2 = ADC_INPUTCTRL_GAIN_DIV2_Val,
};

enum class AdcReference : uint8_t {
    INT1V    = ADC_REFCTRL_REFSEL_INT1V_Val,
    VDD_1_48 = ADC_REFCTRL_REFSEL_INTVCC0_Val,
    VDD_1_2  = ADC_REFCTRL_REFSEL_INTVCC1_Val,
    AREFA    = ADC_REFCTRL_REFSEL_AREFA_Val,
    AREFB    = ADC_REFCTRL_REFSEL_AREFB_Val,
};

enum class AdcAvg : uint8_t {
    AVG_1    = ADC_AVGCTRL_SAMPLENUM_1_Val,
    AVG_2    = ADC_AVGCTRL_SAMPLENUM_2_Val,
    AVG_4    = ADC_AVGCTRL_SAMPLENUM_4_Val,
    AVG_8    = ADC_AVGCTRL_SAMPLENUM_8_Val,
    AVG_16   = ADC_AVGCTRL_SAMPLENUM_16_Val,
    AVG_32   = ADC_AVGCTRL_SAMPLENUM_32_Val,
    AVG_64   = ADC_AVGCTRL_SAMPLENUM_64_Val,
    AVG_128  = ADC_AVGCTRL_SAMPLENUM_128_Val,
    AVG_256  = ADC_AVGCTRL_SAMPLENUM_256_Val,
    AVG_512  = ADC_AVGCTRL_SAMPLENUM_512_Val,
    AVG_1024 = ADC_AVGCTRL_SAMPLENUM_1024_Val,
};

enum class AdcClock : uint8_t {
    F_1500_KHZ  = ADC_CTRLB_PRESCALER_DIV32_Val,   // 48 MHz / 32
    F_750_KHZ   = ADC_CTRLB_PRESCALER_DIV64_Val,   // 48 MHz / 64
    F_375_KHZ   = ADC_CTRLB_PRESCALER_DIV128_Val,  // 48 MHz / 128
    F_187_5_KHZ = ADC_CTRLB_PRESCALER_DIV256_Val,  // 48 MHz / 256
    F_93_75_KHZ = ADC_CTRLB_PRESCALER_DIV512_Val,  // 48 MHz / 512
};

class AdcController {
public:
    static void bring_up(bool first_use) {
        PM->APBCMASK.reg |= PM_APBCMASK_ADC;
        GCLK->CLKCTRL.reg = GCLK_CLKCTRL_ID_ADC | GCLK_CLKCTRL_GEN(0) | GCLK_CLKCTRL_CLKEN;
        while (GCLK->STATUS.reg & GCLK_STATUS_SYNCBUSY) {}

        if (!first_use) {
            return;
        }

        ADC->CTRLA.bit.SWRST = 1;
        while (ADC->STATUS.reg & ADC_STATUS_SYNCBUSY) {}
        ADC->REFCTRL.reg  = ADC_REFCTRL_REFSEL_INTVCC1;               // VDDANA/2 reference
        ADC->CTRLB.reg    = ADC_CTRLB_PRESCALER_DIV32 | ADC_CTRLB_RESSEL_12BIT;
        ADC->SAMPCTRL.reg = 0x05;                                   // 3 ADC-clock sample time (~60k source)
        ADC->INPUTCTRL.reg = ADC_INPUTCTRL_MUXNEG_GND | ADC_INPUTCTRL_GAIN_DIV2;

        ADC->CTRLA.reg |= ADC_CTRLA_ENABLE;
        while (ADC->STATUS.reg & ADC_STATUS_SYNCBUSY) {}

        // The first conversion after a reference change must not be used
        // (datasheet 33.5), so run and throw one away to let the
        // reference buffer settle.
        ADC->SWTRIG.bit.START = 1;
        while (!ADC->INTFLAG.bit.RESRDY) {}
        ADC->INTFLAG.reg = ADC_INTFLAG_RESRDY;
    }

    AdcController& gain(AdcGain g) {
        ensure_ready();
        ADC->INPUTCTRL.reg = (ADC->INPUTCTRL.reg & ~ADC_INPUTCTRL_GAIN_Msk)
                            | ADC_INPUTCTRL_GAIN(static_cast<uint32_t>(g));
        return *this;
    }

    AdcController& reference(AdcReference ref) {
        ensure_ready();
        ADC->REFCTRL.reg = (ADC->REFCTRL.reg & ~ADC_REFCTRL_REFSEL_Msk)
                           | ADC_REFCTRL_REFSEL(static_cast<uint32_t>(ref));
        return *this;
    }

    // ADC clock = 48 MHz GCLK / divider, e.g. F_1500_KHZ = DIV32,
    // F_93_75_KHZ = DIV512. Datasheet fCLK_ADC range is 30 kHz - 2.1 MHz;
    // DIV4/8/16 (12/6/3 MHz) would always be out of spec with the 48 MHz
    // GCLK, so they are deliberately not offered.
    AdcController& clock(AdcClock clk) {
        ensure_ready();
        ADC->CTRLB.reg = (ADC->CTRLB.reg & ~ADC_CTRLB_PRESCALER_Msk)
                         | ADC_CTRLB_PRESCALER(static_cast<uint32_t>(clk));
        return *this;
    }

    // Impedance limits (max source impedance for 12-bit accuracy) by
    // sample time: at 1.5 MHz clock n=0 ~7k, n=2 ~28k, n=5 ~60k (default),
    // n=8 ~91k, n=16 ~176k; at 750 kHz n=2 ~60k, n=8 ~186k; at 93.75 kHz n=63 ~10.8M.
    AdcController& sample_time(uint8_t half_adc_clocks) {
        ensure_ready();
        ADC->SAMPCTRL.reg = ADC_SAMPCTRL_SAMPLEN(half_adc_clocks);
        return *this;
    }

    AdcController& averaging(AdcAvg avg) {
        ensure_ready();
        uint8_t code = static_cast<uint8_t>(avg);
        uint8_t adjres = (code > 4) ? 4 : code;
        ADC->AVGCTRL.reg = ADC_AVGCTRL_SAMPLENUM(code) | ADC_AVGCTRL_ADJRES(adjres);
        ADC->CTRLB.reg = (ADC->CTRLB.reg & ~ADC_CTRLB_RESSEL_Msk)
                       | (code ? ADC_CTRLB_RESSEL_16BIT : ADC_CTRLB_RESSEL_12BIT);
        return *this;
    }

    AdcController& oversampling(uint8_t extra_bits) {
        ensure_ready();
        if (extra_bits > 4) extra_bits = 4;
        if (extra_bits == 0) extra_bits = 1;
        uint8_t code = 2 * extra_bits;
        uint8_t auto_shift = (code > 4) ? (code - 4) : 0;
        ADC->AVGCTRL.reg = ADC_AVGCTRL_SAMPLENUM(code) | ADC_AVGCTRL_ADJRES(extra_bits - auto_shift);
        ADC->CTRLB.reg = (ADC->CTRLB.reg & ~ADC_CTRLB_RESSEL_Msk) | ADC_CTRLB_RESSEL_16BIT;
        return *this;
    }

    AdcController& offset_correction(uint16_t value) {
        ensure_ready();
        ADC->OFFSETCORR.reg = value & ADC_OFFSETCORR_OFFSETCORR_Msk;
        return *this;
    }

    AdcController& gain_correction(uint16_t value) {
        ensure_ready();
        ADC->GAINCORR.reg = value & ADC_GAINCORR_GAINCORR_Msk;
        return *this;
    }

    AdcController& correction_enable(bool enable) {
        ensure_ready();
        if (enable) {
            ADC->CTRLB.reg |= ADC_CTRLB_CORREN;
        } else {
            ADC->CTRLB.reg &= ~ADC_CTRLB_CORREN;
        }
        return *this;
    }

    static void start_conversion() {
        s_conversion_channel = ADC->INPUTCTRL.reg & ADC_INPUTCTRL_MUXPOS_Msk;
        ADC->SWTRIG.bit.START = 1;
        s_conversion_pending = true;
    }

    static bool conversion_pending_for(uint8_t muxpos) {
        return s_conversion_pending && (s_conversion_channel == muxpos);
    }

    static void clear_conversion_pending() {
        s_conversion_pending = false;
    }

private:
    static void ensure_ready() {
        ResourceManager& rm = ResourceManager::instance();
        bring_up(rm.reserve_adc() == Status::OK);
    }

    static inline bool s_conversion_pending = false;
    static inline uint8_t s_conversion_channel = 0;
};