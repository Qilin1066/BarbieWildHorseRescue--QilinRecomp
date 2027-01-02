// The game's saves, and those of a real Xbox among them.
//
// save.dat is a header of 0x24 bytes, then the game's own data: the format (4),
// a CRC of the data, the file's whole size, a zero, and XAPI's signature over
// header (its signature zeros) and data. Loading, the game (0x1296BD) works
// out the CRC and then the signature, and takes the save for corrupt where
// either differs. The signature is made with the kernel's XboxSignatureKey, a
// secret of the console's (zeros in this runtime, kernel_crypto.cpp): so a
// save copied from an Xbox was corrupt here, whole as it was. By the time the
// signature is looked at the CRC has held, which a damaged file's doesn't: one
// with a signature of some kind is a console's, and is taken.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <utility>

namespace qilin::host::console_save {

inline constexpr uint32_t kSignature = 20;
using Signature = std::array<uint8_t, kSignature>;

enum class Kind { Own, Console, Damaged };

// What a save whose CRC holds is, by the signature in its header and the one worked out here.
inline Kind judge(const Signature& read, const Signature& own) {
    if (read == own) return Kind::Own;
    return std::ranges::all_of(read, [](uint8_t b) { return b == 0; }) ? Kind::Damaged : Kind::Console;
}

// Tells a load that ended in "corrupt" from the frames after it, which still say so.
class CorruptSeen {
public:
    bool operator()(uint32_t state) { return std::exchange(was_, state == kCorrupt) != (state == kCorrupt) && was_; }

private:
    static constexpr uint32_t kCorrupt = 0x19;
    bool was_ = false;
};

}  // namespace qilin::host::console_save
