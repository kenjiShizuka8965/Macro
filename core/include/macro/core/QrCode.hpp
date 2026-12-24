#pragma once
// QR codes (ISO/IEC 18004), encoder only: byte mode, versions 1-40, error correction L / M / Q / H, the mask with the
// lowest penalty (or a forced one). Enough for invite codes and links a phone camera can scan.
//
//   QrCode q;
//   if (EncodeQr(AsBytes("macro://join/ABCD-1234"), q)) { for (y...) for (x...) q.Dark(x, y) ? black : white; }
//   (draw a quiet zone of 4 light modules around it)
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace macro {

enum class QrEcc : std::uint8_t { L, M, Q, H }; ///< ~7 / 15 / 25 / 30 % of the symbol can be damaged

struct QrCode {
    int version = 0;  ///< 1..40
    int size = 0;     ///< modules per side: 17 + 4 * version
    int mask = -1;    ///< 0..7
    QrEcc ecc = QrEcc::M;
    std::vector<std::uint8_t> modules; ///< size * size, 1 = dark
    bool Dark(int x, int y) const { return x >= 0 && y >= 0 && x < size && y < size && modules[std::size_t(y * size + x)] != 0; }
};

/// Encodes `data` in byte mode at the smallest version in [minVersion, maxVersion] that fits; mask -1 picks the best.
/// False if it does not fit in maxVersion.
bool EncodeQr(std::span<const std::uint8_t> data, QrCode& out, QrEcc ecc = QrEcc::M, int minVersion = 1, int maxVersion = 40, int mask = -1);
inline bool EncodeQr(std::string_view text, QrCode& out, QrEcc ecc = QrEcc::M) {
    return EncodeQr({reinterpret_cast<const std::uint8_t*>(text.data()), text.size()}, out, ecc);
}

} // namespace macro
