#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace qgame {

inline constexpr int16_t kInputLatenessNone = -32768;
inline constexpr int32_t kLatenessQ8One = 256;

constexpr int16_t encodeInputLatenessQ8(bool valid, int32_t q8) {
    if (!valid) return kInputLatenessNone;
    if (q8 > 32767) return 32767;
    if (q8 < -32767) return -32767;
    return static_cast<int16_t>(q8);
}

class InputLatenessEstimator {
public:
    static constexpr size_t kRing = 32;
    static constexpr size_t kMinSamples = 16;
    static constexpr int64_t kExpireUs = 1500000;
    static constexpr int64_t kStaleUs = 500000;
    static constexpr int64_t kCoalesceUs = 1000;
    static constexpr int64_t kSkipFreshUs = 250000;
    static constexpr int64_t kSilentPeerUs = 250000;
    static constexpr size_t kRecentMinSamples = kMinSamples / 4;
    static constexpr uint32_t kHeadRewindFrames = 256;
    static constexpr uint32_t kNoFrame = 0xFFFFFFFFu;

    void reset() { *this = InputLatenessEstimator{}; }

    void noteLocalPublish(uint32_t inputHead, int64_t nowUs) {
        if (inputHead == kNoFrame) return;
        if (_anchorValid && inputHead + kHeadRewindFrames < _anchorFrame) {
            _count = 0;
            _pos = 0;
            _remoteValid = false;
        } else if (_anchorValid && inputHead <= _anchorFrame) {
            return;
        }
        _anchorValid = true;
        _anchorFrame = inputHead;
        _anchorUs = nowUs;
    }

    bool noteRemoteInput(uint32_t newestRemoteFrame, int64_t nowUs,
                         int64_t framePeriodUs) {
        if (!_anchorValid || framePeriodUs <= 0) return false;
        if (newestRemoteFrame == kNoFrame) return false;
        if (_remoteValid && newestRemoteFrame <= _lastRemoteFrame) return false;
        _remoteValid = true;
        _lastRemoteFrame = newestRemoteFrame;
        const int64_t dt = nowUs - _anchorUs;
        // a read long after the last own publish is a stall: the frame clock is unknown there
        if (dt * 2 > framePeriodUs * 3 || dt * 2 < -framePeriodUs * 3)
            return false;
        const int64_t headQ8 =
            static_cast<int64_t>(_anchorFrame) * kLatenessQ8One
            + dt * kLatenessQ8One / framePeriodUs;
        const int64_t lateQ8 =
            headQ8 - static_cast<int64_t>(newestRemoteFrame) * kLatenessQ8One;
        const int32_t late = clampQ8(lateQ8);
        if (_count > 0) {
            const size_t last = (_pos + kRing - 1) % kRing;
            const int64_t gap = nowUs - _atUs[last];
            if (gap < kCoalesceUs && gap > -kCoalesceUs) {
                if (late < _value[last]) _value[last] = late;
                return true;
            }
        }
        _value[_pos] = late;
        _atUs[_pos] = nowUs;
        _pos = (_pos + 1) % kRing;
        if (_count < kRing) ++_count;
        return true;
    }

    bool localLatenessQ8(int64_t nowUs, int32_t& q8) const {
        if (!_anchorValid) return false;
        std::array<int32_t, kRing> v{};
        size_t n = 0;
        for (size_t i = 0; i < _count; ++i) {
            if (nowUs - _atUs[i] <= kExpireUs) v[n++] = _value[i];
        }
        if (n < kMinSamples) return false;
        q8 = lowerQuartile(v, n);
        return true;
    }

    bool localFresh(int64_t nowUs, int64_t maxAgeUs = kStaleUs) const {
        if (_count == 0) return false;
        const size_t last = (_pos + kRing - 1) % kRing;
        return nowUs - _atUs[last] <= maxAgeUs;
    }

    int16_t wireValue(int64_t nowUs) const {
        int32_t q8 = 0;
        const bool ok = localLatenessQ8(nowUs, q8) && localFresh(nowUs);
        return encodeInputLatenessQ8(ok, q8);
    }

    void notePeerLateness(int16_t wire, int64_t nowUs) {
        if (wire == kInputLatenessNone) {
            _peerValid = false;
            return;
        }
        _peerValid = true;
        _peerQ8 = wire;
        _peerAtUs = nowUs;
    }

    bool peerLatenessQ8(int64_t nowUs, int32_t& q8) const {
        if (!_peerValid || nowUs - _peerAtUs > kStaleUs) return false;
        q8 = _peerQ8;
        return true;
    }

    // only the samples taken after cutUs count: the older ones describe the time before a stall
    bool localLatenessRecentQ8(int64_t nowUs, bool cutValid, int64_t cutUs,
                               int32_t& q8) const {
        if (!_anchorValid || _count < kMinSamples) return false;
        std::array<int32_t, kRing> v{};
        size_t n = 0;
        for (size_t k = 0; k < kMinSamples; ++k) {
            const size_t i = (_pos + kRing - 1 - k) % kRing;
            if (nowUs - _atUs[i] > kExpireUs) return false;
            if (cutValid && _atUs[i] - cutUs <= 0) break;
            v[n++] = _value[i];
        }
        // three or four packets of one late burst right after a stall must not be the whole value
        if (n < kRecentMinSamples) return false;
        q8 = lowerQuartile(v, n);
        return true;
    }

    struct Advantage {
        bool valid = false;
        int32_t advQ8 = 0;
        int32_t localQ8 = 0;
        int32_t peerQ8 = 0;
        bool skipFresh = false;
        bool peerSilent = false;
        bool recentValid = false;
        int32_t recentLocalQ8 = 0;
    };

    Advantage advantage(int64_t nowUs, bool cutValid = false,
                        int64_t cutUs = 0) const {
        Advantage out;
        const int64_t peerAge = nowUs - _peerAtUs;
        out.peerSilent = _peerValid && peerAge > kSilentPeerUs;
        out.skipFresh = localFresh(nowUs, kSkipFreshUs) && _peerValid
            && peerAge <= kSkipFreshUs;
        if (!localLatenessQ8(nowUs, out.localQ8) || !localFresh(nowUs))
            return out;
        if (!peerLatenessQ8(nowUs, out.peerQ8)) return out;
        out.valid = true;
        out.advQ8 = (out.localQ8 - out.peerQ8) / 2;
        out.recentValid = localLatenessRecentQ8(
            nowUs, cutValid, cutUs, out.recentLocalQ8);
        return out;
    }

    size_t sampleCount() const { return _count; }

    void clearSamples() {
        _count = 0;
        _pos = 0;
    }

    // a known step of the own frame clock: unshifted, the old samples read as a jump and hold the controller
    void shiftLocal(int32_t deltaQ8) {
        for (size_t i = 0; i < _count; ++i)
            _value[i] = clampQ8(static_cast<int64_t>(_value[i]) + deltaQ8);
    }

    // a skip moves the phase: the samples and the peer's value describe the time before it
    void clearForSkip() {
        clearSamples();
        _peerValid = false;
    }

private:
    static constexpr int32_t clampQ8(int64_t v) {
        const int64_t limit = 32767;
        return static_cast<int32_t>(v > limit ? limit : (v < -limit ? -limit : v));
    }

    static int32_t lowerQuartile(std::array<int32_t, kRing>& v, size_t n) {
        for (size_t i = 1; i < n; ++i) {
            const int32_t x = v[i];
            size_t j = i;
            while (j > 0 && v[j - 1] > x) {
                v[j] = v[j - 1];
                --j;
            }
            v[j] = x;
        }
        return v[n / 4];
    }

    bool _anchorValid = false;
    uint32_t _anchorFrame = 0;
    int64_t _anchorUs = 0;
    bool _remoteValid = false;
    uint32_t _lastRemoteFrame = 0;
    std::array<int32_t, kRing> _value{};
    std::array<int64_t, kRing> _atUs{};
    size_t _pos = 0;
    size_t _count = 0;
    bool _peerValid = false;
    int32_t _peerQ8 = 0;
    int64_t _peerAtUs = 0;
};

struct LatenessPaceConfig {
    int32_t gainPpmPerFrame = 8000;
    int32_t deadBandQ8 = 26;
    int32_t smoothDivisor = 2;
    int32_t integralPpmPerFrameUpdate = 20;
    int32_t integralZoneQ8 = 512;
    int32_t maxIntegralPpm = 5000;
    int32_t maxPpm = 15000;
    int32_t slewPpmPerUpdate = 2000;
    int32_t holdStepQ8 = 384;
    int64_t holdUs = 250000;
    int32_t integralLeakDivisor = 1024;
    bool leaderSlowsDown = false;
    bool skipsEnabled = false;
};

struct LatenessPaceStep {
    int32_t ppm = 0;
    uint32_t skipFrames = 0;
    bool skipUrgent = false;
    int32_t skipAdvQ8 = 0;
};

class LatenessPaceController {
public:
    static constexpr size_t kHistory = 6;
    static constexpr int32_t kHardSkipQ8 = 3 * kLatenessQ8One;
    static constexpr int64_t kQuietUs = 2000000;
    static constexpr int32_t kQuickSkipQ8 = 4 * kLatenessQ8One;
    static constexpr int64_t kQuickQuietUs = 500000;
    static constexpr int64_t kQuickWindowUs = 3000000;
    static constexpr int32_t kQuickDisarmQ8 = 2 * kLatenessQ8One;
    static constexpr int32_t kFastSkipQ8 = 4 * kLatenessQ8One;
    static constexpr int32_t kFastMoveQ8 = 2 * kLatenessQ8One;
    static constexpr int64_t kFastQuietUs = 62500;
    static constexpr int64_t kFastBaseMaxAgeUs = 2000000;
    static constexpr int64_t kStallFlagUs = 1000000;
    static constexpr int64_t kAfterFastSkipHoldUs = 500000;
    static constexpr int64_t kAfterFastSkipMaxRttShareUs = 500000;
    static constexpr int64_t kKnownStepEchoUs = 1500000;

    void resetMatch() {
        const int32_t integralQ16 = _integralQ16;
        *this = LatenessPaceController{};
        _integralQ16 = integralQ16;
    }

    void resetSession() { *this = LatenessPaceController{}; }

    // the in-step values and the stall evidence stay: an outage is what makes the sample unusable
    void release() {
        _ppm = integralPpm();
        _acting = false;
        _calmValid = false;
        dropProportional();
    }

    InputLatenessEstimator::Advantage observe(
        const InputLatenessEstimator& estimator, int64_t nowUs) const {
        return estimator.advantage(nowUs, _localStallValid, _localStallUs);
    }

    // positive ppm lengthens the frame period (this side is ahead), negative shortens it
    int32_t update(const InputLatenessEstimator::Advantage& adv, int64_t nowUs,
                   const LatenessPaceConfig& cfg = LatenessPaceConfig{}) {
        return step(adv, nowUs, cfg).ppm;
    }

    LatenessPaceStep step(const InputLatenessEstimator::Advantage& in,
                          int64_t nowUs,
                          const LatenessPaceConfig& cfg = LatenessPaceConfig{}) {
        InputLatenessEstimator::Advantage adv = in;
        const int64_t sinceUpdate = _updated ? nowUs - _lastUpdateUs : 0;
        // a stall froze these updates: the history and the calm from before it say nothing about now
        if (_updated && sinceUpdate > cfg.holdUs) {
            _historyCount = 0;
            _historyPos = 0;
            _calmValid = false;
            extendHold(nowUs + cfg.holdUs);
            dropProportional();
            noteLocalInterruption(nowUs);
            adv.recentValid = false;
        }
        _updated = true;
        _lastUpdateUs = nowUs;
        if (adv.peerSilent) noteInterruption(nowUs);
        if (_interruptValid && _interruptUntilUs - nowUs <= 0)
            _interruptValid = false;
        if (_localStallValid
            && nowUs - _localStallUs > InputLatenessEstimator::kExpireUs) {
            _localStallValid = false;
        }
        if (_echoUntilUs - nowUs <= 0) {
            _echoPeerQ8 = 0;
            _echoLocalQ8 = 0;
            _echoPeerKnown = false;
        }
        if (adv.valid && _historyCount > 0) {
            const size_t newest = (_historyPos + kHistory - 1) % kHistory;
            // the other value answers a step about half a second late: that is the same step, no second jump
            const int32_t peerPart = echoPart(
                adv.peerQ8 - _historyPeer[newest], _echoPeerQ8, cfg);
            if (peerPart != 0) {
                for (size_t i = 0; i < _historyCount; ++i)
                    _historyPeer[i] += peerPart;
                // an unknown jump may be an outage: the in-step base must keep showing it
                if (_baseValid && _echoPeerKnown) _basePeerQ8 += peerPart;
                _echoPeerQ8 -= peerPart;
                if (magnitude(_echoPeerQ8) < cfg.holdStepQ8 / 2) {
                    _echoPeerQ8 = 0;
                    _echoPeerKnown = false;
                }
            }
            const int32_t localPart = echoPart(
                adv.localQ8 - _historyLocal[newest], _echoLocalQ8, cfg);
            if (localPart != 0) {
                for (size_t i = 0; i < _historyCount; ++i)
                    _historyLocal[i] += localPart;
                _echoLocalQ8 -= localPart;
                if (magnitude(_echoLocalQ8) < cfg.holdStepQ8 / 2)
                    _echoLocalQ8 = 0;
            }
        }
        if (adv.valid) {
            for (size_t i = 0; i < _historyCount; ++i) {
                if (nowUs - _historyUs[i] > cfg.holdUs) continue;
                const int32_t movedLocal = adv.localQ8 - _historyLocal[i];
                const int32_t movedPeer = adv.peerQ8 - _historyPeer[i];
                const bool localJump = magnitude(movedLocal) > cfg.holdStepQ8;
                const bool peerJump = magnitude(movedPeer) > cfg.holdStepQ8;
                if (localJump || peerJump) {
                    extendHold(nowUs + cfg.holdUs);
                    ++_holdsEntered;
                    if (localJump != peerJump) {
                        if (localJump) _echoPeerQ8 -= movedLocal;
                        else _echoLocalQ8 -= movedPeer;
                        _echoUntilUs = nowUs + kKnownStepEchoUs;
                    }
                    // the entry from before the jump would re-arm the hold on every update
                    _historyCount = 0;
                    _historyPos = 0;
                    break;
                }
            }
            _historyLocal[_historyPos] = adv.localQ8;
            _historyPeer[_historyPos] = adv.peerQ8;
            _historyUs[_historyPos] = nowUs;
            _historyPos = (_historyPos + 1) % kHistory;
            if (_historyCount < kHistory) ++_historyCount;
        }
        if (_holdActive && _holdUntilUs - nowUs <= 0) _holdActive = false;
        _acting = adv.valid && !_holdActive && !_skipPending;
        ++_updates;
        if (adv.valid && _holdActive) ++_heldUpdates;
        _peerSkipExpected = false;
        if (!_acting) {
            _calmValid = false;
        } else if (!_calmValid) {
            _calmValid = true;
            _calmSinceUs = nowUs;
        }

        const int32_t advQ8 = adv.valid ? adv.advQ8 : 0;
        bool peerSkips = false;
        if (cfg.skipsEnabled) {
            // back in step after a stall, a new lead in what is left of the window is no outage
            if (_acting && magnitude(advQ8) < kQuickDisarmQ8)
                _quickArmed = false;
            const bool quickWindow =
                _quickArmed && _quickUntilUs - nowUs > 0;
            const int64_t quietUs =
                advQ8 >= kQuickSkipQ8 && quickWindow ? kQuickQuietUs : kQuietUs;

            if (_acting && magnitude(advQ8) < kLatenessQ8One) {
                _baseValid = true;
                _baseLocalQ8 = adv.localQ8;
                _basePeerQ8 = adv.peerQ8;
                _baseAgeUs = 0;
            } else if (_baseValid && adv.valid && sinceUpdate > 0
                       && sinceUpdate <= cfg.holdUs) {
                // the base ages only while values come in: a stall or an outage must not make it too old for the skip after it
                _baseAgeUs += sinceUpdate;
            }
            const bool fastData = _interruptValid && adv.valid && adv.skipFresh
                && _baseValid && _baseAgeUs <= kFastBaseMaxAgeUs
                && adv.recentValid;
            const int32_t movedLocal = adv.recentLocalQ8 - _baseLocalQ8;
            const int32_t movedPeer = adv.peerQ8 - _basePeerQ8;
            // the smaller of the two moves: the peer's ring keeps a lead this side already paid at the window
            const int32_t advFast = fastData
                ? (_baseLocalQ8 - _basePeerQ8) / 2
                    + (movedLocal < -movedPeer ? movedLocal : -movedPeer)
                : 0;
            const bool fastAhead = fastData && advFast >= kFastSkipQ8
                && movedLocal >= kFastMoveQ8 && movedPeer <= -kFastMoveQ8;
            if (fastAhead && !_skipPending) {
                if (!_fastValid) {
                    _fastValid = true;
                    _fastSinceUs = nowUs;
                } else if (nowUs - _fastSinceUs >= kFastQuietUs) {
                    return beginSkip(
                        static_cast<uint32_t>(
                            (advFast + kLatenessQ8One / 2) / kLatenessQ8One),
                        true, advFast);
                }
            } else {
                _fastValid = false;
            }

            if (_acting && advQ8 >= kHardSkipQ8
                && nowUs - _calmSinceUs >= quietUs && adv.skipFresh) {
                return beginSkip(
                    static_cast<uint32_t>(advQ8 / kLatenessQ8One), false,
                    advQ8);
            }
            // after a stall the side behind leaves the lead to the peer's skip: catching up as well removes it twice
            peerSkips = advQ8 <= -kQuickSkipQ8 && quickWindow;
            _peerSkipExpected = peerSkips;
        }

        int64_t target = 0;
        if (!_acting && !cfg.leaderSlowsDown)
            _integralQ16 -= _integralQ16 / cfg.integralLeakDivisor;
        if (_acting && !peerSkips && !_repayOwed) {
            const int32_t sampleQ16 = adv.advQ8 * 256;
            if (_smoothValid)
                _smoothQ16 += (sampleQ16 - _smoothQ16) / cfg.smoothDivisor;
            else
                _smoothQ16 = sampleQ16;
            _smoothValid = true;
            const int32_t smoothQ8 = _smoothQ16 / 256;
            _proportionalPpm = static_cast<int32_t>(
                static_cast<int64_t>(outsideDeadBand(smoothQ8, cfg))
                * cfg.gainPpmPerFrame / kLatenessQ8One);
            target = _proportionalPpm;
            const int64_t demand = target + integralPpm();
            // at the limit the period cannot follow: integrating there overshoots once the load is gone
            const bool saturated = smoothQ8 > 0 ? demand >= cfg.maxPpm
                                                : demand <= -cfg.maxPpm;
            if (!saturated && magnitude(adv.advQ8) <= cfg.integralZoneQ8) {
                const int64_t limit =
                    static_cast<int64_t>(cfg.maxIntegralPpm) * 65536;
                int64_t next = static_cast<int64_t>(_integralQ16)
                    + static_cast<int64_t>(smoothQ8)
                          * cfg.integralPpmPerFrameUpdate * 65536
                          / kLatenessQ8One;
                if (next > limit) next = limit;
                if (next < -limit) next = -limit;
                if (!cfg.leaderSlowsDown) {
                    // both sides can only speed up: without a leak a shared negative integral runs the match fast for good
                    next -= next / cfg.integralLeakDivisor;
                    if (next > 0) next = 0;
                }
                _integralQ16 = static_cast<int32_t>(next);
            }
        } else if (adv.valid && (_holdActive || _repayOwed) && !_skipPending
                   && !peerSkips) {
            // dropping to zero for each jump hold swings the period by the whole correction several times a second
            target = _proportionalPpm;
        } else {
            dropProportional();
        }
        target += integralPpm();
        if (target > cfg.maxPpm) target = cfg.maxPpm;
        if (target < -cfg.maxPpm) target = -cfg.maxPpm;
        if (!cfg.leaderSlowsDown && target > 0) target = 0;
        const int32_t delta = static_cast<int32_t>(target) - _ppm;
        if (delta > cfg.slewPpmPerUpdate) _ppm += cfg.slewPpmPerUpdate;
        else if (delta < -cfg.slewPpmPerUpdate) _ppm -= cfg.slewPpmPerUpdate;
        else _ppm = static_cast<int32_t>(target);
        LatenessPaceStep out;
        out.ppm = _ppm;
        return out;
    }

    // a deferred skip is still owed: asking again before it is taken would skip the lead twice
    void setSkipPending(bool on) { _skipPending = on; }
    bool skipPending() const { return _skipPending; }

    // both sides read their own unpaid drop as being behind: learned, it runs the whole match fast
    void setRepayOwed(bool on) { _repayOwed = on; }
    bool skipUrgent() const { return _skipUrgent; }

    void noteSkipTaken(int64_t nowUs, int64_t rttUs = 0) {
        const bool wasUrgent = _skipUrgent;
        _skipPending = false;
        _skipUrgent = false;
        _fastValid = false;
        // the in-step values from before the skip would read the next measurement as a new stall
        _baseValid = false;
        _interruptValid = false;
        _localInterruptValid = false;
        _localStallValid = false;
        _quickArmed = false;
        _historyCount = 0;
        _historyPos = 0;
        _holdActive = false;
        _calmValid = false;
        _acting = false;
        dropProportional();
        // the peer's value describes the time before a large skip for about 0.4 s: steering on it runs the wrong way
        if (wasUrgent) {
            int64_t share = rttUs / 2;
            if (share < 0) share = 0;
            if (share > kAfterFastSkipMaxRttShareUs)
                share = kAfterFastSkipMaxRttShareUs;
            extendHold(nowUs + kAfterFastSkipHoldUs + share);
        }
    }

    void noteKnownStep(int32_t localDeltaQ8, int64_t nowUs) {
        if (localDeltaQ8 == 0) return;
        for (size_t i = 0; i < _historyCount; ++i)
            _historyLocal[i] += localDeltaQ8;
        if (_baseValid) _baseLocalQ8 += localDeltaQ8;
        _echoPeerQ8 -= localDeltaQ8;
        _echoPeerKnown = true;
        _echoUntilUs = nowUs + kKnownStepEchoUs;
    }

    void noteWindowStall(int64_t nowUs) {
        _quickArmed = true;
        _quickUntilUs = nowUs + kQuickWindowUs;
        noteLocalInterruption(nowUs);
    }

    void notePeerInterruption(int64_t nowUs) { noteInterruption(nowUs); }

    bool localInterruption(int64_t nowUs) const {
        return _localInterruptValid && _localInterruptUntilUs - nowUs > 0;
    }

    int32_t ppm() const { return _ppm; }
    int32_t integralPpm() const { return _integralQ16 / 65536; }
    bool acting() const { return _acting; }
    bool holding() const { return _holdActive; }
    bool peerSkipExpected() const { return _peerSkipExpected; }
    uint32_t updates() const { return _updates; }
    uint32_t heldUpdates() const { return _heldUpdates; }
    uint32_t holdsEntered() const { return _holdsEntered; }

private:
    static constexpr int32_t magnitude(int32_t v) { return v < 0 ? -v : v; }

    static constexpr int32_t outsideDeadBand(int32_t q8,
                                             const LatenessPaceConfig& cfg) {
        if (q8 > cfg.deadBandQ8) return q8 - cfg.deadBandQ8;
        if (q8 < -cfg.deadBandQ8) return q8 + cfg.deadBandQ8;
        return 0;
    }

    void dropProportional() {
        _proportionalPpm = 0;
        _smoothValid = false;
    }

    static constexpr int32_t echoPart(int32_t moved, int32_t expected,
                                      const LatenessPaceConfig& cfg) {
        if (expected == 0 || magnitude(moved) <= cfg.holdStepQ8 / 2) return 0;
        if ((moved < 0) != (expected < 0)) return 0;
        if (magnitude(moved) > magnitude(expected) + cfg.holdStepQ8 / 2)
            return 0;
        return moved;
    }

    // a hold only ever extends: a later jump must not cut the longer hold after a fast skip to 250 ms
    void extendHold(int64_t untilUs) {
        if (!_holdActive || untilUs - _holdUntilUs > 0) _holdUntilUs = untilUs;
        _holdActive = true;
    }

    void noteInterruption(int64_t nowUs) {
        if (!_baseValid) return;
        _interruptValid = true;
        _interruptUntilUs = nowUs + kQuickWindowUs;
    }

    void noteLocalInterruption(int64_t nowUs) {
        _localInterruptValid = true;
        _localInterruptUntilUs = nowUs + kStallFlagUs;
        _localStallValid = true;
        _localStallUs = nowUs;
        // a skip armed before a short stall would fire on the first late sample after it, with no wait
        _fastValid = false;
        noteInterruption(nowUs);
    }

    LatenessPaceStep beginSkip(uint32_t frames, bool urgent, int32_t advQ8) {
        _skipPending = true;
        _skipUrgent = urgent;
        _quickArmed = false;
        _historyCount = 0;
        _historyPos = 0;
        _calmValid = false;
        _fastValid = false;
        _acting = false;
        dropProportional();
        // a drift of 0 next to a kept integral would read as a proportional part of minus the integral
        _ppm = integralPpm();
        LatenessPaceStep out;
        out.ppm = _ppm;
        out.skipFrames = frames;
        out.skipUrgent = urgent;
        out.skipAdvQ8 = advQ8;
        return out;
    }

    int32_t _integralQ16 = 0;
    int32_t _ppm = 0;
    int32_t _proportionalPpm = 0;
    int32_t _smoothQ16 = 0;
    bool _smoothValid = false;
    bool _acting = false;
    bool _updated = false;
    int64_t _lastUpdateUs = 0;
    bool _holdActive = false;
    int64_t _holdUntilUs = 0;
    int32_t _echoPeerQ8 = 0;
    int32_t _echoLocalQ8 = 0;
    bool _echoPeerKnown = false;
    int64_t _echoUntilUs = 0;
    bool _peerSkipExpected = false;
    uint32_t _updates = 0;
    uint32_t _heldUpdates = 0;
    uint32_t _holdsEntered = 0;
    std::array<int32_t, kHistory> _historyLocal{};
    std::array<int32_t, kHistory> _historyPeer{};
    std::array<int64_t, kHistory> _historyUs{};
    size_t _historyPos = 0;
    size_t _historyCount = 0;
    bool _calmValid = false;
    int64_t _calmSinceUs = 0;
    bool _skipPending = false;
    bool _repayOwed = false;
    bool _skipUrgent = false;
    bool _quickArmed = false;
    int64_t _quickUntilUs = 0;
    bool _interruptValid = false;
    int64_t _interruptUntilUs = 0;
    bool _localInterruptValid = false;
    int64_t _localInterruptUntilUs = 0;
    bool _localStallValid = false;
    int64_t _localStallUs = 0;
    bool _baseValid = false;
    int32_t _baseLocalQ8 = 0;
    int32_t _basePeerQ8 = 0;
    int64_t _baseAgeUs = 0;
    bool _fastValid = false;
    int64_t _fastSinceUs = 0;
};

inline constexpr size_t kLatenessSkipIdleSamples = 10;
inline constexpr uint32_t kLatenessSkipMaxWaitTicks = 128;
inline constexpr uint32_t kLatenessSkipUrgentMaxWaitTicks = 8;

// a skipped tick drops that tick's stick direction, which breaks a motion input
constexpr bool latenessSkipMayStart(const uint16_t* recent, size_t count,
                                    uint16_t live, uint16_t directionMask,
                                    uint32_t waitedTicks, bool urgent) {
    if (waitedTicks >= (urgent ? kLatenessSkipUrgentMaxWaitTicks
                               : kLatenessSkipMaxWaitTicks)) {
        return true;
    }
    if (recent == nullptr || count < kLatenessSkipIdleSamples) return false;
    for (size_t i = 0; i < count; ++i) {
        if ((recent[i] & directionMask) != (live & directionMask))
            return false;
    }
    return true;
}

class LatenessSkipLedger {
public:
    void reset() { *this = LatenessSkipLedger{}; }

    void request(uint32_t frames, bool urgent, int32_t advQ8) {
        if (frames == 0) return;
        if (_pending == 0) {
            _waitedTicks = 0;
            _started = false;
            _total = 0;
        }
        if (frames > _pending) {
            _total += frames - _pending;
            _pending = frames;
        }
        _urgent = urgent;
        _advQ8 = advQ8;
    }

    uint32_t pending() const { return _pending; }
    bool owed() const { return _pending != 0; }
    bool urgent() const { return _urgent; }
    int32_t advQ8() const { return _advQ8; }
    uint32_t waitedTicks() const { return _waitedTicks; }
    uint32_t totalFrames() const { return _total; }
    bool started() const { return _started; }

    bool mayStart(const uint16_t* recent, size_t count, uint16_t live,
                  uint16_t directionMask) const {
        return _pending != 0
            && latenessSkipMayStart(recent, count, live, directionMask,
                                    _waitedTicks, _urgent);
    }

    void noteWaited() {
        if (_pending != 0 && _waitedTicks != 0xFFFFFFFFu) ++_waitedTicks;
    }

    bool takeTick() {
        if (_pending == 0) return false;
        _started = true;
        --_pending;
        // waiting again before each later frame keeps the lead for seconds while the peer catches up too
        _waitedTicks = _pending != 0 ? kLatenessSkipMaxWaitTicks : 0;
        return _pending == 0;
    }

    // a tick stopped at the rollback window holds the frame as a skipped one does
    bool stallPays() { return takeTick(); }

    void cancel() {
        _pending = 0;
        _waitedTicks = 0;
    }

    void carryButtons(uint16_t word, uint16_t buttonMask) {
        _carry = static_cast<uint16_t>(_carry | (word & buttonMask));
    }

    uint16_t takeCarry() {
        const uint16_t carry = _carry;
        _carry = 0;
        return carry;
    }

private:
    uint32_t _pending = 0;
    uint32_t _waitedTicks = 0;
    uint32_t _total = 0;
    bool _urgent = false;
    bool _started = false;
    int32_t _advQ8 = 0;
    uint16_t _carry = 0;
};

struct LatenessRepayConfig {
    int32_t minBehindQ8 = 64;
    uint32_t onTimeTicks = 2;
    uint32_t maxFrames = 3;
    uint32_t expireTicks = 20;
    uint32_t maxKnownStepFrames = 3;
};

// a long stop also stops the peer at its window: shifted by all of it, both sides skip or the frozen one overshoots
constexpr bool latenessDropIsKnownStep(
    uint32_t frames, const LatenessRepayConfig& cfg = LatenessRepayConfig{}) {
    return frames <= cfg.maxKnownStepFrames;
}

class LatenessDropDebt {
public:
    void reset() {
        const uint32_t repaid = _repaid;
        *this = LatenessDropDebt{};
        _repaid = repaid;
    }

    void noteDropped(uint32_t frames, bool ownHitch,
                     const LatenessRepayConfig& cfg = LatenessRepayConfig{}) {
        _onTime = 0;
        // a stop at the window is the lead being paid: repaid as hidden frames it comes straight back
        if (frames == 0 || !ownHitch) return;
        _age = 0;
        // a long freeze is given back by the peer's skip: repaying part of it as well removes it twice
        if (frames > cfg.maxFrames) {
            _frames = 0;
            return;
        }
        _frames += frames;
        if (_frames > cfg.maxFrames) _frames = cfg.maxFrames;
    }

    void noteOnTime(const LatenessRepayConfig& cfg = LatenessRepayConfig{}) {
        if (_onTime != 0xFFFFFFFFu) ++_onTime;
        if (_frames != 0 && ++_age > cfg.expireTicks) _frames = 0;
    }

    // a machine that misses every frame never gets here: repaying would cost it the next frame too
    uint32_t due(bool advValid, int32_t advQ8, bool leadLeftToSkip,
                 const LatenessRepayConfig& cfg = LatenessRepayConfig{}) const {
        if (_frames == 0 || leadLeftToSkip || !advValid) return 0;
        if (_onTime < cfg.onTimeTicks || advQ8 > -cfg.minBehindQ8) return 0;
        return 1;
    }

    void noteRepaid(uint32_t frames) {
        const uint32_t paid = frames < _frames ? frames : _frames;
        _frames -= paid;
        _repaid += paid;
        if (paid > 0) _onTime = 0;
    }

    uint32_t frames() const { return _frames; }
    uint32_t repaidFrames() const { return _repaid; }

private:
    uint32_t _frames = 0;
    uint32_t _onTime = 0;
    uint32_t _age = 0;
    uint32_t _repaid = 0;
};

struct LatenessWindow {
    uint32_t updates = 0;
    uint32_t validUpdates = 0;
    int32_t advMinQ8 = 0;
    int32_t advMaxQ8 = 0;
    int64_t advSumQ8 = 0;
    int32_t ppmMin = 0;
    int32_t ppmMax = 0;
    int64_t ppmSum = 0;
    uint32_t ppmFlips = 0;
    int32_t lastSign = 0;

    void add(bool advValid, int32_t advQ8, int32_t ppm) {
        if (updates == 0 || ppm < ppmMin) ppmMin = ppm;
        if (updates == 0 || ppm > ppmMax) ppmMax = ppm;
        ppmSum += ppm;
        ++updates;
        const int32_t sign = ppm > 0 ? 1 : (ppm < 0 ? -1 : 0);
        if (sign != 0) {
            if (lastSign != 0 && sign != lastSign) ++ppmFlips;
            lastSign = sign;
        }
        if (!advValid) return;
        if (validUpdates == 0 || advQ8 < advMinQ8) advMinQ8 = advQ8;
        if (validUpdates == 0 || advQ8 > advMaxQ8) advMaxQ8 = advQ8;
        advSumQ8 += advQ8;
        ++validUpdates;
    }

    int32_t advMeanQ8() const {
        return validUpdates == 0
            ? 0 : static_cast<int32_t>(
                      advSumQ8 / static_cast<int64_t>(validUpdates));
    }

    int32_t ppmMean() const {
        return updates == 0
            ? 0 : static_cast<int32_t>(
                      ppmSum / static_cast<int64_t>(updates));
    }

    LatenessWindow take() {
        const LatenessWindow out = *this;
        *this = LatenessWindow{};
        lastSign = out.lastSign;
        return out;
    }
};

constexpr bool parsePaceRepayEnabled(const char* text) {
    return !(text != nullptr && text[0] == '0' && text[1] == 0);
}

constexpr bool parsePaceSkipEnabled(const char* text) {
    return !(text != nullptr && text[0] == '0' && text[1] == 0);
}

enum class PaceMode : uint8_t {
    Depth,
    Lateness,
};

constexpr bool paceTextEquals(const char* a, const char* b) {
    if (a == nullptr || b == nullptr) return false;
    while (*a != 0 && *a == *b) {
        ++a;
        ++b;
    }
    return *a == *b;
}

constexpr int32_t parsePaceMaxPpm(const char* text) {
    if (!text || !*text) return LatenessPaceConfig{}.maxPpm;
    int32_t v = 0;
    for (; *text; ++text) {
        if (*text < '0' || *text > '9' || v > 100000) return LatenessPaceConfig{}.maxPpm;
        v = v * 10 + (*text - '0');
    }
    return v < 1000 ? 1000 : v > 50000 ? 50000 : v;
}

constexpr PaceMode parsePaceMode(const char* text) {
    return paceTextEquals(text, "depth") ? PaceMode::Depth
                                         : PaceMode::Lateness;
}

constexpr const char* paceModeName(const PaceMode mode) {
    return mode == PaceMode::Lateness ? "lateness" : "depth";
}

constexpr bool parsePaceLeaderSlows(const char* text) {
    return !paceTextEquals(text, "0");
}

inline constexpr uint32_t kLatenessCatchupMinFrames = 3;
inline constexpr uint32_t kLatenessCatchupMaxFrames = 8;

constexpr uint32_t parsePaceCatchupMin(const char* text) {
    if (!text || text[0] < '0' || text[0] > '9' || text[1] != '\0')
        return kLatenessCatchupMinFrames;
    return static_cast<uint32_t>(text[0] - '0');
}

struct LatenessCatchupInputs {
    bool lateValid = false;
    int32_t advQ8 = 0;
    bool frontierValid = false;
    int32_t frontierAdvantage = 0;
    bool peerSkipExpected = false;
    bool skipOwed = false;
    uint32_t minFrames = kLatenessCatchupMinFrames;
};

// hidden frames the trailing side may run now: below the threshold the drift is the only correction, or the two fight
constexpr uint32_t latenessCatchupAllowance(const LatenessCatchupInputs& in) {
    if (in.minFrames == 0u) return kLatenessCatchupMaxFrames;
    if (in.peerSkipExpected || in.skipOwed) return 0u;
    int32_t behind = 0;
    if (in.lateValid) behind = -in.advQ8 / kLatenessQ8One;
    else if (in.frontierValid) behind = -in.frontierAdvantage;
    if (behind < static_cast<int32_t>(in.minFrames)) return 0u;
    const uint32_t over =
        static_cast<uint32_t>(behind) - (in.minFrames - 1u);
    return over > kLatenessCatchupMaxFrames ? kLatenessCatchupMaxFrames : over;
}

inline constexpr int64_t kLatenessPaceUpdateUs = 66000;
inline constexpr uint32_t kLatenessBatchClearHiddenFrames = 2;

// one hidden frame per batch several times a second must not clear: the ring would never reach its minimum
constexpr bool latenessBatchInvalidatesSamples(const uint32_t hiddenFrames) {
    return hiddenFrames >= kLatenessBatchClearHiddenFrames;
}

class LatenessUpdateGate {
public:
    void reset() { *this = LatenessUpdateGate{}; }

    bool due(int64_t nowUs, int64_t intervalUs = kLatenessPaceUpdateUs) {
        if (_armed && nowUs - _lastUs < intervalUs && nowUs - _lastUs >= 0)
            return false;
        _armed = true;
        _lastUs = nowUs;
        return true;
    }

private:
    bool _armed = false;
    int64_t _lastUs = 0;
};

}
