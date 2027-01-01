// SPDX-License-Identifier: Apache-2.0
// Mirrors the Windows master volume / mute onto the AirPlay receiver.
#pragma once

#include <cmath>

struct VolumeSync {
    float lastScalar = -1.0f;
    bool  receiverMuted = false;

    struct Result {
        int  percent;   // what the receiver should be set to
        bool remute;    // the PC speakers must be muted again
    };

    // scalar: Windows volume 0..1. muted: Windows mute state.
    // speakersHeldMuted: the bridge itself keeps this endpoint muted while
    // streaming, so an unmute there means the user pressed a volume/mute key.
    Result update(float scalar, bool muted, bool speakersHeldMuted) {
        bool remute = false;
        if (!speakersHeldMuted) {
            receiverMuted = muted;
        } else if (!muted) {
            const bool sameLevel = lastScalar >= 0 && std::fabs(scalar - lastScalar) < 0.005f;
            receiverMuted = sameLevel ? !receiverMuted : false;   // mute key : volume change
            remute = true;
        } else if (lastScalar >= 0 && std::fabs(scalar - lastScalar) >= 0.005f) {
            receiverMuted = false;
        }
        lastScalar = scalar;
        return {receiverMuted ? 0 : static_cast<int>(std::lround(scalar * 100.0f)), remute};
    }
};
