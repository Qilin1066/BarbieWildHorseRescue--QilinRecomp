#pragma once

#include <cstdint>
#include <iostream>
#include <limits>
#include <optional>

namespace qilin::host::file_io {

enum class WriteAccess { None, AppendOnly, Positional };

inline WriteAccess write_access(uint32_t granted_access) {
    if (granted_access & 0x2) return WriteAccess::Positional;  // FILE_WRITE_DATA
    if (granted_access & 0x4) return WriteAccess::AppendOnly;  // FILE_APPEND_DATA
    return WriteAccess::None;
}

inline std::ios::openmode open_mode(WriteAccess access) {
    auto mode = std::ios::binary | std::ios::in;
    if (access != WriteAccess::None) mode |= std::ios::out;
    return mode;
}

// Measures the already open stream and leaves its underlying cursor
// unspecified. The caller can then seek while retaining its guest cursor.
inline std::optional<uint64_t> stream_size(std::istream& stream) {
    stream.clear();
    stream.seekg(0, std::ios::end);
    const auto end = stream.tellg();
    stream.clear();
    if (end < 0) return std::nullopt;
    return static_cast<uint64_t>(end);
}

constexpr uint64_t kAppendOffset = std::numeric_limits<uint64_t>::max();

inline uint64_t write_offset(WriteAccess access, uint64_t requested) {
    return access == WriteAccess::AppendOnly ? kAppendOffset : requested;
}

// Whether a disk with `available` bytes free has room for a save of `size`
// bytes to be written again (its history copy first, then the new bytes),
// with a margin for the file system's own records: a save truncated on a
// disk without that room was left empty when its bytes then didn't fit.
inline bool room_to_replace(uint64_t size, uint64_t available) {
    constexpr uint64_t margin = 64 * 1024;
    return available >= margin && available - margin >= size;
}

// Whether an NTSTATUS failed outright (severity "error"): a call that fails
// at once queues no completion APC, as the I/O manager queues one only for
// a request it accepted.
inline bool failed_at_once(uint32_t status) { return (status >> 30) == 3; }

inline bool flush(std::ostream& stream) {
    // A preceding read may have reached EOF; that is not a flush failure.
    if (stream.eof() && !stream.bad()) stream.clear();
    stream.flush();
    return bool(stream);
}

// NtWriteFile's all-ones offset means append. Return the resolved offset
// so the caller advances its file position from the actual end of file.
inline bool write(std::iostream& stream, uint64_t& offset, const char* bytes, uint32_t length) {
    if (length && !bytes) return false;
    stream.clear();
    uint64_t target = offset;
    if (target == kAppendOffset) {
        stream.seekp(0, std::ios::end);
        const std::streamoff end = stream.tellp();
        if (end < 0 || !stream) return false;
        target = static_cast<uint64_t>(end);
    }
    if (target > static_cast<uint64_t>(std::numeric_limits<std::streamoff>::max()) - length) return false;
    if (!stream.seekp(static_cast<std::streamoff>(target))) return false;
    if (length) stream.write(bytes, length);
    if (!flush(stream)) return false;
    offset = target;
    return true;
}

}  // namespace qilin::host::file_io
