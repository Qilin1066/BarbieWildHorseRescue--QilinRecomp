#include "file_io.hpp"

#include <cstdio>
#include <limits>
#include <sstream>
#include <streambuf>

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", what); ++failures; }
}
struct FlushFailure : std::stringbuf {
    int sync() override { return -1; }
};
}  // namespace

int main() {
    namespace io = qilin::host::file_io;
    const auto delete_only = io::write_access(0x10000);
    const auto append_only = io::write_access(0x4);
    const auto full_write = io::write_access(0x6);
    check(delete_only == io::WriteAccess::None && !(io::open_mode(delete_only) & std::ios::out),
          "delete permission alone does not open the stream for data writes");
    check(append_only == io::WriteAccess::AppendOnly && (io::open_mode(append_only) & std::ios::out),
          "append-only permission opens the stream for writes");
    check(full_write == io::WriteAccess::Positional && io::write_offset(full_write, 1) == 1,
          "positional write permission takes precedence over append permission");
    std::stringstream journal("old", std::ios::in | std::ios::out | std::ios::binary);
    uint64_t journal_offset = io::write_offset(append_only, 0);
    check(io::write(journal, journal_offset, "new", 3) && journal_offset == 3 && journal.str() == "oldnew",
          "an append-only write at offset zero preserves existing bytes");

    std::stringstream file("old", std::ios::in | std::ios::out | std::ios::binary);
    uint64_t offset = std::numeric_limits<uint64_t>::max();
    check(io::write(file, offset, "new", 3), "append succeeds");
    check(offset == 3 && file.str() == "oldnew", "append resolves the end of file");
    offset = 1;
    check(io::write(file, offset, "X", 1) && file.str() == "oXdnew", "explicit offset still works");
    offset = std::numeric_limits<uint64_t>::max() - 2;
    check(!io::write(file, offset, "bad", 3) && file.str() == "oXdnew", "invalid offset does not write");
    check(io::flush(file), "ordinary flush succeeds");
    std::istringstream empty_file;
    check(io::stream_size(empty_file) == 0, "empty streams report a successful zero length");
    check(io::stream_size(file) == 6, "measures the open stream");
    file.seekg(0);
    char bytes[16]{};
    file.read(bytes, sizeof bytes);
    check(file.eof() && io::stream_size(file) == 6, "size query works after EOF");
    file.seekg(0);
    file.read(bytes, sizeof bytes);
    check(file.eof() && io::flush(file), "read EOF does not turn into a flush failure");
    FlushFailure buffer;
    std::iostream broken(&buffer);
    check(!io::flush(broken), "flush failure reaches the caller");
    broken.clear();
    offset = 0;
    check(!io::write(broken, offset, "save", 4), "write is unsuccessful if its flush fails");
    offset = io::kAppendOffset;
    check(!io::write(broken, offset, "save", 4) && offset == io::kAppendOffset,
          "an unsuccessful append does not resolve the caller's requested offset");
    offset = 0;
    check(!io::write(file, offset, nullptr, 1) && file.str() == "oXdnew",
          "a nonempty write requires a buffer");
    check(io::write(file, offset, nullptr, 0) && file.str() == "oXdnew",
          "an empty write never reads a buffer");
    check(io::room_to_replace(1000, 1000 + 64 * 1024) && !io::room_to_replace(1000, 999 + 64 * 1024) && !io::room_to_replace(0, 100),
          "a save is rewritten only where its bytes and the file system's margin fit");
    check(io::failed_at_once(0xC0000011u) && io::failed_at_once(0xC000007Fu) && !io::failed_at_once(0) &&
              !io::failed_at_once(0x80000005u) && !io::failed_at_once(0x40000000u),
          "only an error status counts as a request refused at once (no completion APC)");
    return failures ? 1 : 0;
}
