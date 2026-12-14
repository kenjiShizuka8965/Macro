// Compile check for the designed-but-not-yet-implemented interfaces (networking, local players,
// split-screen, spatial audio), plus tests of the parts that are implemented (layout helper, codecs).
#include <cstdio>
#include "macro/input/LocalPlayers.hpp"
#include "macro/net/INetTransport.hpp"
#include "macro/net/Replication.hpp"
#include "macro/net/Session.hpp"
#include "macro/core/render/Viewports.hpp"
#include "macro/core/audio/ISpatialAudio.hpp"
#include "macro/audio/AudioVoiceMixer.hpp"

using namespace macro;

// Split-screen layouts are constexpr: checked at compile time.
static_assert(SplitScreenRegions(1)[0].max.x == 1.0f);
static_assert(SplitScreenRegions(2)[0].max.x == 0.5f && SplitScreenRegions(2)[1].min.x == 0.5f);         // left | right
static_assert(SplitScreenRegions(2, SplitLayout::Horizontal)[0].min.y == 0.5f);                          // top / bottom
static_assert(SplitScreenRegions(4)[3].min.x == 0.5f && SplitScreenRegions(4)[3].max.y == 0.5f);         // bottom-right

namespace {
struct TestPose {
    float x, y;
};
} // namespace

int RunInterfaceTests() {
    int failures = 0;
    // A raw codec round-trips a component; a truncated packet is rejected rather than over-read.
    const net::ComponentCodec codec = net::RawCodec<TestPose>();
    TestPose a{1.5f, -2.0f}, b{};
    net::BitWriter w;
    codec.write(&a, w);
    net::BitReader r(w.Bytes());
    if (!codec.read(&b, r) || b.x != a.x || b.y != a.y || codec.changed(&a, &b)) { ++failures, std::printf("FAILED: codec round trip\n"); }
    net::BitReader truncated(w.Bytes().first(4));
    if (codec.read(&b, truncated)) { ++failures, std::printf("FAILED: truncated packet accepted\n"); }
    return failures;
}
