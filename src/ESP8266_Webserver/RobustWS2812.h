#ifndef ROBUST_WS2812_h
#define ROBUST_WS2812_h

#include <FastLED.h>

// Clockless WS2812 driver for the ESP8266, based on FastLED's ClocklessController.
// The WiFi NMI cannot be masked and can stretch the low phase between two bits.
// FastLED only detects stretched high pulses. Old (2012) WS2812 latch on low gaps of a few
// microseconds, the next pixel then lands on the first LED and the whole strip is shifted by one.
// This driver also aborts on a stretched gap, waits for the LEDs to reset and resends the frame.
extern uint32_t ledFrameResends;

template <uint8_t DATA_PIN, EOrder RGB_ORDER>
class RobustWS2812 : public CPixelLEDController<RGB_ORDER> {
  static constexpr uint32_t T1 = C_NS_WS2812(FASTLED_WS2812_T1);
  static constexpr uint32_t T2 = C_NS_WS2812(FASTLED_WS2812_T2);
  static constexpr uint32_t T3 = C_NS_WS2812(FASTLED_WS2812_T3);
  static constexpr uint32_t PERIOD = T1 + T2 + T3;
  // Longest tolerated bit period (incl. low gap) before we consider the frame corrupted.
  // Pixel loading between bytes already needs > 1 period, old WS2812 latch after ~5 us low.
  static constexpr uint32_t MAX_PERIOD = PERIOD + 4 * (F_CPU / 1000000L);
  static constexpr int RESET_US = 300;
  static constexpr int MAX_TRIES = 8;

  CMinWait<RESET_US> mWait;

 public:
  void init() override { FastPin<DATA_PIN>::setOutput(); }
  uint16_t getMaxRefreshRate() const override { return 400; }

 protected:
  void showPixels(PixelController<RGB_ORDER>& pixels) override {
    mWait.wait();
    for (int i = 0; i < MAX_TRIES; i++) {
      if (sendFrame(pixels)) break;
      ledFrameResends++;
      FastPin<DATA_PIN>::lo();
      delayMicroseconds(RESET_US);
    }
    mWait.mark();
  }

  template <int BITS>
  __attribute__((always_inline)) inline static bool writeBits(uint32_t& lastMark, uint32_t b) {
    b <<= 24;
    b = ~b;
    for (uint32_t i = BITS; i > 0; --i) {
      uint32_t elapsed;
      while ((elapsed = __clock_cycles() - lastMark) < PERIOD) {
      }
      if (elapsed > MAX_PERIOD) return false;
      lastMark = __clock_cycles();
      FastPin<DATA_PIN>::hi();
      while ((__clock_cycles() - lastMark) < T1) {
      }
      if (b & 0x80000000L) FastPin<DATA_PIN>::lo();
      b <<= 1;
      while ((__clock_cycles() - lastMark) < (T1 + T2)) {
      }
      FastPin<DATA_PIN>::lo();
      if ((__clock_cycles() - lastMark) >= (PERIOD - 5)) return false;
    }
    return true;
  }

  // Returns false if the timing was violated and the frame has to be resent
  static bool IRAM_ATTR sendFrame(PixelController<RGB_ORDER> pixels) {
    pixels.preStepFirstByteDithering();
    uint32_t b = pixels.loadAndScale0();
    pixels.preStepFirstByteDithering();
    bool ok = true;
    os_intr_lock();
    uint32_t lastMark = __clock_cycles();
    while (pixels.has(1)) {
      if (!writeBits<8>(lastMark, b)) { ok = false; break; }
      b = pixels.loadAndScale1();
      if (!writeBits<8>(lastMark, b)) { ok = false; break; }
      b = pixels.loadAndScale2();
      if (!writeBits<8>(lastMark, b)) { ok = false; break; }
      b = pixels.advanceAndLoadAndScale0();
      pixels.stepDithering();
    }
    os_intr_unlock();
    return ok;
  }
};

#endif
