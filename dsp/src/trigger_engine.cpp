#include "trigger_engine.hpp"

#include <limits>

namespace freescope::dsp {

int TriggerEngine::pipelineLatencyBeats(const TriggerConfig& config)
{
    /* comparator register + edge/state register + output register */
    int beats = 3;
    if(config.kind != TriggerKind::Edge) {
        beats += 1;   /* duration counter + time comparator */
    }
    if(config.coupling == TriggerCoupling::HfReject) {
        beats += 2;   /* 8-tap boxcar adder tree */
    }
    else if(config.coupling == TriggerCoupling::LfReject) {
        beats += 1;   /* subtract tracked DC */
    }
    return beats;
}

TriggerEngine::Schmitt TriggerEngine::makeSchmitt(int level, int hysteresis)
{
    Schmitt s;
    const int h = hysteresis < 0 ? 0 : hysteresis;
    s.high = level + (h + 1) / 2;
    s.low = level - h / 2;
    return s;
}

void TriggerEngine::configure(const TriggerConfig& config, std::size_t lanesPerBeat, int extraLatencyBeats)
{
    config_ = config;
    lanes_ = clampValue<std::size_t>(lanesPerBeat, 1, 8);
    config_.hysteresisCodes = clampValue(config_.hysteresisCodes, 0, 256);
    config_.levelCode = clampValue(config_.levelCode, kCodeMin, kCodeMax);
    config_.lowerCode = clampValue(config_.lowerCode, kCodeMin, kCodeMax);
    config_.upperCode = clampValue(config_.upperCode, config_.lowerCode, kCodeMax);
    const int pipeline = pipelineLatencyBeats(config);
    latencyBeats_ = pipeline + clampValue(extraLatencyBeats, 0, std::numeric_limits<int>::max() - pipeline - 1);
    /* An N-tap boxcar delays a crossing by (N-1)/2 samples; the PL subtracts the integer part,
     * the PS refines the residual half sample on the stored, unfiltered data. */
    couplingDelay_ = config.coupling == TriggerCoupling::HfReject ? (kHfRejectTaps - 1) / 2 : 0;
    reset();
}

void TriggerEngine::reset()
{
    const int h = config_.hysteresisCodes < 0 ? 0 : config_.hysteresisCodes;
    rise_ = EdgeDetector{config_.levelCode, h, true, false};
    fall_ = EdgeDetector{config_.levelCode, h, false, false};
    level_ = makeSchmitt(config_.levelCode, h);
    lower_ = makeSchmitt(config_.lowerCode, h);
    upper_ = makeSchmitt(config_.upperCode, h);
    haveRise_ = haveFall_ = false;
    posActive_ = posReached_ = negActive_ = negReached_ = false;
    windowPrimed_ = stayFired_ = timeoutPrimed_ = haveEdge_ = false;
    historySum_ = 0;
    historyPos_ = 0;
    historyPrimed_ = false;
    dcQ8_ = 0;
    beatSum_ = 0;
    beatCount_ = 0;
    dcPrimed_ = false;
    head_ = 0;
    count_ = 0;
    detected_ = 0;
    dropped_ = 0;
}

bool TriggerEngine::timeMatches(SampleIndex d) const
{
    switch(config_.condition) {
        case TimeCondition::Less: return d < config_.timeA;
        case TimeCondition::Greater: return d > config_.timeA;
        case TimeCondition::Within: return d >= config_.timeA && d <= config_.timeB;
        case TimeCondition::Outside: return d < config_.timeA || d > config_.timeB;
    }
    return false;
}

int TriggerEngine::couple(SampleIndex n, int x)
{
    switch(config_.coupling) {
        case TriggerCoupling::Dc:
            return x;
        case TriggerCoupling::HfReject: {
            if(!historyPrimed_) {
                for(int& h : history_) {
                    h = x;
                }
                historySum_ = x * kHfRejectTaps;
                historyPrimed_ = true;
            }
            historySum_ += x - history_[historyPos_];
            history_[historyPos_] = x;
            historyPos_ = (historyPos_ + 1) % kHfRejectTaps;
            return (historySum_ + kHfRejectTaps / 2) >> 3;
        }
        case TriggerCoupling::LfReject: {
            const int y = dcPrimed_ ? saturateCode(x - (dcQ8_ >> 8)) : 0;
            beatSum_ += x;
            ++beatCount_;
            const auto lanes = static_cast<SampleIndex>(lanes_);
            if((n % lanes + lanes) % lanes == lanes - 1) {
                const std::int32_t meanQ8 = beatSum_ * 256 / beatCount_;
                if(!dcPrimed_) {
                    dcQ8_ = meanQ8;
                    dcPrimed_ = true;
                }
                else {
                    dcQ8_ += (meanQ8 - dcQ8_) >> kLfRejectShift;
                }
                beatSum_ = 0;
                beatCount_ = 0;
            }
            return y;
        }
    }
    return x;
}

void TriggerEngine::emit(SampleIndex detectIndex, SampleIndex eventIndex, bool rising)
{
    ++detected_;
    if(count_ >= kTriggerQueueCapacity) {
        ++dropped_;
        return;
    }
    const auto lanes = static_cast<SampleIndex>(lanes_);
    TriggerEvent& event = queue_[(head_ + count_) % kTriggerQueueCapacity];
    event.index = eventIndex;
    event.visibleAt = (floorDiv(detectIndex, lanes) + latencyBeats_ + 1) * lanes;
    event.rising = rising;
    ++count_;
}

bool TriggerEngine::peek(TriggerEvent& event) const
{
    if(count_ == 0) {
        return false;
    }
    event = queue_[head_];
    return true;
}

bool TriggerEngine::pop(TriggerEvent& event)
{
    if(!peek(event)) {
        return false;
    }
    head_ = (head_ + 1) % kTriggerQueueCapacity;
    --count_;
    return true;
}

void TriggerEngine::process(SampleIndex n0, const std::int8_t* samples, std::size_t count)
{
    for(std::size_t k = 0; k < count; ++k) {
        const SampleIndex n = n0 + static_cast<SampleIndex>(k);
        step(n, couple(n, samples[k]));
    }
}

void TriggerEngine::step(SampleIndex n, int x)
{
    const SampleIndex at = n - couplingDelay_;
    switch(config_.kind) {
        case TriggerKind::Edge: {
            const bool rising = config_.slope != TriggerSlope::Falling && rise_.step(x);
            const bool falling = config_.slope != TriggerSlope::Rising && fall_.step(x);
            if(rising) emit(n, at, true);
            if(falling) emit(n, at, false);
            break;
        }
        case TriggerKind::Width: {
            const int edge = level_.step(x);
            if(edge > 0) {
                if(config_.polarity != TriggerPolarity::Positive && haveFall_ && timeMatches(n - lastFall_)) {
                    emit(n, at, true);
                }
                lastRise_ = n;
                haveRise_ = true;
            }
            else if(edge < 0) {
                if(config_.polarity != TriggerPolarity::Negative && haveRise_ && timeMatches(n - lastRise_)) {
                    emit(n, at, false);
                }
                lastFall_ = n;
                haveFall_ = true;
            }
            break;
        }
        case TriggerKind::Runt: {
            const int lo = lower_.step(x);
            const int up = upper_.step(x);
            /* rising transitions: lower first, then upper */
            if(lo > 0) {
                posActive_ = true;
                posReached_ = false;
                posStart_ = n;
            }
            if(up > 0) {
                if(posActive_) posReached_ = true;
                if(negActive_ && !negReached_ && config_.polarity != TriggerPolarity::Positive &&
                   (!config_.runtWidthQualify || timeMatches(n - negStart_))) {
                    emit(n, at, true);
                }
                negActive_ = false;
            }
            /* falling transitions: upper first, then lower */
            if(up < 0) {
                negActive_ = true;
                negReached_ = false;
                negStart_ = n;
            }
            if(lo < 0) {
                if(negActive_) negReached_ = true;
                if(posActive_ && !posReached_ && config_.polarity != TriggerPolarity::Negative &&
                   (!config_.runtWidthQualify || timeMatches(n - posStart_))) {
                    emit(n, at, false);
                }
                posActive_ = false;
            }
            break;
        }
        case TriggerKind::Window: {
            lower_.step(x);
            upper_.step(x);
            const bool inside = lower_.state && !upper_.state;
            if(!windowPrimed_) {
                inside_ = inside;
                since_ = n;
                windowPrimed_ = true;
                stayFired_ = false;
                break;
            }
            if(inside != inside_) {
                if(config_.window == WindowCondition::Enter && inside) emit(n, at, true);
                if(config_.window == WindowCondition::Exit && !inside) emit(n, at, false);
                inside_ = inside;
                since_ = n;
                stayFired_ = false;
            }
            const bool stayWanted = (config_.window == WindowCondition::StayInside && inside_) ||
                (config_.window == WindowCondition::StayOutside && !inside_);
            if(stayWanted && !stayFired_ && n - since_ >= config_.timeA) {
                emit(n, at, inside_);
                stayFired_ = true;
            }
            break;
        }
        case TriggerKind::Timeout: {
            const int edge = level_.step(x);
            if(!timeoutPrimed_ || edge != 0) {
                since_ = n;
                stayFired_ = false;
                timeoutPrimed_ = true;
            }
            const bool stateWanted = config_.polarity == TriggerPolarity::Either ||
                ((config_.polarity == TriggerPolarity::Positive) == level_.state);
            if(stateWanted && !stayFired_ && n - since_ >= config_.timeA) {
                emit(n, at, level_.state);
                stayFired_ = true;
            }
            break;
        }
        case TriggerKind::Interval: {
            const int edge = level_.step(x);
            const bool selected = (edge > 0 && config_.slope != TriggerSlope::Falling) ||
                (edge < 0 && config_.slope != TriggerSlope::Rising);
            if(selected) {
                if(haveEdge_ && timeMatches(n - lastEdge_)) {
                    emit(n, at, edge > 0);
                }
                lastEdge_ = n;
                haveEdge_ = true;
            }
            break;
        }
        case TriggerKind::SlewRate: {
            const int lo = lower_.step(x);
            const int up = upper_.step(x);
            if(lo > 0) {
                posActive_ = true;
                posStart_ = n;
            }
            if(up > 0) {
                if(posActive_ && config_.slope != TriggerSlope::Falling && timeMatches(n - posStart_)) {
                    emit(n, at, true);
                }
                posActive_ = false;
                negActive_ = false;
            }
            if(up < 0) {
                negActive_ = true;
                negStart_ = n;
            }
            if(lo < 0) {
                if(negActive_ && config_.slope != TriggerSlope::Rising && timeMatches(n - negStart_)) {
                    emit(n, at, false);
                }
                negActive_ = false;
                posActive_ = false;
            }
            break;
        }
    }
}

} // namespace freescope::dsp
