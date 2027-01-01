#include "volume_sync.h"
#include <cstdio>

#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d\n", __LINE__); return 1; } } while (0)

int main() {
    VolumeSync s;                                   // speakers held muted
    CHECK(s.update(0.5f, true, true).percent == 50);
    auto r = s.update(0.6f, false, true);           // volume up
    CHECK(r.percent == 60 && r.remute);
    r = s.update(0.6f, false, true);                // mute key
    CHECK(r.percent == 0 && r.remute);
    CHECK(s.update(0.6f, true, true).percent == 0); // stays muted
    CHECK(s.update(0.6f, false, true).percent == 60);
    VolumeSync t;                                   // virtual-cable takeover
    CHECK(t.update(0.3f, false, false).percent == 30);
    r = t.update(0.3f, true, false);
    CHECK(r.percent == 0 && !r.remute);
    std::printf("OK\n");
    return 0;
}
