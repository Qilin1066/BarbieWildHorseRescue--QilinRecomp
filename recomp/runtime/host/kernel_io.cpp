// The kernel's I/O manager and object namespace, over host directories.
//
// Devices: \Device\CdRom0 is the extracted game disc (read-only); the hard
// disk's partitions, \Device\Harddisk0\Partition1..6, are directories under
// the runtime's data directory, created when first used. Symbolic links
// (\??\D: and the other drive letters XAPI makes) map names onto those.
// Paths are case-insensitive, as on the Xbox's FATX and the disc's XDVDFS:
// each component is matched exactly first, then case-insensitively.
//
// Every Nt* function here follows the kernel's documented behaviour on the
// guest's own structures (OBJECT_ATTRIBUTES, IO_STATUS_BLOCK, the
// information classes), and I/O completes synchronously. Anything the game
// asks for that isn't modelled yet stops the runtime with its name.
#include <set>
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

#include "found_files.hpp"
#include "log.hpp"
#include "mods.hpp"
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

#include "host.hpp"
#include "file_io.hpp"
#include "held_save.hpp"
#include "disc_order.hpp"
#include "earlier_saves.hpp"
#include "file_store.hpp"
#include "file_worker.hpp"
#include "path.hpp"
#include "sched.hpp"
#include "short_memory.hpp"
#include "strf.hpp"

namespace qilin::host {
namespace fs = std::filesystem;
namespace {
std::atomic<uint64_t> g_io_ns{0};  // time spent reading the game's files, for the long-frame log
DiscOrder& disc_order() {
    static DiscOrder& order = *new DiscOrder;  // (threads may still use it as the program ends)
    return order;
}
std::atomic<int> g_game_reads{0};                                 // reads of the game's in progress
std::atomic<std::chrono::steady_clock::rep> g_last_game_read{0};  // when its last one ended
// Reads on handles opened for asynchronous I/O (no FILE_SYNCHRONOUS_IO_*),
// which the console would complete later (STATUS_PENDING), by how the
// caller would learn of it: an event, an APC, neither (the status block
// polled, or the file object waited on). For the run's summary.
std::array<std::atomic<uint64_t>, 3> g_async_reads{};

// ---------------------------------------------------------------- statuses
constexpr uint32_t kSuccess = 0, kNoMoreFiles = 0x80000006, kBufferOverflow = 0x80000005,
                   kInfoLengthMismatch = 0xC0000004, kInvalidHandle = 0xC0000008, kInvalidParameter = 0xC000000D,
                   kInvalidInfoClass = 0xC0000003,
                   kNoSuchFile = 0xC000000F, kInvalidDeviceRequest = 0xC0000010, kBufferTooSmall = 0xC0000023, kEndOfFile = 0xC0000011,
                   kAccessDenied = 0xC0000022, kObjectTypeMismatch = 0xC0000024, kDiskFull = 0xC000007F, kObjectNameInvalid = 0xC0000033, kNameNotFound = 0xC0000034,
                   kNameCollision = 0xC0000035, kPathNotFound = 0xC000003A, kDeletePending = 0xC0000056, kWriteProtected = 0xC00000A2,
                   kFileIsADirectory = 0xC00000BA, kNotSameDevice = 0xC00000D4, kDirectoryNotEmpty = 0xC0000101,
                   kNotADirectory = 0xC0000103;

uint32_t filesystem_status(const std::error_code& ec, uint32_t missing = kPathNotFound) {
    if (ec == std::errc::no_such_file_or_directory) return missing;
    if (ec == std::errc::not_a_directory) return kNotADirectory;
    if (ec == std::errc::directory_not_empty) return kDirectoryNotEmpty;
    // A full disk is the game's "disk full", not "access denied" (XAPI's
    // ERROR_DISK_FULL), which a save screen tells apart.
    if (ec == std::errc::no_space_on_device || ec == std::errc::file_too_large) return kDiskFull;
    return kAccessDenied;
}

// A stream that failed with `error` (errno), writing `bytes` to `file`: a
// full disk (or a full quota) is the game's "disk full", which its save
// screens tell apart from a refusal; a stream that doesn't say why is
// judged by the room left beside the file.
uint32_t stream_failure(int error, const fs::path& file, uint64_t bytes) {
    if (error == ENOSPC) return kDiskFull;
#if defined(EDQUOT)
    if (error == EDQUOT) return kDiskFull;
#endif
    std::error_code ec;
    const fs::space_info space = fs::space(file.parent_path(), ec);
    return !ec && space.available < std::max<uint64_t>(bytes, 1) ? kDiskFull : kAccessDenied;
}

// `attempt` made again for up to half a second while `held` says another
// program holds the file: on Windows an antivirus, the search indexer or a
// sync client (a data folder kept in a synced folder) opens a file just
// written for a moment without sharing it, and the game's save failed over
// it. Elsewhere nothing holds a file that way and `held` is false.
template <class Attempt, class Held>
bool retry_while_held(Attempt attempt, Held held) {
    for (int tries = 0;; ++tries) {
        if (attempt()) return true;
        if (tries == 50 || !held()) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}
bool held_error([[maybe_unused]] const std::error_code& ec) {
#if defined(_WIN32)
    return ec.category() == std::system_category() &&
           (ec.value() == ERROR_SHARING_VIOLATION || ec.value() == ERROR_LOCK_VIOLATION);
#else
    return false;
#endif
}
// After a stream's open failed: whether the system's reason was another
// program holding the file.
bool open_was_held() {
#if defined(_WIN32)
    const DWORD error = GetLastError();
    return error == ERROR_SHARING_VIOLATION || error == ERROR_LOCK_VIOLATION;
#else
    return false;
#endif
}
bool remove_file(const fs::path& path, std::error_code& ec) {
    return retry_while_held([&] { return fs::remove(path, ec), !ec; }, [&] { return held_error(ec); });
}
void rename_held(const fs::path& from, const fs::path& to, std::error_code& ec) {
    retry_while_held([&] { return fs::rename(from, to, ec), !ec; }, [&] { return held_error(ec); });
}

// A file the game couldn't open, write, read or delete, with the system's
// reason, said once for each file and act: the game's own message (or a
// save that just isn't there later) gives a player asking for help nothing
// to pass on. By its name on the console's disk, which holds no profile path.
void note_failure(const std::string& object, const char* act, const std::string& why) {
    // Never destroyed: a read or write that gave the processor up may fail
    // after the guest has ended the program (std::exit).
    static auto* mutex = new std::mutex;
    static auto* said_once = new std::set<std::string>;
    std::set<std::string>& said = *said_once;
    const std::lock_guard lock(*mutex);
    if (said.size() < 200 && said.insert(std::string(act) + "|" + object).second)
        std::fprintf(stderr, "qilin: %s %s failed: %s\n", act, object.c_str(), why.c_str());
}
std::string reason(int error) { return error ? std::generic_category().message(error) : std::string("the system gave no reason"); }

// The file's bytes on the disk itself, not only in the system's cache, and
// on POSIX its name in its folder: a power cut in the seconds after the
// game said "saved" left the save empty or half old.
bool sync_file(const fs::path& path) {
#if defined(_WIN32)
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND;  // deleted meanwhile: nothing to keep
    const bool synced = FlushFileBuffers(file) != 0;
    CloseHandle(file);
    return synced;
#else
    const auto sync = [](const fs::path& p) {
        const int fd = ::open(p.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) return errno == ENOENT;
        int result;
#if defined(__APPLE__)
        // (fsync there only hands the bytes to the drive, whose cache a power cut empties.)
        if (::fcntl(fd, F_FULLFSYNC) == 0) {
            ::close(fd);
            return true;
        }
#endif
        do result = ::fsync(fd);
        while (result == -1 && errno == EINTR);
        ::close(fd);
        return result == 0;
    };
    const bool synced = sync(path);
    (void)sync(path.parent_path());
    return synced;
#endif
}

// The closer's work asked for and not yet done, for settle_file_work.
std::atomic<int> g_file_work{0};

rt::Mem mem(const rt::Context& c) { return rt::Mem{c.mem, c.mem_size}; }
uint32_t ld(const rt::Context& c, uint32_t a) { return rt::ld32(mem(c), a, 0); }
void st(const rt::Context& c, uint32_t a, uint32_t v) { rt::st32(mem(c), a, v, 0); }
void st64(const rt::Context& c, uint32_t a, uint64_t v) { rt::st64(mem(c), a, v, 0); }

// A question or a request the kernel's own answer to isn't modelled: refused as
// the kernel refuses one it doesn't know, which a game must be ready for, and
// said once for each. (It ended the game. The Simpsons: Road Rage's.)
void refused(const char* fn, const char* what, uint32_t number) {
    static std::set<std::pair<std::string, uint32_t>> said;
    if (said.emplace(fn, number).second) std::fprintf(stderr, "qilin: %s: %s %#x isn't known here: refused\n", fn, what, number);
}
[[noreturn]] void unmodelled(const char* fn, const std::string& what) {
    static std::string why;
    why = strf("%s: %s isn't modelled yet", fn, what.c_str());
    rt::trap(0, why.c_str());
}

// An ANSI_STRING / OBJECT_STRING: Length, MaximumLength, Buffer.
std::string ansi(const rt::Context& c, uint32_t s) {
    if (!s) return {};
    const uint32_t len = rt::ld16(mem(c), s, 0), buf = ld(c, s + 4);
    std::string out(len, '\0');
    for (uint32_t k = 0; k < len; ++k) out[k] = char(rt::ld8(mem(c), buf + k, 0));
    return out;
}

std::string lower(std::string_view s) {
    std::string out(s);
    for (char& ch : out) ch = char(std::tolower(static_cast<unsigned char>(ch)));
    return out;
}

bool same_host_path(const fs::path& a, const fs::path& b) {
#if defined(_WIN32)
    return a == b || lower(qilin::utf8_path(a)) == lower(qilin::utf8_path(b));
#else
    return a == b;
#endif
}

// ---------------------------------------------------------------- namespace
// The retail hard disk: 8 GB, partitioned by the kernel's fixed table.
// Partition0 is the whole disk; its first 512 KB (sectors 0-0x3FF) are the
// configuration area, which holds the cache partition database (sector 4).
constexpr uint64_t kDiskBytes = 0x1DD156000ull, kConfigArea = 0x80000;
struct PartitionGeometry {
    uint64_t offset, size;
};
constexpr PartitionGeometry kPartitions[7] = {
    {0, kDiskBytes},                 // 0: the whole disk
    {0xABE80000ull, 0x1312D6000ull}, // 1: E:, title and user data
    {0x8CA80000ull, 0x1F400000ull},  // 2: C:, the system
    {0x00080000ull, 0x2EE00000ull},  // 3-5: X:, Y:, Z:, the title caches
    {0x2EE80000ull, 0x2EE00000ull},
    {0x5DC80000ull, 0x2EE00000ull},
    {0x1DD156000ull, 0},             // 6: F:, past the retail disk's end
};

struct Device {
    std::string name;  // lower case, no trailing backslash
    fs::path root;     // a directory; for partition0, the configuration area's file
    bool writable;
    int partition = -1;  // -1: the disc; 0-6: a hard disk partition
    fs::path header;     // partitions 1-6: the FATX volume header the last format wrote
};
std::vector<Device>& devices() {
    static auto* d = new std::vector<Device>;  // never destroyed: a read may still be under way at exit (io_lock)
    return *d;
}
// A save's failure on the screen too, with the reason (the saves are partition 1's, the console's E:).
void save_failed(const Device& device, const fs::path& path, const std::string& why) {
    if (device.partition == 1) saves::unread_saves().failed(path, why);
}
std::set<fs::path>& made_roots() {  // partition folders made this run (resolve)
    static std::set<fs::path> m;
    return m;
}
std::map<std::string, std::string>& links() {  // lower-case link name -> target
    static std::map<std::string, std::string> l;
    return l;
}

// The host path for one component under `dir`: the exact name if it exists,
// else a case-insensitive match, else the name as given (for creating).
fs::path child(const fs::path& dir, const std::string& name) {
    fs::path p = dir / name;
    std::error_code ec;
    if (fs::exists(p, ec)) return p;
#ifdef _WIN32
    // Windows' own lookup ignores case already (NTFS's folders are case-
    // insensitive unless made otherwise): a scan would only repeat the miss,
    // a whole folder read each time the game asks for a file it hasn't
    // written yet. (From GBTGhoulies.)
    return p;
#endif
    const std::string want = lower(name);
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
        if (lower(qilin::utf8_path(it->path().filename())) == want) return it->path();
    return p;
}

struct Resolved {
    const Device* device = nullptr;
    fs::path host;          // empty for the device itself
    std::string object;     // the full object name, after links
};

// A file the game looks for on a read-only device (the disc) that isn't in
// the game folder: said once, since a folder copied without it shows up
// as the game's disc-error screen. The first one says what to do about it.
void note_missing(const Resolved& r) {
    static std::set<std::string> said;
    if (r.device && !r.device->writable && said.insert(r.object).second)
        std::printf("qilin_run: %s isn't in the game folder%s\n", r.object.c_str(),
                    said.size() == 1 ? " (if the game shows a disc error, extract the whole disc again: every file and folder, "
                                       "not only default.xbe)"
                                     : "");
}

// Files the disc doesn't have, and the file there that stands in for each
// (add_disc_fallback): lower-case file name -> its stand-in's name.
std::map<std::string, std::string>& disc_fallbacks() {
    static std::map<std::string, std::string> f;
    return f;
}

// The files that stand in for the disc's (platform/mods.hpp), read as the run begins.
platform::ModFiles& mod_files() {
    static platform::ModFiles m;
    return m;
}

// A path component the host could read as something other than one name
// inside its directory: a host separator ('/' anywhere, "C:" on Windows,
// whose ':' also names an NTFS stream), a NUL the host would end the name
// at, a run of dots ("..." is a name to neither FATX nor the disc, and
// Windows trims trailing dots), or, on Windows, a device name (CON, NUL,
// COM1, ...) that opens the device rather than a file. FATX and the disc's
// file system allow none of these, so the game's own names never are.
bool host_unsafe(std::string_view comp) {
    if (comp.find_first_of(std::string_view("/:\0", 3)) != std::string_view::npos) return true;
    if (comp.find_first_not_of('.') == std::string_view::npos) return comp.size() > 1;  // "." is handled by the caller
#if defined(_WIN32)
    if (comp.ends_with('.') || comp.ends_with(' ')) return true;  // Win32 trims these suffixes.
    std::string stem = lower(comp.substr(0, comp.find('.')));
    while (!stem.empty() && stem.back() == ' ') stem.pop_back();
    if (stem == "con" || stem == "prn" || stem == "aux" || stem == "nul" || stem == "conin$" || stem == "conout$") return true;
    if (stem.size() == 4 && (stem.starts_with("com") || stem.starts_with("lpt")) && stem[3] >= '0' && stem[3] <= '9') return true;
#endif
    return false;
}

// An object name, relative to `root` (an object name too) if it isn't
// absolute, through symbolic links to a device and a host path. A name that
// can't be resolved sets *status: STATUS_OBJECT_PATH_NOT_FOUND for a ".."
// (never above the device's directory) or a name on no device,
// STATUS_OBJECT_NAME_INVALID for a component the host would read as more
// than one name (host_unsafe).
std::optional<Resolved> resolve(std::string name, const std::string& root, uint32_t* status) {
    if (!root.empty() && (name.empty() || name[0] != '\\')) name = root + (root.back() == '\\' ? "" : "\\") + name;
    for (int depth = 0; depth < 8; ++depth) {  // a link may point at another link
        const std::string low = lower(name);
        bool changed = false;
        for (const auto& [link, target] : links())
            if (low.starts_with(link) && (low.size() == link.size() || low[link.size()] == '\\')) {
                name = target + name.substr(link.size());
                changed = true;
                break;
            }
        if (!changed) break;
    }
    const std::string low = lower(name);
    for (const Device& d : devices()) {
        if (!low.starts_with(d.name) || (low.size() > d.name.size() && low[d.name.size()] != '\\')) continue;
        Resolved r{&d, {}, name};
        const std::string rest = name.substr(d.name.size());
        // Partitions are directories made on first use (once a run: a format
        // empties one but keeps it, and each look was several system calls
        // on every file the game opened or asked about).
        std::error_code ec;
        if (d.partition >= 0) {
            const fs::path folder = d.partition > 0 ? d.root : d.root.parent_path();
            if (!made_roots().contains(folder)) {
                fs::create_directories(folder, ec);
                if (!ec) made_roots().insert(folder);
                ec.clear();
            }
        }
        if (rest.empty()) return r;  // the device object itself: no host path
        fs::path p = d.root;         // "\\": the volume's root directory
        size_t at = 0;
        while (at < rest.size()) {
            if (rest[at] == '\\') {
                ++at;
                continue;
            }
            const size_t end = rest.find('\\', at);
            const std::string comp = rest.substr(at, end == std::string::npos ? std::string::npos : end - at);
            if (comp == "..") {  // never leave the device's directory
                *status = kPathNotFound;
                return std::nullopt;
            }
            if (host_unsafe(comp)) {
                *status = kObjectNameInvalid;
                return std::nullopt;
            }
            if (comp != ".") p = child(p, comp);
            at = end == std::string::npos ? rest.size() : end;
        }
        if (!d.writable && !fs::exists(p, ec))
            if (const auto it = disc_fallbacks().find(lower(qilin::utf8_path(p.filename()))); it != disc_fallbacks().end())
                p = child(p.parent_path(), it->second);
        if (!d.writable)
            if (const auto* mod = mod_files().find(DiscOrder::name(p, d.root)); mod && fs::exists(mod->path, ec)) p = mod->path;
        r.host = p;
        return r;
    }
    *status = kPathNotFound;
    return std::nullopt;
}

// ---------------------------------------------------------------- handles
struct Handle {
    enum class Kind { Device, File, Directory, Link } kind;
    explicit Handle(Kind k) : kind(k) {}
    const Device* device = nullptr;
    fs::path host;
    std::string object;  // object name, for relative opens
    std::unique_ptr<std::fstream> file;
    uint64_t position = 0;
    uint32_t granted_access = 0, mode = 0;
    // A file on a read-only device (the disc): its size, asked of the host
    // at its first read (two calls to the file system for every read before).
    std::optional<uint64_t> fixed_size;
    uint64_t disc_stream_position = 0;  // where the stream's last read left it (consecutive reads keep its buffer)
    bool writable = false, write_attributes = false, delete_on_close = false;
    // delete_requested: the file is delete-pending now (FileDispositionInformation,
    // or a FILE_DELETE_ON_CLOSE handle to it has closed). FILE_DELETE_ON_CLOSE
    // alone does not make it pending while that handle stays open.
    bool delete_requested = false;
    // write_error: a write or flush failed (with this status: a full disk
    // stays "disk full"), and every write, flush and the close after it fail
    // too; history_saved: the file's save history has its copy from before
    // this handle changed it (preserve_save); changed: its bytes or size were
    // changed through this handle, so they're synced to the disk after it.
    uint32_t write_error = kSuccess;
    bool history_saved = false, changed = false;
    bool had_content = false;  // a save that was there, not empty, before this handle changed it
    fs::path change_path;      // the save's own path as this handle began to change it (a rename moves host),
    uint64_t change = 0;       // and that change's number (begin_change)
    bool formatting = false;  // a raw partition handle that has written a FATX volume header
    std::vector<fs::directory_entry> entries;  // directory enumeration, filled on first query
    size_t cursor = 0;
    bool scanned = false, returned = false;  // returned: an entry has matched since the scan began
    std::string mask;
};
std::map<uint32_t, Handle>& handles() {
    static auto* h = new std::map<uint32_t, Handle>;  // never destroyed: a read may still be under way at exit (io_lock)
    return *h;
}

// The I/O manager's state (the handles, the devices, the links) belonged to
// whichever thread held the processor. A file read now gives the processor
// up for the host's read (sched::Blocking), so another guest thread can make
// an I/O call meanwhile: every one takes this lock (serialised, kIo), and the
// read keeps it until it is done with its handle. A thread that holds it
// never waits for the processor (the read lets it go first), so a call that
// waits for it, holding the processor, waits only for the host's read.
sched::TurnLock& io_lock() {
    static auto* m = new sched::TurnLock;  // never destroyed, as handles()
    return *m;
}
thread_local std::unique_lock<sched::TurnLock>* t_io_lock = nullptr;  // the calling thread's, in a serialised call
uint32_t new_handle(Handle h) {
    uint32_t v = 4;
    while (handles().contains(v)) v += 4;
    handles().emplace(v, std::move(h));
    return v;
}
Handle* find(uint32_t h) {
    auto it = handles().find(h);
    return it == handles().end() ? nullptr : &it->second;
}

bool delete_pending(const fs::path& path) {
    return std::ranges::any_of(handles(), [&](const auto& item) {
        return item.second.delete_requested && same_host_path(item.second.host, path);
    });
}

// The note of a change to a save under way, in the save's folder of the
// history. The game empties a save as it opens it and then writes the new one,
// so a power cut, a crash or a task ended in between left a piece of a save, or
// nothing, where a good one had been. The note holds a whole state of the save,
// for the next start to go back to (recover_cut_saves): as it was before the
// change and, once the game has closed the new one, that one. It goes when the
// new save is on the disk itself. A line, "qilin change", before or written,
// the size and the hash of the bytes that follow it.
constexpr const char* kChangeNote = ".changing";
constexpr uint64_t kMostNoted = 16u << 20;  // of a larger file none is kept

uint64_t save_hash(std::string_view bytes) {
    uint64_t h = 14695981039346656037ull;
    for (const char b : bytes) h = (h ^ uint8_t(b)) * 1099511628211ull;
    return h;
}
bool all_zeros(std::string_view bytes) { return bytes.find_first_not_of('\0') == std::string_view::npos; }

struct ChangeNote {
    bool written = false;
    std::string bytes;
};
std::optional<ChangeNote> parse_note(std::string_view text) {
    const size_t line = text.find('\n');
    if (line == std::string_view::npos || line > 80) return std::nullopt;
    char what[9] = "";
    unsigned long long size = 0, hash = 0;
    if (std::sscanf(std::string(text.substr(0, line)).c_str(), "qilin change %8s %llu %llx", what, &size, &hash) != 3) return std::nullopt;
    const std::string_view state = what, bytes = text.substr(line + 1);
    if ((state != "before" && state != "written") || bytes.size() != size || save_hash(bytes) != hash) return std::nullopt;
    return ChangeNote{state == "written", std::string(bytes)};
}

// On the closer's thread, but for a copy made on the game's (preserve_save),
// when the closer rests.
class SaveNotes {
public:
    // Before a change: `bytes` as they were. A change begun and never finished
    // (a save cut off, and not put back) keeps the note it has: what is there
    // now is a piece.
    void begin(const fs::path& folder, const std::string& bytes) {
        const std::lock_guard lock(mutex_);
        if (changing_.contains(folder) || all_zeros(bytes)) return;
        if (write(folder, bytes, false)) changing_.insert(folder);
        else remove(folder);  // (an old one says nothing of this change)
    }
    // Closed by the game with these bytes, not yet synced.
    void written(const fs::path& folder, const std::string& bytes) {
        const std::lock_guard lock(mutex_);
        changing_.erase(folder);
        std::error_code ec;
        fs::create_directories(folder, ec);
        if (bytes.empty() || !write(folder, bytes, true)) remove(folder);
    }
    void synced(const fs::path& folder) {
        const std::lock_guard lock(mutex_);
        if (!changing_.contains(folder)) remove(folder);
    }
    void forget(const fs::path& folder) {
        const std::lock_guard lock(mutex_);
        changing_.erase(folder);
        remove(folder);
    }
    void keep(const fs::path& folder) {  // an earlier run's, its save not put back yet
        const std::lock_guard lock(mutex_);
        changing_.insert(folder);
    }
    void new_run() {
        const std::lock_guard lock(mutex_);
        changing_.clear();
    }

private:
    static bool write(const fs::path& folder, const std::string& bytes, bool written) {
        if (bytes.size() > kMostNoted) return false;
        return platform::atomic_write(folder / kChangeNote, strf("qilin change %s %llu %016llx\n", written ? "written" : "before",
                                                                 (unsigned long long)bytes.size(), (unsigned long long)save_hash(bytes)) + bytes);
    }
    static void remove(const fs::path& folder) {
        std::error_code ec;
        remove_file(folder / kChangeNote, ec);
    }
    std::mutex mutex_;
    std::set<fs::path> changing_;
};
SaveNotes& save_notes() {
    static SaveNotes* const s = new SaveNotes;  // (never destroyed: the closer's thread may outlast the statics)
    return *s;
}

// Files the game wrote are closed on a thread of their own (from
// GBTGhoulies' 0.51.0). On Windows the close of a file just written can take
// a long time: the antivirus scans it then, and the game thread stood still
// meanwhile (0.5 s and 1.7 s in GBTGhoulies; the console's close is
// immediate). Its bytes are flushed to the system first, on the game thread,
// so a failed write is still the close's error and every later open sees
// them. What needs the file closed waits for it (wait_closed): opening the
// path to write or truncate, deleting it, formatting the partition. The rest
// (reading, its size and attributes) works on a file still open here, as a
// host file opened for sharing. A save's copy in the save history
// (preserve_save) is published there too.
class Closer {
public:
    // `sync`: a save's bytes to the disk itself after it. `history`: the folder of a
    // save that was changed, whose note goes with the sync.
    void close_later(fs::path path, std::unique_ptr<std::fstream> file, bool sync, fs::path history) {
        auto shared = std::shared_ptr<std::fstream>(std::move(file));
        later(path, [this, path, shared, sync, history] {
            shared->close();
            if (shared->fail()) std::fprintf(stderr, "qilin: closing %s failed after its bytes were written\n", qilin::utf8_path(path).c_str());
            // (Read now, before the game can open it again, which waits for this; the
            // note is written after, which it doesn't wait for.)
            if (!history.empty()) {
                std::error_code ec;
                const auto size = fs::file_size(path, ec);
                std::string bytes;
                const bool read = !ec && size <= kMostNoted && retry_while_held([&] { return platform::read_file(path, bytes); }, open_was_held);
                later(history, [history, read, bytes = std::move(bytes)] {
                    if (read) save_notes().written(history, bytes);
                    else save_notes().forget(history);  // (whole, and the one before must not come back over it)
                });
            }
            if (sync) sync_later(path, history);
        });
    }
    // `work` on the closer's thread, after what was asked before; `path` is
    // the file it makes or closes, for wait_closed.
    void later(fs::path path, std::function<void()> work) {
        std::lock_guard lock(mutex_);
        if (!thread_.joinable()) thread_ = needed_thread([this] { run(); });
        queue_.emplace_back(std::move(path), std::move(work));
        ++g_file_work;
        wake_.notify_all();
    }
    // A save's bytes synced to the disk after what was asked before (its
    // close among them). Queued under a name of its own, so opening or
    // deleting the file doesn't wait for the disk; the shutdown does.
    void sync_later(const fs::path& path, const fs::path& history = {}) {
        fs::path name = path;
        name += "|sync";
        later(std::move(name), [this, path, history] {
            if (sync_file(path)) forget_synced(history);
            else
                std::fprintf(stderr, "qilin: %s couldn't be synced to the disk (%s)\n", qilin::utf8_path(path.filename()).c_str(),
                             reason(errno).c_str());
        });
    }
    // Until no close of `path` (empty: of any file) is waiting or running.
    void wait_closed(const fs::path& path) {
        std::unique_lock lock(mutex_);
        done_.wait(lock, [&] {
            if (path.empty()) return queue_.empty() && closing_.empty();
            if (!closing_.empty() && same_host_path(closing_, path)) return false;
            return std::none_of(queue_.begin(), queue_.end(), [&](const auto& q) { return same_host_path(q.first, path); });
        });
    }
    ~Closer() {
        {
            std::lock_guard lock(mutex_);
            stop_ = true;
            wake_.notify_all();
        }
        if (thread_.joinable()) thread_.join();
    }

private:
    // (The save's next change begun meanwhile: that one's note takes this one's place.)
    void forget_synced(const fs::path& history) {
        if (history.empty()) return;
        {
            const std::lock_guard lock(mutex_);
            if (std::ranges::any_of(queue_, [&](const auto& q) { return q.first == history; })) return;
        }
        save_notes().synced(history);
    }
    void run() {
        std::unique_lock lock(mutex_);
        for (;;) {
            wake_.wait(lock, [&] { return stop_ || !queue_.empty(); });
            if (queue_.empty()) return;  // stopping, everything closed
            auto [path, work] = std::move(queue_.front());
            queue_.pop_front();
            closing_ = path;
            lock.unlock();
            work();
            work = nullptr;
            lock.lock();
            closing_.clear();
            --g_file_work;
            done_.notify_all();
        }
    }
    std::mutex mutex_;
    std::condition_variable wake_, done_;
    std::deque<std::pair<fs::path, std::function<void()>>> queue_;
    fs::path closing_;
    bool stop_ = false;
    std::thread thread_;
};
Closer& closer() {
    static Closer c;
    return c;
}

// The save history: before a file on partition 1 (E:, the title's saves and
// data) is first changed through a handle (truncated, written, resized or
// deleted), the copy there is kept in save-history/partition1/<its path>/
// beside the partitions, outside the guest's disk: 1.bin the newest, 5.bin
// the oldest. The cache partitions (X:, Y:, Z:) aren't kept. These are
// copies of single files, not of a whole save at once.
//
// On the game thread the save's bytes are read (before the game writes over
// them) and the history's folder made; if either fails, the change is
// refused (STATUS_ACCESS_DENIED) and the save is left as it was. The copy
// is then published on the closer's thread (GBTGhoulies': writing and
// syncing it on the game thread stood it still for 100 to 200 ms at each
// save, longer where the antivirus scans the new file): the new 1.bin is
// written whole and synced in a staging folder first, and only then do the
// older copies move one place down, each rename undone if a later one
// fails, so a failure never loses or reorders the history there was. If
// that publication fails, the save has already changed without its copy:
// that is said on stderr, and until a copy is published again each later
// save's copy is made on the game thread, before its change, which is
// refused if the copy can't be made.
constexpr int kSaveHistory = 5;
std::atomic<bool> g_history_failed{false};  // the closer's last publication failed

bool publish_copy(const fs::path& folder, const std::string& bytes);

// The staging folders in a save's history, oldest first (the names hold the
// clock's ticks). Publications run one at a time, so any seen outside one
// was left by an earlier run.
std::vector<fs::path> history_stages(const fs::path& folder) {
    std::error_code ec, entry;
    std::vector<fs::path> stages;
    for (auto it = fs::directory_iterator(folder, ec); !ec && it != fs::directory_iterator(); it.increment(ec))
        if (it->path().filename().native().starts_with(fs::path(".history-").native()) && it->is_directory(entry)) stages.push_back(it->path());
    std::ranges::sort(stages);
    return stages;
}

// What a publication that couldn't be undone left in the folder (a crash or
// a power cut in its middle, or a rename the system refused): its staged
// copies, kept for recovery, are put back in the history at the folder's
// next save, oldest stage first, instead of lying there for good. A copy
// that can't be read or published just now stays for the next time, unless
// a newer one is there by then.
void recover_history_stages(const fs::path& folder) {
    std::error_code ec;
    for (const fs::path& stage : history_stages(folder)) {
        std::error_code step;
        const fs::path last = folder / (std::to_string(kSaveHistory) + ".bin");
        if (fs::is_regular_file(stage / "oldest.bin", step) && !fs::exists(last, step) && !step) rename_held(stage / "oldest.bin", last, step);
        if (step && fs::exists(stage / "oldest.bin", ec)) continue;  // tried again next time
        const fs::path waiting = stage / "incoming.bin", taken = stage / "taken.bin";
        std::error_code there, newest;
        if (fs::is_regular_file(waiting, there)) {
            const auto written = fs::last_write_time(waiting, there), first = fs::last_write_time(folder / "1.bin", newest);
            if (there || newest || first <= written) {
                std::string incoming;
                if (!platform::read_file(waiting, incoming)) continue;
                // (Renamed first: a folder that then can't be removed doesn't bring it in again at every save.)
                rename_held(waiting, taken, there);
                if (there) continue;
                if (!publish_copy(folder, incoming)) {
                    rename_held(taken, waiting, there);
                    continue;
                }
                std::fprintf(stderr, "qilin: the save history's copy left unfinished in %s was published\n",
                             qilin::utf8_path(folder.filename()).c_str());
            }
        }
        fs::remove_all(stage, step);  // (still there: left for the player, tried again next time)
    }
}

// `bytes` as the folder's new 1.bin, the older copies one place down. The
// same bytes as 1.bin's already, or none, are not published: a file the
// game writes back unchanged pushed the older, different copies out, five
// copies of one content.
bool publish_copy(const fs::path& folder, const std::string& bytes) {
    if (bytes.empty()) return true;
    std::error_code ec;
    {
        const fs::path newest = folder / "1.bin";
        std::error_code same;
        std::string kept;
        if (fs::is_regular_file(newest, same) && fs::file_size(newest, same) == bytes.size() && !same &&
            platform::read_file(newest, kept) && kept == bytes) {
            // (Dated anew: the file held this until now, which is what the
            // menu's list of earlier saves goes by.)
            fs::last_write_time(newest, fs::file_time_type::clock::now(), same);
            return true;
        }
    }
    std::array<fs::path, kSaveHistory + 1> slots;
    std::array<bool, kSaveHistory + 1> present{}, moved{};
    for (int n = 1; n <= kSaveHistory; ++n) {
        slots[n] = folder / (std::to_string(n) + ".bin");
        const auto entry = fs::symlink_status(slots[n], ec);
        if (ec && ec != std::errc::no_such_file_or_directory) return false;
        present[n] = fs::exists(entry);
        if (present[n] && !fs::is_regular_file(entry)) return false;
    }

    static std::atomic<uint64_t> sequence{0};
    const auto ticks = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto stage = folder / (".history-" + std::to_string(ticks) + "-" + std::to_string(sequence++));
    if (!fs::create_directory(stage, ec)) return false;
    const auto incoming = stage / "incoming.bin", oldest = stage / "oldest.bin";
    const auto cleanup = [&] {
        std::error_code ignored;
        fs::remove(incoming, ignored);
        fs::remove(oldest, ignored);
        fs::remove(stage, ignored);
    };
    if (!platform::atomic_write(incoming, bytes)) {
        cleanup();
        return false;
    }

    ec.clear();
    if (present.back()) rename_held(slots.back(), oldest, ec);
    const bool moved_oldest = present.back() && !ec;
    for (int n = kSaveHistory - 1; n >= 1 && !ec; --n) {
        if (!present[n]) continue;
        rename_held(slots[n], slots[n + 1], ec);
        moved[n] = !ec;
    }
    if (!ec) rename_held(incoming, slots[1], ec);
    if (!ec) {
        cleanup();
        return true;
    }

    // Restore the previous numbered history on failure. If the filesystem
    // prevents restoration, retain the staged copies for recovery.
    std::error_code restore_error;
    for (int n = 1; n < kSaveHistory && !restore_error; ++n)
        if (moved[n]) rename_held(slots[n + 1], slots[n], restore_error);
    if (!restore_error && moved_oldest) rename_held(oldest, slots.back(), restore_error);
    if (restore_error)
        std::fprintf(stderr, "qilin: could not restore save history; retained %s for recovery (%s)\n",
                     qilin::utf8_path(stage).c_str(), restore_error.message().c_str());
    else
        cleanup();
    return false;
}

// The copy a save about to change leaves, once what an earlier run left
// unfinished has its place.
bool publish_history(const fs::path& folder, const std::string& bytes) {
    recover_history_stages(folder);
    return publish_copy(folder, bytes);
}

fs::path history_folder(const Device& device, const fs::path& path) {
    return device.root.parent_path() / "save-history" / "partition1" / path.lexically_relative(device.root);
}

// The save is as it was, whole anew or deleted: nothing for the next start to mend.
void forget_note(const Device& device, const fs::path& path) {
    if (device.partition != 1) return;
    const fs::path folder = history_folder(device, path);
    closer().later(folder, [folder] { save_notes().forget(folder); });
}

// Whether `now` is what a stop left of a save. Of one the game had closed, its
// bytes are known: a part of them, zeros where the disk didn't get them.
// (Anything else is a save from elsewhere, or the one before.) Of one it was
// still writing, only the one before: shorter than that, or nothing in it. (A
// game that ended with the file open had often written all of it.)
bool cut_off(std::string_view now, const ChangeNote& noted) {
    if (now == noted.bytes) return false;
    if (!noted.written) return now.size() < noted.bytes.size() || all_zeros(now);
    return now.size() <= noted.bytes.size() &&
           std::ranges::equal(now, std::string_view(noted.bytes).substr(0, now.size()), [](char is, char was) { return is == was || is == 0; });
}

void recover_cut_save(const fs::path& root, const fs::path& history, const fs::path& folder) {
    const fs::path save = root / folder.lexically_relative(history);
    const std::string name = qilin::utf8_path(save);
    std::error_code ec;
    if (fs::status(save, ec).type() == fs::file_type::not_found) return save_notes().forget(folder);  // deleted or renamed: it isn't brought back
    std::string text, now, before;
    const auto read = [](const fs::path& from, std::string& to) { return retry_while_held([&] { return platform::read_file(from, to); }, open_was_held); };
    if (!read(folder / kChangeNote, text) || !read(save, now)) {
        std::fprintf(stderr, "qilin: %s was being saved when the last run ended, and it or its copy can't be read now; looked at again at the next start\n", name.c_str());
        return save_notes().keep(folder);
    }
    bool cut = false;
    if (auto noted = parse_note(text)) cut = cut_off(now, *noted), before = std::move(noted->bytes);
    if (cut) {
        if (!all_zeros(now)) platform::atomic_write(folder / "cut-off.bin", now);  // what there was of the new one
        if (!platform::atomic_write(save, before)) {
            std::fprintf(stderr, "qilin: %s was cut off when the last run ended and can't be put back now; tried again at the next start\n", name.c_str());
            return save_notes().keep(folder);
        }
        qilin::log_error("qilin: %s was cut off when the last run ended; its last whole state is back\n", name.c_str());
        saves::unread_saves().say_of(save, " was cut off as the game ended the last time. Its last whole state is back.");
    }
    save_notes().forget(folder);
}

void recover_cut_saves(const fs::path& data) {
    std::error_code ec;
    const fs::path history = data / "save-history" / "partition1";
    std::vector<fs::path> folders, unfinished;
    for (auto it = fs::recursive_directory_iterator(history, fs::directory_options::skip_permission_denied, ec);
         !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        std::error_code entry;
        if (it->is_directory(entry)) unfinished.push_back(it->path());
        else if (it->path().filename() == kChangeNote && it->is_regular_file(entry)) folders.push_back(it->path().parent_path());
    }
    for (const fs::path& folder : unfinished) platform::remove_stale_temporaries(folder);  // (a stop in the middle of a note or a copy)
    for (const fs::path& folder : folders) recover_cut_save(data / "partition1", history, folder);
}

// The earlier save the player picked in the settings menu, put back before
// the game looks (platform/earlier_saves.hpp). What is there now goes into
// the history first, so that this can be taken back the same way. All of its
// files or none.
void put_earlier_save_back(const fs::path& data) {
    const auto asked = platform::restore_asked(data);
    if (!asked) return;
    std::string why;
    const auto files = platform::earlier_files(data, *asked, &why);
    platform::cancel_restore(data);  // (once: a copy that can't be put back isn't tried at every start)
    if (!files) {
        qilin::log_error("qilin: the earlier save asked for wasn't put back: %s\n", why.c_str());
        saves::unread_saves().say_of_save("The earlier save couldn't be put back. The save is as it was.");
        return;
    }
    const fs::path root = data / "partition1", history = data / "save-history" / "partition1";
    struct Was {
        fs::path file;
        bool there;
        std::string bytes;
    };
    std::vector<Was> written;
    bool ok = true;
    for (const auto& [name, bytes] : *files) {
        std::error_code ec;
        Was was{root / name, fs::exists(root / name, ec), {}};
        if (was.there && (!platform::read_file(was.file, was.bytes) || !publish_history(history / name, was.bytes))) ok = false;
        if (ok) fs::create_directories(was.file.parent_path(), ec), ok = platform::atomic_write(was.file, bytes);
        if (!ok) break;
        save_notes().forget(history / name);  // (what the player chose stays)
        written.push_back(std::move(was));
    }
    if (ok) {
        qilin::log_out("qilin: the save %s is back as it was until %s (%zu files)\n", asked->folder.c_str(), asked->when.c_str(), files->size());
        saves::unread_saves().say_of_save((asked->name.empty() ? asked->folder : asked->name) + " is back as it was until " + asked->when + ".");
        return;
    }
    for (const Was& was : written) {
        std::error_code ec;
        if (was.there) platform::atomic_write(was.file, was.bytes);
        else fs::remove(was.file, ec);
    }
    qilin::log_error("qilin: the earlier save asked for couldn't be put back; the save is as it was\n");
    saves::unread_saves().say_of_save("The earlier save couldn't be put back. The save is as it was.");
}

// The status the change waits on: kSuccess, or the refusal (the disk full,
// or the copy not made) that leaves the save as it was.
uint32_t preserve_save(const Device& device, const fs::path& path, bool deleting = false) {
    if (device.partition != 1) return kSuccess;
    struct HistoryTime {  // the copy's reads and renames count as the game's file time (the long-frame log)
        std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
        ~HistoryTime() {
            g_io_ns.fetch_add(uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count()),
                              std::memory_order_relaxed);
        }
    } measured;
    std::error_code ec;
    const bool exists = fs::exists(path, ec);
    if (ec) return kAccessDenied;
    if (!exists) {
        forget_note(device, path);  // (one of the same name, deleted before)
        return kSuccess;
    }
    // One the game couldn't read, as another program held it, isn't changed
    // before it has: the game may take it for damaged and make a new one.
    if (saves::unread_saves().refuses(path)) return kAccessDenied;
    // A save about to be rewritten on a disk without room for it and its
    // copy is refused as the game's "disk full" while it's still whole: it
    // was truncated first and then its bytes didn't fit, an empty save.
    if (!deleting) {
        std::error_code size_error, space_error;
        const auto size = fs::file_size(path, size_error);
        const auto space = fs::space(device.root, space_error);
        if (!size_error && !space_error && !file_io::room_to_replace(size, space.available)) {
            note_failure(utf8_path(path.lexically_relative(device.root)), "saving", "the disk is full: the save is left as it was");
            save_failed(device, path, "the disk is full");
            return kDiskFull;
        }
    }
    const fs::path folder = history_folder(device, path);
    fs::create_directories(folder, ec);
    if (ec) return ec == std::errc::no_space_on_device ? kDiskFull : kAccessDenied;
    std::string bytes;
    if (!retry_while_held([&] { return platform::read_file(path, bytes); }, open_was_held)) {
        if (saves::held_by_another(path)) saves::unread_saves().not_written(path);
        return kAccessDenied;
    }
    // On a nearly full disk the copy is made before the change too: queued,
    // it found no room behind a save that was then cut and didn't fit
    // either, and both were lost.
    std::error_code space_error;
    const fs::space_info room = fs::space(device.root, space_error);
    const bool tight = !space_error && room.available < 4 * uint64_t(bytes.size()) + (8u << 20);
    if (g_history_failed.load() || tight) {
        // After a failed publication: this copy before the change, or no change.
        closer().wait_closed({});  // the closer's publications done (one may have failed meanwhile)
        if (!publish_history(folder, bytes)) {
            std::fprintf(stderr, "qilin: the save history's copy of %s couldn't be written; the change to it is refused\n",
                         qilin::utf8_path(path).c_str());
            return kAccessDenied;
        }
        g_history_failed.store(false);
        if (!deleting) save_notes().begin(folder, bytes);
        return kSuccess;
    }
    closer().later(folder, [folder, path, deleting, bytes = std::move(bytes)] {
        if (!deleting) save_notes().begin(folder, bytes);
        if (publish_history(folder, bytes)) return;
        g_history_failed.store(true);
        std::fprintf(stderr,
                     "qilin: the save history's copy of %s couldn't be written; the save changed without it "
                     "(later saves keep their copy first, or aren't changed)\n",
                     qilin::utf8_path(path).c_str());
    });
    return kSuccess;
}
// Each save's last change, by its path: a save can be open twice, and only the
// handle that changed it last may put it back.
std::map<std::string, uint64_t>& last_changes() {
    static auto* m = new std::map<std::string, uint64_t>;
    return *m;
}
std::string change_key(const fs::path& path) { return lower(qilin::utf8_path(path)); }
void begin_change(Handle& h) {
    static uint64_t number = 0;
    if (h.device->partition != 1) return;
    h.change_path = h.host;
    h.change = last_changes()[change_key(h.host)] = ++number;
}
uint32_t preserve_save(Handle& h, bool deleting = false) {
    if (h.history_saved) return kSuccess;
    const uint32_t status = preserve_save(*h.device, h.host, deleting);
    h.history_saved = status == kSuccess;
    std::error_code ec;
    if (h.history_saved && h.device->partition == 1) h.had_content = fs::file_size(h.host, ec) > 0 && !ec;
    if (h.history_saved && !deleting) begin_change(h);
    return status;
}

// A save the game couldn't write whole (a full disk, a drive gone for a
// moment), as it's closed: put back as it was before, from the save history's
// copy made just before the change. The game cuts the file as it opens it, so
// what lay there was neither the old save nor the new one, and the game's
// next start found a damaged save where a good one had been. Not where the
// file was changed through another handle since, or renamed: what is there now
// isn't this handle's.
void put_back_save(const Handle& h) {
    if (!h.had_content || h.delete_on_close || h.device->partition != 1) return;
    if (!same_host_path(h.change_path, h.host) || last_changes()[change_key(h.host)] != h.change) return;
    const fs::path folder = history_folder(*h.device, h.host);
    closer().wait_closed(folder);  // the copy's publication, queued before the change
    std::string bytes, text;
    if (auto noted = platform::read_file(folder / kChangeNote, text) ? parse_note(text) : std::nullopt; noted && !noted->written) bytes = std::move(noted->bytes);
    else if (g_history_failed.load() || !platform::read_file(folder / "1.bin", bytes) || bytes.empty()) return;
    bool back = platform::atomic_write(h.host, bytes);
    if (!back) {  // no room beside what was written of the new one, which is of no use
        std::error_code ec;
        fs::resize_file(h.host, 0, ec);
        back = platform::atomic_write(h.host, bytes);
    }
    if (back) forget_note(*h.device, h.host);  // (else the next start tries)
    std::fprintf(stderr, back ? "qilin: %s is back as it was before the save that failed\n" : "qilin: %s can't be put back; the save history has it\n",
                 h.object.c_str());
}

// The object name a RootDirectory handle stands for, that a relative name
// is under ("" for none).
std::optional<std::string> root_object(uint32_t root, uint32_t* status) {
    if (root == 0xFFFFFFFDu) return "\\??";  // ObDosDevicesDirectory(): "D:\\…" names under \\??
    if (!root) return std::string();
    const Handle* h = find(root);
    if (!h) {
        *status = kInvalidHandle;
        return std::nullopt;
    }
    if (h->kind != Handle::Kind::Directory && h->kind != Handle::Kind::Device) {
        *status = kNotADirectory;
        return std::nullopt;
    }
    return h->object;
}

// OBJECT_ATTRIBUTES: RootDirectory, ObjectName, Attributes.
std::optional<Resolved> resolve_attributes(const rt::Context& c, uint32_t oa, uint32_t* status) {
    const uint32_t name = ld(c, oa + 4);
    const auto root = root_object(ld(c, oa), status);
    if (!root) return std::nullopt;
    const std::string& base = *root;
    const std::string object = ansi(c, name);
    auto r = resolve(object, base, status);
    // With QILIN_TRACE_HLE set, the trace shows each name and where it went.
    static const bool trace = [] {
        const char* v = std::getenv("QILIN_TRACE_HLE");
        return v && *v && *v != '0';
    }();
    if (trace) std::fprintf(stderr, " [%s%s -> %s]", base.empty() ? "" : (base + " + ").c_str(), object.c_str(),
                            r ? (r->host.empty() ? r->object.c_str() : qilin::utf8_path(r->host).c_str()) : "unresolved");
    return r;
}

// ---------------------------------------------------------------- times and attributes
using FileTime = fs::file_time_type;
using FileTicks = std::chrono::duration<int64_t, std::ratio<1, 10'000'000>>;
constexpr int64_t kFileTimeUnixEpoch = 116444736000000000LL;

uint64_t filetime(const fs::path& p) {  // 100 ns since 1601
    std::error_code ec;
    const auto t = fs::last_write_time(p, ec);
    if (ec) return 0;
#ifdef _MSVC_STL_VERSION
    // MSVC's file clock uses the FILETIME epoch and unit.
    const int64_t ticks = t.time_since_epoch().count();
    return ticks > 0 ? uint64_t(ticks) : 0;
#else
    using HostTicks = std::chrono::duration<FileTime::rep, FileTicks::period>;
    const auto sys = FileTime::clock::to_sys(std::chrono::time_point_cast<HostTicks>(t));
    const auto ticks = sys.time_since_epoch().count();
    if (ticks < -kFileTimeUnixEpoch || ticks > std::numeric_limits<int64_t>::max() - kFileTimeUnixEpoch) return 0;
    return uint64_t(ticks + kFileTimeUnixEpoch);
#endif
}

std::optional<FileTime> host_filetime(int64_t stamp) {
#ifdef _MSVC_STL_VERSION
    return FileTime{FileTicks{stamp}};
#else
    const std::chrono::sys_time<FileTicks> sys{FileTicks{stamp - kFileTimeUnixEpoch}};
    const auto t = FileTime::clock::from_sys(sys);
    using NativeTicks = std::chrono::duration<long double, FileTime::period>;
    const NativeTicks native = t.time_since_epoch();
    if (native < NativeTicks{FileTime::duration::min()} || native > NativeTicks{FileTime::duration::max()}) return std::nullopt;
    return std::chrono::time_point_cast<FileTime::duration>(t);
#endif
}
uint32_t attributes(const fs::path& p, bool device_writable) {
    std::error_code ec;
    if (fs::is_directory(p, ec)) return 0x10;  // FILE_ATTRIBUTE_DIRECTORY
    return device_writable ? 0x80 : 0x01;      // NORMAL, or READONLY on the disc
}
uint64_t host_size(const fs::path& p) {
    std::error_code ec;
    if (fs::is_directory(p, ec)) return 0;
    const auto n = fs::file_size(p, ec);
    return ec ? 0 : uint64_t(n);
}
// Measure the open stream so a host rename cannot substitute the size of
// another file. A disc stream retains its initial size across later reads.
uint64_t open_size(Handle& h) {
    if (!h.file || h.kind != Handle::Kind::File) return host_size(h.host);
    if (h.fixed_size) return *h.fixed_size;
    const auto size = file_io::stream_size(*h.file);
    h.disc_stream_position = std::numeric_limits<uint64_t>::max();
    if (!size) return host_size(h.host);
    if (!h.device->writable) h.fixed_size = *size;
    return *size;
}
// FILE_NETWORK_OPEN_INFORMATION: Creation, LastAccess, LastWrite, Change
// times, AllocationSize, EndOfFile, FileAttributes (56 bytes).
void network_open_info(const rt::Context& c, uint32_t out, const fs::path& p, bool writable) {
    const uint64_t t = filetime(p), n = host_size(p);
    for (uint32_t k = 0; k < 4; ++k) st64(c, out + 8 * k, t);
    st64(c, out + 32, (n + 0xFFF) & ~uint64_t(0xFFF));
    st64(c, out + 40, n);
    st(c, out + 48, attributes(p, writable));
    st(c, out + 52, 0);
}

void io_status(const rt::Context& c, uint32_t iosb, uint32_t status, uint32_t information) {
    if (!iosb) return;
    st(c, iosb, status);
    st(c, iosb + 4, information);
}

// ---------------------------------------------------------------- NtCreateFile / NtOpenFile
constexpr uint32_t kGenericWrite = 0x40000000, kGenericAll = 0x10000000, kFileReadData = 0x1, kFileWriteAttributes = 0x100,
                   kDelete = 0x10000;
constexpr uint32_t kSupersede = 0, kOpen = 1, kCreate = 2, kOpenIf = 3, kOverwrite = 4, kOverwriteIf = 5;
constexpr uint32_t kDirectoryFile = 0x1, kNonDirectoryFile = 0x40, kDeleteOnClose = 0x1000;
constexpr uint32_t kSynchronousIo = 0x30;  // FILE_SYNCHRONOUS_IO_ALERT | _NONALERT

uint32_t file_access(uint32_t access) {
    uint32_t granted = access & 0x0FFFFFFF;
    if (access & 0x80000000) granted |= 0x120089;  // FILE_GENERIC_READ
    if (access & kGenericWrite) granted |= 0x120116;
    if (access & 0x20000000) granted |= 0x1200A0;  // FILE_GENERIC_EXECUTE
    if (access & kGenericAll) granted |= 0x1F01FF;
    return granted;
}

uint32_t create_file(const rt::Context& c, uint32_t phandle, uint32_t access, uint32_t oa, uint32_t iosb,
                     uint32_t disposition, uint32_t options) {
    if (disposition > kOverwriteIf || (options & (kDirectoryFile | kNonDirectoryFile)) == (kDirectoryFile | kNonDirectoryFile))
        return kInvalidParameter;
    if ((options & kDirectoryFile) && disposition != kOpen && disposition != kOpenIf && disposition != kCreate)
        return kInvalidParameter;
    uint32_t status = kSuccess;
    const auto r = resolve_attributes(c, oa, &status);
    if (!r) return status;
    const uint32_t granted_access = file_access(access);
    const auto data_access = file_io::write_access(granted_access);
    const bool writable = data_access != file_io::WriteAccess::None;
    // FILE_OPEN_IF can open an existing object without changing the volume.
    const bool want_write = writable || (granted_access & kDelete) != 0 ||
                            (disposition != kOpen && disposition != kOpenIf);
    const bool write_attributes = (granted_access & kFileWriteAttributes) != 0;
    if ((options & kDeleteOnClose) && (!(granted_access & kDelete) || r->host.empty() || r->host == r->device->root))
        return kAccessDenied;
    if (r->host.empty()) {  // the device itself (\Device\CdRom0): raw volume access
        if (want_write && !r->device->writable) return kWriteProtected;
        Handle h{Handle::Kind::Device};
        h.device = r->device;
        h.object = r->object;
        h.writable = want_write;
        h.granted_access = granted_access;
        h.mode = options & 0x3E;
        st(c, phandle, new_handle(std::move(h)));
        io_status(c, iosb, kSuccess, 1);  // FILE_OPENED
        return kSuccess;
    }
    if (delete_pending(r->host)) return kDeletePending;
    if (want_write) closer().wait_closed(r->host);  // a close of it still under way (Closer)
    std::error_code ec;
    const auto parent = fs::status(r->host.parent_path(), ec);
    if (ec || !fs::exists(parent)) {
        note_missing(*r);
        return ec ? filesystem_status(ec) : kPathNotFound;
    }
    if (!fs::is_directory(parent)) return kNotADirectory;
    const auto object = fs::status(r->host, ec);
    if (ec && ec != std::errc::no_such_file_or_directory) return filesystem_status(ec, kNameNotFound);
    const bool exists = fs::exists(object), is_dir = fs::is_directory(object);
    if (!r->device->writable && (want_write || (disposition == kOpenIf && !exists))) return kWriteProtected;
    uint32_t info = 1;  // FILE_OPENED
    if (options & kDirectoryFile) {
        if (exists && !is_dir) return kNotADirectory;
        if (!exists) {
            if (disposition != kCreate && disposition != kOpenIf) return kNameNotFound;
            if (!fs::create_directory(r->host, ec)) {
                if (!ec) return kNameCollision;  // made meanwhile
                note_failure(r->object, "making the folder", ec.message());
                return filesystem_status(ec);  // a full disk said as one
            }
            info = 2;  // FILE_CREATED
        } else if (disposition == kCreate) {
            return kNameCollision;
        }
        Handle h{Handle::Kind::Directory};
        h.granted_access = granted_access;
        h.mode = options & 0x3E;
        h.delete_on_close = (options & kDeleteOnClose) != 0;
        h.device = r->device;
        h.host = r->host;
        h.object = r->object;
        h.write_attributes = write_attributes;
        st(c, phandle, new_handle(std::move(h)));
        io_status(c, iosb, kSuccess, info);
        return kSuccess;
    }
    if (is_dir) {
        if (options & kNonDirectoryFile) return kFileIsADirectory;
        if (disposition != kOpen && disposition != kOpenIf) return kFileIsADirectory;
        Handle h{Handle::Kind::Directory};
        h.granted_access = granted_access;
        h.mode = options & 0x3E;
        h.delete_on_close = (options & kDeleteOnClose) != 0;
        h.device = r->device;
        h.host = r->host;
        h.object = r->object;
        h.write_attributes = write_attributes;
        st(c, phandle, new_handle(std::move(h)));
        io_status(c, iosb, kSuccess, 1);
        return kSuccess;
    }
    bool truncate = false;
    switch (disposition) {
        case kOpen: if (!exists) { note_missing(*r); return kNameNotFound; } break;
        case kCreate: if (exists) return kNameCollision; info = 2; truncate = true; break;
        case kOpenIf: if (!exists) { info = 2; truncate = true; } break;
        case kOverwrite: if (!exists) return kNameNotFound; info = 3; truncate = true; break;
        case kOverwriteIf: info = exists ? 3 : 2; truncate = true; break;
        case kSupersede: info = exists ? 0 : 2; truncate = true; break;
        default: return kInvalidParameter;
    }
    auto mode = file_io::open_mode(data_access);
    bool had_content = false;
    if (truncate) {
        if (const uint32_t refused = preserve_save(*r->device, r->host)) return refused;
        std::error_code size_error;
        had_content = exists && r->device->partition == 1 && fs::file_size(r->host, size_error) > 0 && !size_error;
        // Open and truncate together. The guest handle's data rights remain
        // limited to its requested access even when the host creates the file.
        mode |= std::ios::out | std::ios::trunc;
    }
    // A save marked read-only (copied from a disc or by some backups) could never be saved again: the
    // game's own files on its hard disk are never so, it has no way to mark them (kernel_io's file
    // attributes don't reach the host's).
    if ((truncate || writable) && exists && (object.permissions() & fs::perms::owner_write) == fs::perms::none) {
        std::error_code marked;
        fs::permissions(r->host, fs::perms::owner_write, fs::perm_options::add, marked);
        if (!marked) std::fprintf(stderr, "qilin: %s was marked read-only: it no longer is, so the game can save\n", r->object.c_str());
    }
    std::unique_ptr<std::fstream> f;
    int why = 0;
    const auto open = [&] {
        errno = 0;
        f = std::make_unique<std::fstream>(r->host, mode);
        why = errno;
        return bool(*f);
    };
    // A save already there, asked for as it is, is waited for longer than the
    // rest (held_save.hpp), the game's other threads running meanwhile: told
    // it can't be opened, a game may take it for damaged and make a new one.
    bool held = false, opened = false;
    if (exists && !truncate && r->device->partition == 1) {
        opened = open();
        if (!opened && saves::held_by_another(r->host, writable)) {
            std::optional<sched::Blocking> blocking;
            blocking.emplace();
            opened = saves::open_waiting(r->host, writable, &held, open);
            // (Done with the lock before the processor is waited for, as a read is; then taken again.)
            const bool locked = t_io_lock && t_io_lock->owns_lock();
            if (locked) t_io_lock->unlock();
            blocking.reset();
            if (locked) *t_io_lock = sched::lock_without_processor(io_lock());
            if (delete_pending(r->host)) return kDeletePending;  // (meanwhile)
        } else if (!opened) {
            opened = open();  // (let go between the two)
        }
    } else {
        opened = retry_while_held(open, open_was_held);
    }
    if (!opened) {
        if (held && (granted_access & kFileReadData)) saves::unread_saves().add(r->host);
        else if (held) saves::unread_saves().not_written(r->host);
        note_failure(r->object, truncate || writable ? "opening for writing" : "opening", reason(why));
        if (!held && (truncate || writable)) save_failed(*r->device, r->host, reason(why));
        return truncate || writable ? stream_failure(why, r->host, 0) : kAccessDenied;
    }
    Handle h{Handle::Kind::File};
    h.granted_access = granted_access;
    h.mode = options & 0x3E;
    h.device = r->device;
    h.host = r->host;
    h.object = r->object;
    h.file = std::move(f);
    if (!r->device->writable) disc_order().opened(r->host, r->device->root);
    h.history_saved = truncate;  // kept just now, or nothing to keep
    h.changed = truncate;
    h.had_content = had_content;
    if (truncate) begin_change(h);
    h.writable = writable;
    h.write_attributes = write_attributes;
    h.delete_on_close = (options & kDeleteOnClose) != 0;
    st(c, phandle, new_handle(std::move(h)));
    io_status(c, iosb, kSuccess, info);
    return kSuccess;
}

// NTSTATUS NtCreateFile(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, PIO_STATUS_BLOCK,
//     PLARGE_INTEGER AllocationSize, ULONG FileAttributes, ULONG ShareAccess,
//     ULONG CreateDisposition, ULONG CreateOptions) (190)
void nt_create_file(rt::Context& c) {
    const uint32_t status = create_file(c, arg(c, 0), arg(c, 1), arg(c, 2), arg(c, 3), arg(c, 7), arg(c, 8));
    if (status) io_status(c, arg(c, 3), status, 0);
    ret(c, status, 36);
}
// NTSTATUS NtOpenFile(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, PIO_STATUS_BLOCK,
//     ULONG ShareAccess, ULONG OpenOptions) (202)
void nt_open_file(rt::Context& c) {
    const uint32_t status = create_file(c, arg(c, 0), arg(c, 1), arg(c, 2), arg(c, 3), kOpen, arg(c, 5));
    if (status) io_status(c, arg(c, 3), status, 0);
    ret(c, status, 24);
}

// NTSTATUS NtClose(HANDLE) (187)
void nt_close(rt::Context& c) {
    if (sched::close_handle(arg(c, 0))) return ret(c, kSuccess, 4);  // a kernel object's (sched.cpp)
    auto it = handles().find(arg(c, 0));
    if (it == handles().end()) {
        ret(c, kInvalidHandle, 4);
        return;
    }
    // A write that failed before, or the close's own flush failing, is the
    // close's failure too; a deletion that can't keep the save's history,
    // or can't be done, leaves the file and says so.
    Handle& h = it->second;
    uint32_t status = h.write_error;
    if (h.file) {
        if (!h.write_error && !h.file->bad()) h.file->clear();  // a read's EOF is no close failure
        if (h.writable && !h.delete_on_close) {
            // Its bytes to the system now, the close itself on the closer's
            // thread, and a save's bytes synced to the disk after it.
            errno = 0;
            if (status == kSuccess && !file_io::flush(*h.file)) status = stream_failure(errno, h.host, 0);
            if (status != kSuccess) {
                h.file->close();
                put_back_save(h);
            } else {
                const bool save = h.device->partition == 1;
                closer().close_later(h.host, std::move(h.file), save && h.changed, save && h.changed ? history_folder(*h.device, h.host) : fs::path());
            }
        } else {
            h.file->close();
            if (h.file->fail()) status = kAccessDenied;
        }
        h.file.reset();
    }
    if (h.delete_on_close && status == kSuccess) {
        // Other guest handles keep the file alive until the last one closes.
        const auto next = std::ranges::find_if(handles(), [&](const auto& item) {
            return &item.second != &h && !item.second.host.empty() && same_host_path(item.second.host, h.host);
        });
        if (next != handles().end()) {
            next->second.delete_on_close = true;
            next->second.delete_requested = true;
            next->second.history_saved = next->second.history_saved || h.history_saved;
        } else if (h.kind == Handle::Kind::File && (status = preserve_save(h, true)) != kSuccess) {
            note_failure(h.object, "keeping the save history's copy of", "the file is left undeleted");
        } else {
            std::error_code ec;
            closer().wait_closed(h.host);  // another handle's close of it
            if (!remove_file(h.host, ec)) {
                note_failure(h.object, "deleting", ec.message());
                status = filesystem_status(ec, kNameNotFound);
            } else if (h.kind == Handle::Kind::File) {
                forget_note(*h.device, h.host);
            }
        }
    }
    handles().erase(it);
    ret(c, status, 4);
}

// ---------------------------------------------------------------- read and write
// Raw sector access to a device handle. Partition0's configuration area is a
// host file, sparse: what was never written reads as zero. The other
// partitions are directories, so their sectors aren't there to read; the one
// raw write modelled is XAPI formatting a cache partition, which writes the
// FATX volume header to sector 0 and then the FAT and the root directory:
// the header empties the directory, as a format empties the volume, and the
// writes after it carry nothing a directory keeps. Its status (the caller
// writes the status block and returns); the host's work (the configuration
// file, a format's wait for the closer and its removals) gives the processor
// up into `blocking`, as a file's read does.
uint32_t raw_transfer(rt::Context& c, Handle& h, bool write, const char* fn, std::optional<sched::Blocking>& blocking) {
    const uint32_t buf = arg(c, 5), len = arg(c, 6), poff = arg(c, 7);
    const Device& d = *h.device;
    if (!poff) return kInvalidParameter;
    const uint64_t off = rt::ld64(mem(c), poff, 0);
    if (uint64_t(buf) + len > c.mem_size) return 0xC0000005;
    if (off > uint64_t(std::numeric_limits<std::streamoff>::max()) - len) return kInvalidParameter;
    if ((off | len) & 511) return kInvalidParameter;  // sector-aligned, as the disk driver requires
    if ((write && !h.writable) || (!write && !(h.granted_access & kFileReadData))) return kAccessDenied;
    uint8_t* p = c.mem + buf;
    uint32_t status = kSuccess;
    if (d.partition == 0) {
        if (off > kConfigArea || len > kConfigArea - off)  // (off + len could wrap)
            unmodelled(fn, strf("raw access to the whole disk past its configuration area (offset %#llx)", (unsigned long long)off));
        blocking.emplace();
        std::error_code ec;
        if (write) {
            if (!fs::exists(d.root, ec)) std::ofstream(d.root, std::ios::binary);
            std::fstream f(d.root, std::ios::binary | std::ios::in | std::ios::out);
            f.seekp(std::streamoff(off));
            errno = 0;
            f.write(reinterpret_cast<const char*>(p), len);
            f.flush();
            if (!f) status = stream_failure(errno, d.root, len);
            f.close();
            if (f.fail() && status == kSuccess) status = kAccessDenied;
        } else {
            std::memset(p, 0, len);
            std::ifstream f(d.root, std::ios::binary);
            if (f) {
                f.seekg(std::streamoff(off));
                f.read(reinterpret_cast<char*>(p), len);
                if (f.bad() || (f.fail() && !f.eof())) status = kAccessDenied;
            } else if (fs::exists(d.root, ec) || ec) {
                status = kAccessDenied;  // there (or can't tell), but can't be read: not "never written"
            }
        }
    } else if (d.partition > 0 && write) {
        if (off == 0 && len >= 4 && std::memcmp(p, "FATX", 4) == 0) {
            blocking.emplace();
            closer().wait_closed({});  // nothing of the volume still being closed
            // What was there, listed first and then removed (removing while
            // listing may skip entries), each removal's failure kept: a file
            // left behind (one the system won't let go) fails the format
            // rather than leaving an "empty" volume with old files in it.
            std::error_code ec;
            std::vector<fs::path> old;
            for (fs::directory_iterator it(d.root, ec), end; !ec && it != end; it.increment(ec)) old.push_back(it->path());
            if (ec == std::errc::no_such_file_or_directory) ec.clear();  // never used: nothing to empty
            for (const fs::path& entry : old) {
                std::error_code removing;
                fs::remove_all(entry, removing);
                if (removing && !ec) {
                    ec = removing;
                    note_failure(d.name, "emptying the partition for a format", strf("%s stayed: %s", qilin::utf8_path(entry.filename()).c_str(), removing.message().c_str()));
                }
            }
            // Keep the header (its cluster size is the volume's from now on),
            // only once the format has emptied the partition.
            if (ec || !platform::atomic_write(d.header, {reinterpret_cast<const char*>(p), std::min<uint32_t>(len, 4096)}))
                status = kAccessDenied;
            else
                h.formatting = true;
        } else if (!h.formatting) {
            unmodelled(fn, strf("a raw write to %s that isn't part of a format", d.name.c_str()));
        }
    } else {
        unmodelled(fn, strf("raw reads from %s", d.name.c_str()));
    }
    return status;
}

// A file's host read for NtReadFile, under the I/O lock: `len` bytes at
// `off` into `data` (fewer at the end of the file), and its status; the
// processor is given up into `blocking` for the host's read.
struct ReadResult {
    uint32_t status = kSuccess, done = 0;
};
ReadResult read_file(Handle& h, uint64_t off, uint32_t len, char* data, std::optional<sched::Blocking>& blocking) {
    ReadResult r;
    const uint64_t size = open_size(h);
    if (off >= size && len) {
        r.status = kEndOfFile;
        return r;
    }
    const auto io0 = std::chrono::steady_clock::now();
    g_game_reads.fetch_add(1, std::memory_order_relaxed);  // the warm-up stands aside
    if (len && off < size) {
        // The other guest threads run meanwhile (the game's sound
        // streaming, its loading thread), as during a console's
        // transfer.
        blocking.emplace();
        // Keep buffered input across consecutive disc reads (no seek,
        // which drops the stream's buffer). A writable stream can also
        // be repositioned by a write or flush.
        if (h.device->writable || h.disc_stream_position != off || !h.file->good()) {
            h.file->clear();
            h.file->seekg(std::streamoff(off));
        }
        h.file->read(data, len);
        r.done = uint32_t(h.file->gcount());
        h.disc_stream_position = off + r.done;
        if (h.file->bad() || (h.file->fail() && !h.file->eof())) {
            note_failure(h.object, "reading", "the disk gave an error (is the drive or this copy of the file damaged?)");
            r.status = kAccessDenied, r.done = 0;
        }
    }
    if (r.status == kSuccess && !r.done && len) r.status = kEndOfFile;
    const auto io1 = std::chrono::steady_clock::now();
    g_last_game_read.store(io1.time_since_epoch().count(), std::memory_order_relaxed);
    g_game_reads.fetch_sub(1, std::memory_order_relaxed);
    const uint64_t ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(io1 - io0).count());
    g_io_ns += ns;
    // Slow reads are logged (the first 300): a stutter while a scene
    // loads is often the disk. Slow is over 3 ms plus the time the
    // bytes take at 50 MB/s, so a large read at an ordinary disk's
    // speed (256 KB in 4 ms) doesn't fill the error log.
    static uint32_t slow = 0;  // (under the I/O lock)
    if (ns > 3'000'000 + uint64_t(len) * 20 && slow < 300)
        ++slow, std::fprintf(stderr, "qilin: reading %u bytes at %llu of %s took %.1f ms\n", len, static_cast<unsigned long long>(off),
                             utf8_path(h.host.filename()).c_str(), double(ns) / 1e6);
    return r;
}

// NtReadFile / NtWriteFile(HANDLE, HANDLE Event, PIO_APC_ROUTINE, PVOID ApcContext,
//     PIO_STATUS_BLOCK, PVOID Buffer, ULONG Length, PLARGE_INTEGER ByteOffset) (219, 236)
void transfer(rt::Context& c, bool write, const char* fn) {
    Handle* h = find(arg(c, 0));
    const uint32_t event = arg(c, 1), apc = arg(c, 2), apc_context = arg(c, 3),
                   iosb = arg(c, 4), buf = arg(c, 5), len = arg(c, 6), poff = arg(c, 7);
    // The transfer completes before the call returns; the event (reset as it
    // starts, set when it ends) and the completion APC (ApcRoutine(ApcContext,
    // IoStatusBlock, 0), run at the thread's next alertable wait) follow it.
    uint32_t event_object = 0;
    if (event) {
        // An event's handle only: another object (a semaphore, a mutant, a
        // thread) would have its signal state reset and set as an event's.
        if (!sched::handle_object(event)) {
            ret(c, kInvalidHandle, 32);
            return;
        }
        event_object = sched::event_object(event);
        if (!event_object) {
            ret(c, kObjectTypeMismatch, 32);
            return;
        }
    }
    if (h && h->kind == Handle::Kind::Device) {
        if (event_object) st(c, event_object + 4, 0);  // KEVENT SignalState
        std::optional<sched::Blocking> blocking;
        const uint32_t status = raw_transfer(c, *h, write, fn, blocking);
        if (blocking) {  // as a file's transfer below: the lock let go first
            if (t_io_lock && t_io_lock->owns_lock()) t_io_lock->unlock();
            blocking.reset();
        }
        io_status(c, iosb, status, status == kSuccess ? len : 0);
        if (event_object) sched::set_event(event_object, 1);  // the disc's and the hard disk's increment
        if (apc && !file_io::failed_at_once(status)) sched::queue_apc_self(apc, apc_context, iosb, 0);
        ret(c, status, 32);
        return;
    }
    if (!h || h->kind != Handle::Kind::File) {
        io_status(c, iosb, h ? kInvalidDeviceRequest : kInvalidHandle, 0);
        ret(c, h ? kInvalidDeviceRequest : kInvalidHandle, 32);
        return;
    }
    if ((write && !h->writable) || (!write && !(h->granted_access & kFileReadData))) {
        io_status(c, iosb, kAccessDenied, 0);
        ret(c, kAccessDenied, 32);
        return;
    }
    uint64_t off = h->position;
    if (poff) {
        const uint64_t o = rt::ld64(mem(c), poff, 0);
        if (o != 0xFFFFFFFFFFFFFFFEull) off = o;  // FILE_USE_FILE_POINTER_POSITION
    }
    if (write) off = file_io::write_offset(file_io::write_access(h->granted_access), off);
    // A negative offset, or one the host's streams can't seek to, is refused
    // (a write's all-ones is FILE_WRITE_TO_END_OF_FILE, which file_io::write resolves).
    const bool append = write && off == file_io::kAppendOffset;
    if (!append && off > uint64_t(std::numeric_limits<std::streamoff>::max()) - len) {
        io_status(c, iosb, kInvalidParameter, 0);
        ret(c, kInvalidParameter, 32);
        return;
    }
    if (uint64_t(buf) + len > c.mem_size) {  // the host side is never unchecked
        io_status(c, iosb, 0xC0000005, 0);     // STATUS_ACCESS_VIOLATION
        ret(c, 0xC0000005, 32);
        return;
    }
    if (event_object) st(c, event_object + 4, 0);  // Record acceptance only after validating the file request.
    uint32_t done = 0, status = kSuccess;
    std::optional<sched::Blocking> blocking;  // the host read or write, without the processor
    if (write) {
        // After a failed write the handle's writes fail on (the file is in a
        // state the guest doesn't know); before its first, a save's history.
        status = h->write_error;
        if (!status && len) {
            status = preserve_save(*h);
            if (status) note_failure(h->object, "keeping the save history's copy of", "the file is left unchanged");
        }
        if (!status) {
            // The host's write without the processor, as a read's (a save:
            // the system's cache, or the disk itself when that is full). The
            // save history's copy above stays on the processor: it queues
            // work for the closer, which the program's end takes down.
            if (len) blocking.emplace();
            errno = 0;
            if (file_io::write(*h->file, off, reinterpret_cast<const char*>(c.mem + buf), len)) {
                done = len;
                h->changed = h->changed || len;
            } else {
                // A disk without room for the bytes is the game's "disk
                // full" (XAPI's ERROR_DISK_FULL), and stays so.
                h->write_error = status = stream_failure(errno, h->host, len);
                note_failure(h->object, "writing", status == kDiskFull ? "the disk is full" : "the system refused the bytes");
                save_failed(*h->device, h->host, status == kDiskFull ? "the disk is full" : "the system refused the bytes");
            }
        }
    } else {
        if (!(h->mode & kSynchronousIo)) g_async_reads[event ? 0 : apc ? 1 : 2].fetch_add(1, std::memory_order_relaxed);
        const ReadResult r = read_file(*h, off, len, reinterpret_cast<char*>(c.mem + buf), blocking);
        status = r.status, done = r.done;
    }
    if (!write && h->device->partition == 1 && (status == kSuccess || status == kEndOfFile)) saves::unread_saves().read(h->host);
    if (status == kSuccess) h->position = off + done;
    // Done with the handle. A transfer that gave the processor up lets the lock
    // go before it waits for the processor again: the thread running now may
    // be waiting for the lock. The completion (status block, event, APC, the
    // return) then comes on the processor, as before.
    if (blocking) {
        if (t_io_lock && t_io_lock->owns_lock()) t_io_lock->unlock();
        blocking.reset();
    }
    io_status(c, iosb, status, done);
    if (event_object) sched::set_event(event_object, 1);  // the disc's and the hard disk's increment
    if (apc && !file_io::failed_at_once(status)) sched::queue_apc_self(apc, apc_context, iosb, 0);
    ret(c, status, 32);
}
void nt_read_file(rt::Context& c) { transfer(c, false, "NtReadFile"); }
void nt_write_file(rt::Context& c) { transfer(c, true, "NtWriteFile"); }

// NTSTATUS NtFlushBuffersFile(HANDLE, PIO_STATUS_BLOCK) (198)
void nt_flush_buffers_file(rt::Context& c) {
    Handle* h = find(arg(c, 0));
    // The game's flush asks for its bytes on the disk: a save's are synced
    // there (on the closer's thread, after its earlier work).
    uint32_t status = h ? h->write_error : kInvalidHandle;
    if (!status && h->file) {
        errno = 0;
        if (!file_io::flush(*h->file)) h->write_error = status = stream_failure(errno, h->host, 0);
        else if (h->changed && h->device->partition == 1) closer().sync_later(h->host);
    }
    io_status(c, arg(c, 1), status, 0);
    ret(c, status, 8);
}

// ---------------------------------------------------------------- information
// NTSTATUS NtQueryInformationFile(HANDLE, PIO_STATUS_BLOCK, PVOID, ULONG Length,
//     FILE_INFORMATION_CLASS) (211)
void nt_query_information_file(rt::Context& c) {
    Handle* h = find(arg(c, 0));
    const uint32_t iosb = arg(c, 1), out = arg(c, 2), len = arg(c, 3), cls = arg(c, 4);
    if (!h || h->kind == Handle::Kind::Device || h->kind == Handle::Kind::Link) {
        const uint32_t status = h ? kInvalidParameter : kInvalidHandle;
        io_status(c, iosb, status, 0);
        ret(c, status, 20);
        return;
    }
    uint32_t need = 0;
    switch (cls) {
        case 4: need = 40; break;   // FileBasicInformation
        case 5: need = 24; break;   // FileStandardInformation
        case 6: need = 8; break;    // FileInternalInformation
        case 7: case 8: case 16: case 17: need = 4; break;
        case 14: need = 8; break;   // FilePositionInformation
        case 34: need = 56; break;  // FileNetworkOpenInformation
        default:
            refused("NtQueryInformationFile", "information class", cls);
            io_status(c, iosb, kInvalidInfoClass, 0);
            ret(c, kInvalidInfoClass, 20);
            return;
    }
    if (len < need) {
        io_status(c, iosb, kInfoLengthMismatch, 0);
        ret(c, kInfoLengthMismatch, 20);
        return;
    }
    const bool dir = h->kind == Handle::Kind::Directory;
    switch (cls) {
        case 4: {  // Creation, LastAccess, LastWrite, Change times; FileAttributes
            const uint64_t t = filetime(h->host);
            for (uint32_t k = 0; k < 4; ++k) st64(c, out + 8 * k, t);
            st(c, out + 32, attributes(h->host, h->device->writable));
            st(c, out + 36, 0);
            break;
        }
        case 5: {  // AllocationSize, EndOfFile, NumberOfLinks, DeletePending, Directory
            const uint64_t n = h->kind == Handle::Kind::Directory ? 0 : open_size(*h);
            st64(c, out, (n + 0xFFF) & ~uint64_t(0xFFF));
            st64(c, out + 8, n);
            st(c, out + 16, 1);
            rt::st8(mem(c), out + 20, delete_pending(h->host) ? 1 : 0, 0);
            rt::st8(mem(c), out + 21, dir ? 1 : 0, 0);
            rt::st16(mem(c), out + 22, 0, 0);
            break;
        }
        case 6: {  // IndexNumber: XAPI's GetFileInformationByHandle makes it nFileIndexHigh/Low. A FATX
                   // file's number is where its directory entry lies; here it is the same for the same
                   // file every run, wherever the data folder is: a hash of its device and its name
                   // there, lower-case. (From The Simpsons: Road Rage.)
            const std::u8string name = h->host.lexically_relative(h->device->root).generic_u8string();
            uint64_t n = 0xCBF29CE484222325ull;
            for (const char ch : h->device->name) n = (n ^ uint8_t(ch)) * 0x100000001B3ull;
            for (const char8_t ch : name) n = (n ^ uint8_t(std::tolower(uint8_t(ch)))) * 0x100000001B3ull;
            st64(c, out, n);
            break;
        }
        case 7: st(c, out, 0); break;  // FATX/XDVDFS have no extended attributes.
        case 8: st(c, out, h->granted_access); break;
        case 14: st64(c, out, h->position); break;
        case 16: st(c, out, h->mode | (h->delete_on_close ? kDeleteOnClose : 0)); break;
        case 17: st(c, out, 0); break;  // Folder-backed transfers accept byte alignment.
        case 34: network_open_info(c, out, h->host, h->device->writable); break;
    }
    io_status(c, iosb, kSuccess, need);
    ret(c, kSuccess, 20);
}

// FILE_RENAME_INFORMATION (MoveFile): BOOLEAN ReplaceIfExists, HANDLE
// RootDirectory, the new name's OBJECT_STRING. XAPI's MoveFileA opens the
// file for DELETE and gives ObDosDevicesDirectory and "Z:\\..."; this game
// moves each file it has copied to the cache partition into place so
// (z:\\tempcopy.___ to its name). The handles to the file keep it, under
// its new name. NT's refusals: another device (STATUS_NOT_SAME_DEVICE), a
// name taken without ReplaceIfExists (STATUS_OBJECT_NAME_COLLISION), a
// folder or a file open elsewhere in the way, or a folder with something
// open inside it (STATUS_ACCESS_DENIED). A save replaced keeps its copy in
// the save history first.
uint32_t rename_file(const rt::Context& c, Handle& h, uint32_t in) {
    if (!h.device->writable) return kWriteProtected;
    if (!(h.granted_access & kDelete)) return kAccessDenied;
    if (h.host.empty() || h.host == h.device->root) return kAccessDenied;
    if (saves::unread_saves().refuses(h.host)) return kAccessDenied;  // (moved away it is gone for the game too)
    const bool replace = rt::ld8(mem(c), in, 0) != 0;
    uint32_t status = kSuccess;
    const auto base = root_object(ld(c, in + 4), &status);
    if (!base) return status;
    const auto r = resolve(ansi(c, in + 8), *base, &status);
    if (!r) return status;
    if (r->device != h.device) return kNotSameDevice;
    if (r->host.empty() || r->host == r->device->root) return kObjectNameInvalid;
    std::error_code ec;
    const auto parent = fs::status(r->host.parent_path(), ec);
    if (ec || !fs::exists(parent)) return ec && ec != std::errc::no_such_file_or_directory ? filesystem_status(ec) : kPathNotFound;
    if (!fs::is_directory(parent)) return kNotADirectory;
    const bool itself = same_host_path(r->host, h.host);  // a change of case
    const auto under = [](const fs::path& p, const fs::path& folder) {
        const fs::path rel = p.lexically_relative(folder);
        return !rel.empty() && *rel.begin() != ".." && rel != ".";
    };
    if (h.kind == Handle::Kind::Directory && under(r->host, h.host)) return kInvalidParameter;  // into itself
    const auto target = fs::symlink_status(r->host, ec);
    if (ec && ec != std::errc::no_such_file_or_directory) return filesystem_status(ec);
    const bool replacing = fs::exists(target) && !itself;
    if (replacing) {
        if (!replace) return kNameCollision;
        if (fs::is_directory(target) || h.kind == Handle::Kind::Directory || delete_pending(r->host)) return kAccessDenied;
    }
    std::vector<Handle*> same;  // the handles to it, this one among them
    for (auto& [value, other] : handles()) {
        if (other.host.empty()) continue;
        if (replacing && same_host_path(other.host, r->host)) return kAccessDenied;  // the file in the way is open
        if (same_host_path(other.host, h.host)) same.push_back(&other);
        else if (h.kind == Handle::Kind::Directory && under(other.host, h.host)) return kAccessDenied;
    }
    // The open streams' bytes to the system now: a failure leaves the file where it was.
    for (Handle* o : same)
        if (o->file && o->writable && (o->write_error || !file_io::flush(*o->file))) {
            if (!o->write_error) o->write_error = kAccessDenied;
            return o->write_error;
        }
    if (replacing)
        if (const uint32_t refused = preserve_save(*r->device, r->host, true)) return refused;
    closer().wait_closed(h.host);
    closer().wait_closed(r->host);
    // Closed for the host's rename (Windows doesn't rename a file open
    // without delete sharing, as a stream is), then opened again.
    for (Handle* o : same)
        if (o->file) o->file->close();
    rename_held(h.host, r->host, ec);
    if (!ec && !itself) forget_note(*h.device, h.host), forget_note(*r->device, r->host);  // (another file has the name now)
    const fs::path now = ec ? h.host : r->host;
    for (Handle* o : same) {
        if (!ec) o->host = now, o->object = r->object;
        if (!o->file) continue;
        o->file = std::make_unique<std::fstream>(now, file_io::open_mode(file_io::write_access(o->granted_access)));
        o->disc_stream_position = std::numeric_limits<uint64_t>::max();
        if (!*o->file) o->write_error = kAccessDenied;  // (its reads and writes fail from here, the close too)
    }
    return ec ? filesystem_status(ec, kNameNotFound) : kSuccess;
}

// NTSTATUS NtSetInformationFile(HANDLE, PIO_STATUS_BLOCK, PVOID, ULONG Length,
//     FILE_INFORMATION_CLASS) (226)
void nt_set_information_file(rt::Context& c) {
    Handle* h = find(arg(c, 0));
    const uint32_t iosb = arg(c, 1), in = arg(c, 2), cls = arg(c, 4);
    if (!h || h->kind == Handle::Kind::Device || h->kind == Handle::Kind::Link) {
        const uint32_t status = h ? kInvalidParameter : kInvalidHandle;
        io_status(c, iosb, status, 0);
        ret(c, status, 20);
        return;
    }
    // The structure must be all there, and a position or size one the host's
    // streams can reach (not negative).
    const uint32_t length = arg(c, 3);
    const uint32_t needed = cls == 4 ? 40 : cls == 10 ? 16 : cls == 13 ? 1 : (cls == 14 || cls == 19 || cls == 20) ? 8 : 0;
    if (length < needed) {
        io_status(c, iosb, kInfoLengthMismatch, 0);
        ret(c, kInfoLengthMismatch, 20);
        return;
    }
    if ((cls == 14 || cls == 19 || cls == 20) && rt::ld64(mem(c), in, 0) > uint64_t(std::numeric_limits<std::streamoff>::max())) {
        io_status(c, iosb, kInvalidParameter, 0);
        ret(c, kInvalidParameter, 20);
        return;
    }
    uint32_t status = kSuccess;
    std::error_code ec;
    switch (cls) {
        case 14:  // FilePositionInformation
            h->position = rt::ld64(mem(c), in, 0);
            break;
        case 20: case 19: {  // FileEndOfFileInformation, FileAllocationInformation
            if (!h->file) { status = kInvalidParameter; break; }
            if (file_io::write_access(h->granted_access) != file_io::WriteAccess::Positional) { status = kAccessDenied; break; }
            const uint64_t n = rt::ld64(mem(c), in, 0);
            if (cls == 20 || n < open_size(*h)) {
                // A save's history first; the stream's own writes flushed
                // (and checked) before the host file changes size under it.
                if ((status = h->write_error) != kSuccess || (status = preserve_save(*h)) != kSuccess) break;
                errno = 0;
                if (!file_io::flush(*h->file)) { h->write_error = status = stream_failure(errno, h->host, 0); break; }
                fs::resize_file(h->host, n, ec);
                if (ec) {
                    note_failure(h->object, "resizing", ec.message());
                    status = filesystem_status(ec);  // no room for the size asked is the disk full
                } else {
                    h->changed = true;
                }
            }
            break;
        }
        case 10:  // FileRenameInformation: MoveFile
            status = rename_file(c, *h, in);
            break;
        case 13:  // FileDispositionInformation: DeleteFile
            if (!h->device->writable) { status = kWriteProtected; break; }
            if (!(h->granted_access & kDelete)) { status = kAccessDenied; break; }
            if (!rt::ld8(mem(c), in, 0)) { h->delete_on_close = h->delete_requested = false; break; }
            if (h->host == h->device->root) { status = kAccessDenied; break; }
            if (h->kind == Handle::Kind::Directory) {
                const bool empty = fs::is_empty(h->host, ec);
                if (ec) { status = filesystem_status(ec, kNameNotFound); break; }
                if (!empty) { status = kDirectoryNotEmpty; break; }
            }
            if (saves::unread_saves().refuses(h->host)) { status = kAccessDenied; break; }  // not read yet (held_save.hpp)
            h->delete_on_close = h->delete_requested = true;
            break;
        case 4: {  // FileBasicInformation: the timestamp callers compare when copying and caching a file
            if (!h->write_attributes) { status = kAccessDenied; break; }  // FILE_WRITE_ATTRIBUTES, whatever is set
            const int64_t stamp = std::bit_cast<int64_t>(rt::ld64(mem(c), in + 16, 0));
            if (stamp == 0 || stamp == -1 || stamp == -2) break;
            if (stamp < 0) { status = kInvalidParameter; break; }
            if (!h->device->writable) { status = kWriteProtected; break; }
            const auto time = host_filetime(stamp);
            if (!time) { status = kInvalidParameter; break; }
            // Write buffers must reach the file before applying the caller's timestamp.
            if (h->file && h->writable && (h->write_error || !file_io::flush(*h->file))) {
                if (!h->write_error) h->write_error = kAccessDenied;
                status = h->write_error;
                break;
            }
            fs::last_write_time(h->host, *time, ec);
            if (ec) status = kAccessDenied;
            break;
        }
        default:
            refused("NtSetInformationFile", "information class", cls);
            status = kInvalidInfoClass;
    }
    io_status(c, iosb, status, 0);
    ret(c, status, 20);
}

// NTSTATUS NtQueryFullAttributesFile(POBJECT_ATTRIBUTES, PFILE_NETWORK_OPEN_INFORMATION) (210)
void nt_query_full_attributes_file(rt::Context& c) {
    uint32_t status = kSuccess;
    const auto r = resolve_attributes(c, arg(c, 0), &status);
    std::error_code ec;
    if (r && (r->host.empty() || !fs::exists(r->host, ec))) {
        status = r->host.empty() ? kInvalidParameter : kNameNotFound;
        if (!r->host.empty()) note_missing(*r);
    }
    if (r && !status) network_open_info(c, arg(c, 1), r->host, r->device->writable);
    ret(c, status, 8);
}

// A volume's cluster size: the disc's 2 KB sectors; on the hard disk, what
// the FATX header the last format wrote says (SectorsPerCluster, +8), or the
// retail format's 16 KB.
uint64_t cluster_bytes(const Device& d) {
    if (d.partition < 0) return 2048;
    uint32_t spc = 32;
    if (std::ifstream f{d.header, std::ios::binary}) {
        char hdr[12] = {};
        if (f.read(hdr, sizeof hdr) && std::memcmp(hdr, "FATX", 4) == 0) {
            uint32_t v;
            std::memcpy(&v, hdr + 8, 4);  // little-endian on every supported host
            if (v && (v & (v - 1)) == 0 && v <= 1024) spc = v;
        }
    }
    return uint64_t(spc) * 512;
}
// A partition's serial number: the volume ID (+4) of the FATX header the last
// format wrote; 0 for the disc or a partition never formatted.
uint32_t volume_id(const Device& d) {
    uint32_t v = 0;
    if (d.partition < 0) return v;
    if (std::ifstream f{d.header, std::ios::binary}) {
        char hdr[8] = {};
        if (f.read(hdr, sizeof hdr) && std::memcmp(hdr, "FATX", 4) == 0) std::memcpy(&v, hdr + 4, 4);
    }
    return v;
}
// The bytes a directory tree takes, each file rounded up to whole clusters
// and each directory taking one, as FATX allocates them.
uint64_t tree_bytes(const fs::path& root, uint64_t cluster) {
    uint64_t n = 0;
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(root, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (it->is_directory(ec)) n += cluster;
        else n += (host_size(it->path()) + cluster - 1) / cluster * cluster;
    }
    return n;
}

// NTSTATUS NtQueryVolumeInformationFile(HANDLE, PIO_STATUS_BLOCK, PVOID, ULONG Length,
//     FS_INFORMATION_CLASS) (218)
void nt_query_volume_information_file(rt::Context& c) {
    Handle* h = find(arg(c, 0));
    const uint32_t iosb = arg(c, 1), out = arg(c, 2), len = arg(c, 3), cls = arg(c, 4);
    if (!h || !h->device) {
        const uint32_t status = h ? kInvalidParameter : kInvalidHandle;
        io_status(c, iosb, status, 0);
        ret(c, status, 20);
        return;
    }
    const Device& d = *h->device;
    if (cls == 1) {  // FileFsVolumeInformation: VolumeCreationTime, VolumeSerialNumber, VolumeLabelLength,
                     // SupportsObjects, then the label in ANSI (+0x11). XAPI's GetVolumeInformation asks it
                     // for the label and GetFileInformationByHandle for the serial number. Neither the disc
                     // nor a FATX volume has a label; a partition's serial number is its FATX header's
                     // volume ID.
        if (len < 0x18) {
            ret(c, kInfoLengthMismatch, 20);
            return;
        }
        st64(c, out, 0);
        st(c, out + 8, volume_id(d));
        st(c, out + 12, 0u);
        rt::st8(mem(c), out + 16, 0, 0);
        io_status(c, iosb, kSuccess, 0x11);
        ret(c, kSuccess, 20);
        return;
    }
    const uint64_t cluster = cluster_bytes(d), sector = d.partition < 0 ? 2048 : 512;
    uint64_t total, avail = 0;
    if (d.partition < 0) {  // the disc: its files, in 2 KB sectors
        total = (tree_bytes(d.root, cluster) + cluster - 1) / cluster;
    } else {  // a partition: its size, less what its directory holds, within what the host has free
        total = kPartitions[d.partition].size / cluster;
        const uint64_t used = d.partition == 0 ? total : (tree_bytes(d.root, cluster) + cluster - 1) / cluster;
        std::error_code ec;
        const auto space = fs::space(d.partition == 0 ? d.root.parent_path() : d.root, ec);
        avail = std::min<uint64_t>(total - std::min(used, total), ec ? 0 : space.available / cluster);
    }
    uint32_t need;
    switch (cls) {
        case 3:  // FileFsSizeInformation: TotalAllocationUnits, AvailableAllocationUnits, SectorsPerAllocationUnit, BytesPerSector
            need = 24;
            if (len < need) break;
            st64(c, out, total);
            st64(c, out + 8, avail);
            st(c, out + 16, uint32_t(cluster / sector));
            st(c, out + 20, uint32_t(sector));
            break;
        case 7:  // FileFsFullSizeInformation: Total, CallerAvailable, ActualAvailable, SectorsPerAllocationUnit, BytesPerSector
            need = 32;
            if (len < need) break;
            st64(c, out, total);
            st64(c, out + 8, avail);
            st64(c, out + 16, avail);
            st(c, out + 24, uint32_t(cluster / sector));
            st(c, out + 28, uint32_t(sector));
            break;
        default:
            refused("NtQueryVolumeInformationFile", "information class", cls);
            io_status(c, iosb, kInvalidInfoClass, 0);
            ret(c, kInvalidInfoClass, 20);
            return;
    }
    if (len < need) {
        ret(c, kInfoLengthMismatch, 20);
        return;
    }
    io_status(c, iosb, kSuccess, need);
    ret(c, kSuccess, 20);
}

// ---------------------------------------------------------------- directories
bool wildcard(std::string_view mask, std::string_view name) {  // * and ?, case-insensitive
    if (mask.empty()) return true;
    size_t m = 0, n = 0, star = std::string_view::npos, back = 0;
    while (n < name.size()) {
        if (m < mask.size() && (mask[m] == '?' || std::tolower(static_cast<unsigned char>(mask[m])) ==
                                                      std::tolower(static_cast<unsigned char>(name[n])))) {
            ++m;
            ++n;
        } else if (m < mask.size() && mask[m] == '*') {
            star = m++;
            back = n;
        } else if (star != std::string_view::npos) {
            m = star + 1;
            n = ++back;
        } else {
            return false;
        }
    }
    while (m < mask.size() && mask[m] == '*') ++m;
    return m == mask.size();
}

// Synchronous I/O still completes an optional event and queues the user's APC
// for the scheduler's next alertable wait, like NtReadFile and NtWriteFile.
bool begin_io_completion(rt::Context& c, uint32_t& event_object) {
    const uint32_t event = arg(c, 1);
    event_object = event ? sched::event_object(event) : 0;
    if (event && !event_object) {
        ret(c, sched::handle_object(event) ? kObjectTypeMismatch : kInvalidHandle, 40);
        return false;
    }
    if (event_object) st(c, event_object + 4, 0);
    return true;
}

void complete_io(rt::Context& c, uint32_t event_object, uint32_t status, uint32_t information) {
    const uint32_t iosb = arg(c, 4);
    io_status(c, iosb, status, information);
    if (event_object) sched::set_event(event_object, 1);
    // (No completion APC for an error: an empty folder's "no such file", a
    // device request refused; as NtReadFile's.)
    if (const uint32_t apc = arg(c, 2); apc && !file_io::failed_at_once(status)) sched::queue_apc_self(apc, arg(c, 3), iosb, 0);
    ret(c, status, 40);
}

// NTSTATUS NtQueryDirectoryFile(HANDLE, HANDLE Event, PIO_APC_ROUTINE, PVOID ApcContext,
//     PIO_STATUS_BLOCK, PVOID FileInformation, ULONG Length, FILE_INFORMATION_CLASS,
//     POBJECT_STRING FileMask, BOOLEAN RestartScan) (207)
// FILE_DIRECTORY_INFORMATION (class 1): NextEntryOffset, FileIndex, four
// times, EndOfFile, AllocationSize, FileAttributes, FileNameLength, then the
// name in ANSI (the Xbox's form). One entry per call, as XAPI asks.
void nt_query_directory_file(rt::Context& c) {
    Handle* h = find(arg(c, 0));
    const uint32_t out = arg(c, 5), len = arg(c, 6), cls = arg(c, 7),
                   mask = arg(c, 8);
    const bool restart = (arg(c, 9) & 0xFF) != 0;
    if (cls != 1) {
        refused("NtQueryDirectoryFile", "information class", cls);
        ret(c, kInvalidInfoClass, 40);
        return;
    }
    if (!h || h->kind != Handle::Kind::Directory) {
        ret(c, h ? kInvalidParameter : kInvalidHandle, 40);
        return;
    }
    // Too small for an entry's fixed part: refused as the call's parameters
    // are checked (NT's), before its event is reset or an APC queued.
    if (len < 64) {
        ret(c, kInfoLengthMismatch, 40);
        return;
    }
    uint32_t event_object;
    if (!begin_io_completion(c, event_object)) return;
    if (!h->scanned || restart) {
        h->entries.clear();
        std::error_code ec;
        for (fs::directory_iterator it(h->host, ec), end; !ec && it != end; it.increment(ec)) h->entries.push_back(*it);
        if (ec) {
            h->scanned = false;
            complete_io(c, event_object, filesystem_status(ec), 0);
            return;
        }
        std::ranges::sort(h->entries, {}, [](const fs::directory_entry& e) { return lower(qilin::utf8_path(e.path().filename())); });
        h->cursor = 0;
        h->returned = false;
        if (mask || !h->scanned) h->mask = ansi(c, mask);
        h->scanned = true;
    }
    while (h->cursor < h->entries.size() && !wildcard(h->mask, qilin::utf8_path(h->entries[h->cursor].path().filename()))) ++h->cursor;
    if (h->cursor >= h->entries.size()) {
        // Nothing matched since the scan began (or restarted): no such file,
        // as for an empty directory, which XAPI's FindFirstFile turns into
        // ERROR_FILE_NOT_FOUND. A mask that skipped every entry used to
        // leave the cursor at the end and read as "no more files".
        const uint32_t status = h->returned ? kNoMoreFiles : kNoSuchFile;
        complete_io(c, event_object, status, 0);
        return;
    }
    const fs::path p = h->entries[h->cursor].path();
    const std::string name = qilin::utf8_path(p.filename());
    const uint32_t need = 64 + uint32_t(name.size());
    const uint64_t t = filetime(p), n = host_size(p);
    st(c, out, 0);
    st(c, out + 4, uint32_t(h->cursor));
    for (uint32_t k = 0; k < 4; ++k) st64(c, out + 8 + 8 * k, t);
    st64(c, out + 40, n);
    st64(c, out + 48, (n + 0xFFF) & ~uint64_t(0xFFF));
    st(c, out + 56, attributes(p, h->device->writable));
    // The name's length as written: on a short buffer, what fitted (FastFat's),
    // so a caller reading FileNameLength bytes stays within what it was given.
    const uint32_t fit = std::min<uint32_t>(uint32_t(name.size()), len - 64);
    st(c, out + 60, fit);
    for (uint32_t k = 0; k < fit; ++k) rt::st8(mem(c), out + 64 + k, uint8_t(name[k]), 0);
    ++h->cursor;
    h->returned = true;
    const uint32_t status = fit < name.size() ? kBufferOverflow : kSuccess;
    complete_io(c, event_object, status, std::min(need, len));
}

// ---------------------------------------------------------------- device control
// NTSTATUS NtDeviceIoControlFile / NtFsControlFile(HANDLE, HANDLE Event,
//     PIO_APC_ROUTINE, PVOID ApcContext, PIO_STATUS_BLOCK, ULONG IoControlCode,
//     PVOID InputBuffer, ULONG InputBufferLength, PVOID OutputBuffer,
//     ULONG OutputBufferLength) (196, 200)
// There's no drive behind the disc: SCSI pass-through (XAPI's DVD
// authentication check at start-up, whose result it ignores) and other
// device requests fail as an empty drive would.
// The hard disk's partitions answer the two disk queries XAPI's formatter
// makes, from the retail partition table.
void nt_device_io_control_file(rt::Context& c) {
    Handle* h = find(arg(c, 0));
    const uint32_t code = arg(c, 5), out = arg(c, 8), out_len = arg(c, 9);
    if (!h) {
        ret(c, kInvalidHandle, 40);
        return;
    }
    uint32_t event_object;
    if (!begin_io_completion(c, event_object)) return;
    uint32_t status = kInvalidDeviceRequest, info = 0;
    const int part = h->kind == Handle::Kind::Device ? h->device->partition : -1;
    if (part >= 0 && code == 0x70000) {  // IOCTL_DISK_GET_DRIVE_GEOMETRY: the whole disk, one sector per "cylinder"
        if (out_len < 24) {
            status = kBufferTooSmall;
        } else {
            st64(c, out, kDiskBytes / 512);  // Cylinders
            st(c, out + 8, 12);              // MediaType: FixedMedia
            st(c, out + 12, 1);              // TracksPerCylinder
            st(c, out + 16, 1);              // SectorsPerTrack
            st(c, out + 20, 512);            // BytesPerSector
            status = kSuccess;
            info = 24;
        }
    } else if (part >= 0 && code == 0x74004) {  // IOCTL_DISK_GET_PARTITION_INFO
        if (out_len < 32) {
            status = kBufferTooSmall;
        } else {
            const PartitionGeometry g = kPartitions[part];
            st64(c, out, g.offset);                   // StartingOffset
            st64(c, out + 8, g.size);                 // PartitionLength
            st(c, out + 16, uint32_t(g.offset / 512)); // HiddenSectors
            st(c, out + 20, uint32_t(part));          // PartitionNumber
            rt::st8(mem(c), out + 24, 0, 0);          // PartitionType
            rt::st8(mem(c), out + 25, 0, 0);          // BootIndicator
            rt::st8(mem(c), out + 26, 1, 0);          // RecognizedPartition
            rt::st8(mem(c), out + 27, 0, 0);          // RewritePartition
            status = kSuccess;
            info = 32;
        }
    } else if (part >= 0) {
        refused("NtDeviceIoControlFile", "control code", code);
    }
    // The disc: no drive behind it, so SCSI pass-through (XAPI's DVD
    // authentication check, whose result it ignores) fails as on an empty drive.
    complete_io(c, event_object, status, info);
}

// FSCTL_DISMOUNT_VOLUME, which XAPI's formatter sends when it's done: there's
// no cached volume state to drop.
void nt_fs_control_file(rt::Context& c) {
    Handle* h = find(arg(c, 0));
    const uint32_t code = arg(c, 5);
    if (!h) {
        ret(c, kInvalidHandle, 40);
        return;
    }
    uint32_t event_object;
    if (!begin_io_completion(c, event_object)) return;
    if (code != 0x90020) refused("NtFsControlFile", "control code", code);
    complete_io(c, event_object, code == 0x90020 ? kSuccess : kInvalidDeviceRequest, 0);
}

// ---------------------------------------------------------------- symbolic links
// NTSTATUS IoCreateSymbolicLink(POBJECT_STRING SymbolicLinkName, POBJECT_STRING DeviceName) (67)
void io_create_symbolic_link(rt::Context& c) {
    const std::string link = lower(ansi(c, arg(c, 0))), target = ansi(c, arg(c, 1));
    uint32_t status = kSuccess;
    if (link.empty()) status = kObjectNameInvalid;
    else if (links().contains(link)) status = kNameCollision;
    else links()[link] = target.ends_with('\\') ? target.substr(0, target.size() - 1) : target;
    ret(c, status, 8);
}
// NTSTATUS IoDeleteSymbolicLink(POBJECT_STRING) (69)
void io_delete_symbolic_link(rt::Context& c) {
    ret(c, links().erase(lower(ansi(c, arg(c, 0)))) ? kSuccess : kNameNotFound, 4);
}
// NTSTATUS NtOpenSymbolicLinkObject(PHANDLE, POBJECT_ATTRIBUTES) (203)
void nt_open_symbolic_link_object(rt::Context& c) {
    // OBJECT_ATTRIBUTES: RootDirectory, ObjectName. A name under
    // ObDosDevicesDirectory() ("D:" with the root 0xFFFFFFFD) is \??\D:.
    const uint32_t oa = arg(c, 1), root = ld(c, oa);
    std::string name = lower(ansi(c, ld(c, oa + 4)));
    if (root == 0xFFFFFFFDu && !name.starts_with('\\')) name = "\\??\\" + name;
    const auto it = links().find(name);
    if (it == links().end()) {
        ret(c, kNameNotFound, 8);
        return;
    }
    Handle h{Handle::Kind::Link};
    h.object = it->second;
    st(c, arg(c, 0), new_handle(std::move(h)));
    ret(c, kSuccess, 8);
}
// NTSTATUS NtQuerySymbolicLinkObject(HANDLE, POBJECT_STRING LinkTarget, PULONG ReturnedLength) (215)
void nt_query_symbolic_link_object(rt::Context& c) {
    Handle* h = find(arg(c, 0));
    const uint32_t target = arg(c, 1), plen = arg(c, 2);
    // Another kind of object's handle: NT's STATUS_OBJECT_TYPE_MISMATCH,
    // and a target that doesn't fit STATUS_BUFFER_TOO_SMALL (an error, not
    // the warning STATUS_BUFFER_OVERFLOW: nothing is copied).
    if (!h || h->kind != Handle::Kind::Link) {
        ret(c, h ? 0xC0000024 : kInvalidHandle, 12);
        return;
    }
    const uint32_t max = rt::ld16(mem(c), target + 2, 0), buf = ld(c, target + 4);
    const uint32_t n = uint32_t(h->object.size());
    if (plen) st(c, plen, n);
    if (n > max) {
        ret(c, 0xC0000023, 12);
        return;
    }
    for (uint32_t k = 0; k < n; ++k) rt::st8(mem(c), buf + k, uint8_t(h->object[k]), 0);
    rt::st16(mem(c), target, uint16_t(n), 0);
    ret(c, kSuccess, 12);
}

// NTSTATUS FscSetCacheSize(ULONG NumberOfCachePages) (37): the size of the
// kernel's file cache, which the title takes out of its 64 MB. The host
// caches files itself, so the pages aren't taken from guest RAM.
void fsc_set_cache_size(rt::Context& c) { ret(c, kSuccess, 4); }

struct IoFn {
    const char* name;
    uint16_t arg_bytes;
    HleFn fn;
};
template <HleFn F>
void serialised(rt::Context& c) {
    // A read holding the lock without the processor: this call waits for it
    // without the processor too, so the game's other threads run meanwhile.
    std::unique_lock lock = sched::lock_without_processor(io_lock());
    t_io_lock = &lock;
    F(c);
    t_io_lock = nullptr;
}
constexpr IoFn kIo[] = {
    {"FscSetCacheSize", 4, serialised<fsc_set_cache_size>},
    {"NtCreateFile", 36, serialised<nt_create_file>},
    {"NtOpenFile", 24, serialised<nt_open_file>},
    {"NtClose", 4, serialised<nt_close>},
    {"NtReadFile", 32, serialised<nt_read_file>},
    {"NtWriteFile", 32, serialised<nt_write_file>},
    {"NtFlushBuffersFile", 8, serialised<nt_flush_buffers_file>},
    {"NtQueryInformationFile", 20, serialised<nt_query_information_file>},
    {"NtSetInformationFile", 20, serialised<nt_set_information_file>},
    {"NtQueryFullAttributesFile", 8, serialised<nt_query_full_attributes_file>},
    {"NtQueryVolumeInformationFile", 20, serialised<nt_query_volume_information_file>},
    {"NtQueryDirectoryFile", 40, serialised<nt_query_directory_file>},
    {"NtDeviceIoControlFile", 40, serialised<nt_device_io_control_file>},
    {"NtFsControlFile", 40, serialised<nt_fs_control_file>},
    {"IoCreateSymbolicLink", 8, serialised<io_create_symbolic_link>},
    {"IoDeleteSymbolicLink", 4, serialised<io_delete_symbolic_link>},
    {"NtOpenSymbolicLinkObject", 8, serialised<nt_open_symbolic_link_object>},
    {"NtQuerySymbolicLinkObject", 12, serialised<nt_query_symbolic_link_object>},
};

}  // namespace

// The disc's files read through once, in the background, as the game
// starts: the system then has them in memory, and the game's own reads
// (which it makes on the thread that draws) don't wait for the disk. On a
// hard disk that wait is 15-20 ms a read (GBTGhoulies' measurement, its
// 0.43.0, where this comes from): three dropped frames at 144 Hz.
//
// First those the game opened in earlier runs, in that order (`list`, disc_order.hpp),
// then the rest by name. No more than `limit` bytes: on a computer with little
// memory more would only push out what was read first, and other programs'. The
// thread stands behind the game's.
void warm_disc(fs::path disc, fs::path list, uint64_t limit) try {
    std::thread([disc = std::move(disc), list = std::move(list), limit] {
        sched::run_behind();
        const auto t0 = std::chrono::steady_clock::now();
        // A quarter megabyte at a time, and none while the game is reading
        // or has read in the last 50 ms: on a hard disk the two would
        // otherwise take turns seeking, and the game's reads (bunched as a
        // scene loads) waited 60-150 ms behind this one's.
        std::vector<char> block(1 << 18);
        auto stand_aside = [] {
            using Clock = std::chrono::steady_clock;
            while (g_game_reads.load(std::memory_order_relaxed) > 0 ||
                   Clock::now().time_since_epoch().count() - g_last_game_read.load(std::memory_order_relaxed) <
                       std::chrono::duration_cast<Clock::duration>(std::chrono::milliseconds(50)).count())
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
        };
        uint64_t total = 0;
        std::error_code ec;
        std::vector<fs::path> files;
        for (auto it = fs::recursive_directory_iterator(disc, fs::directory_options::skip_permission_denied, ec); !ec && it != fs::recursive_directory_iterator();
             it.increment(ec))
            if (it->is_regular_file(ec)) files.push_back(it->path());
        const size_t known = DiscOrder::arrange(files, disc, DiscOrder::read(list));
        const char* const trace = std::getenv("QILIN_TRACE_FILES");  // (each file as it is read)
        size_t read = 0;
        for (const fs::path& f : files) {
            if (total >= limit) break;
            ++read;
            if (trace && *trace == '1') std::fprintf(stderr, "qilin: read ahead: %s\n", DiscOrder::name(f, disc).c_str());
            std::ifstream in(f, std::ios::binary);
            while (total < limit) {
                stand_aside();
                if (!in.read(block.data(), std::streamsize(block.size())) && in.gcount() <= 0) break;
                total += uint64_t(in.gcount());
            }
        }
        std::fprintf(stderr, "qilin: %zu of the disc's %zu files (%.0f MB), %zu in the order earlier runs opened them, read into the system's memory in %.1f s\n", read, files.size(), double(total) / 1e6, std::min(known, read),
                     std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    }).detach();
} catch (const std::system_error&) {
    // (no thread to be had: the game reads the disc itself)
}

uint64_t take_file_read_ns() { return g_io_ns.exchange(0); }
AsyncReads async_reads() {
    return {g_async_reads[0].load(std::memory_order_relaxed), g_async_reads[1].load(std::memory_order_relaxed),
            g_async_reads[2].load(std::memory_order_relaxed)};
}

namespace {
// The files of the player's mods (platform/mods.hpp), and what they came to, for the log and the menu.
void open_mods(const IoConfig& cfg) {
    const auto on_disc = [&](const std::string& name) {
        fs::path p = cfg.disc;
        for (const fs::path& part : native_path(name)) p = child(p, qilin::utf8_path(part));
        std::error_code none;
        return fs::is_regular_file(p, none);
    };
    platform::found_files().new_mods();
    for (const std::string& name : platform::archives_in(cfg.mods))
        qilin::log_error("qilin: mods: %s is an archive, which isn't read: unpack it into a folder of its own there\n", name.c_str());
    mod_files().open(cfg.mods, on_disc);
    struct Came {
        size_t files = 0, strange = 0;
        std::string names;  // of those the disc has none of
    };
    std::map<std::string, Came> said;
    for (const auto& [name, file] : mod_files().all()) {
        Came& mod = said[file.mod];
        ++mod.files;
        if (!on_disc(name)) mod.names += (mod.names.empty() ? "" : ", ") + name, ++mod.strange;
    }
    for (const auto& [mod, came] : said) {
        platform::found_files().mod(mod, came.files, came.strange);
        qilin::log_out("qilin_run: mod \"%s\": %zu files in place of the disc's%s%s\n", mod.c_str(), came.files - came.strange,
                       came.names.empty() ? "" : "; the disc has no ", came.names.c_str());
    }
}
}  // namespace

void register_kernel_io(const IoConfig& cfg) {
    saves::given_name = [](const fs::path& path) { return platform::given_name(path.parent_path() / "SaveMeta.xbx"); };
    // (Kept only where the disc is read ahead: a test's run says nothing of a player's.)
    const fs::path order = cfg.warm_disc ? cfg.data / "disc-order.txt" : fs::path();
    disc_order().begin(order);
    if (cfg.warm_disc) warm_disc(cfg.disc, order, cfg.warm_limit);
    devices().clear();
    links().clear();
    handles().clear();
    made_roots().clear();
    closer().wait_closed({});  // (a test's earlier run)
    save_notes().new_run();
    open_mods(cfg);
    recover_cut_saves(cfg.data);
    put_earlier_save_back(cfg.data);
    devices().push_back({"\\device\\cdrom0", cfg.disc, false, -1, {}});
    devices().push_back({"\\device\\harddisk0\\partition0", cfg.data / "partition0.bin", true, 0, {}});
    for (int p = 1; p <= 6; ++p)
        devices().push_back({strf("\\device\\harddisk0\\partition%d", p), cfg.data / strf("partition%d", p), true, p,
                             cfg.data / strf("partition%d.fatx", p)});
    for (const IoFn& k : kIo) {
        const KernelExport* e = kernel_export(k.name);
        if (!e || e->data || e->arg_bytes != k.arg_bytes) {
            std::fprintf(stderr, "qilin: kernel replacement %s doesn't match the export table\n", k.name);
            std::abort();
        }
        register_hle(kernel_addr(e->ordinal), e->name, k.fn);
    }
}

void add_disc_fallback(const std::string& missing, const std::string& stand_in) { disc_fallbacks()[lower(missing)] = stand_in; }

// (And the settings and the window's place, still being written.)
void finish_file_work() {
    disc_order().keep();
    closer().wait_closed({});
    platform::file_writes().wait();
}
void settle_file_work() {
    // (Neither's lock is taken, which the thread that failed may hold; one limit for both.)
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while ((g_file_work.load() > 0 || !platform::file_writes().looks_idle()) && std::chrono::steady_clock::now() < until)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
}

}  // namespace qilin::host

