#include "rate_converter.h"

namespace voice {

void RateConverter::configure(double inRate, double outRate) {
    inRate_ = inRate > 1000 ? inRate : 16000;
    outRate_ = outRate > 1000 ? outRate : 16000;
    step_ = (uint32_t)(inRate_ / outRate_ * 65536.0 + 0.5);
    if (step_ < 1) step_ = 1;
    lowpass_ = inRate_ > outRate_ * 1.05;
    reset();
}

void RateConverter::reset() {
    frac_ = 0;
    need_ = 2;
    s0_ = s1_ = a_ = b_ = 0;
}

int16_t RateConverter::filter(int16_t x) {
    if (!lowpass_) return x;
    const int32_t y = ((int32_t)a_ + 2 * (int32_t)b_ + (int32_t)x) >> 2;
    a_ = b_;
    b_ = x;
    return (int16_t)y;
}

size_t RateConverter::process(const int16_t* in, size_t inCount, size_t* consumed, int16_t* out, size_t maxOut) {
    size_t ip = 0, op = 0;
    while (op < maxOut) {
        while (need_ > 0) {
            if (ip >= inCount) goto done;
            s0_ = s1_;
            s1_ = filter(in[ip++]);
            need_--;
        }
        out[op++] = (int16_t)(s0_ + (((int32_t)(s1_ - s0_) * (int32_t)frac_) >> 16));
        frac_ += step_;
        need_ = (int)(frac_ >> 16);
        frac_ &= 0xFFFF;
    }
done:
    *consumed = ip;
    return op;
}

} // namespace voice
