// Mono 16-bit sample-rate converter for any ratio (the Wii U mic's rate is measured at run time, not trusted): linear
// interpolation in Q16 steps, with a small [1 2 1]/4 low-pass in front when the rate goes DOWN (keeps the worst aliasing out
// of voice). No allocation, a few ints of state. For speech this is plenty; it is not a studio resampler.
#pragma once
#include <cstddef>
#include <cstdint>

namespace voice {

class RateConverter {
public:
    void configure(double inRate, double outRate);
    void reset();
    // Reads from in[0..inCount), writes up to maxOut samples. *consumed = how many input samples were used (all of them,
    // unless out filled up first). Call again with the rest.
    size_t process(const int16_t* in, size_t inCount, size_t* consumed, int16_t* out, size_t maxOut);
    double inRate() const { return inRate_; }
private:
    int16_t filter(int16_t x);
    double inRate_ = 16000, outRate_ = 16000;
    uint32_t step_ = 65536, frac_ = 0;
    int need_ = 2;               // input samples to take in before the next output
    int16_t s0_ = 0, s1_ = 0;    // the two samples being interpolated between
    int16_t a_ = 0, b_ = 0;      // the pre-filter's last two inputs
    bool lowpass_ = false;
};

} // namespace voice
