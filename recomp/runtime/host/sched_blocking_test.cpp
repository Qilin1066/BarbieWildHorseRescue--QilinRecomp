// sched::Blocking on the real-time scheduler (host_tests runs the scheduler
// on virtual time, where it never gives the processor up): a guest thread in
// a host call lets another of its priority run, has the processor back with
// the disk's priority increment after, and a file read through it completes
// as before (its bytes, status block, event and file position), as does a
// save's write; a lock held by a thread without the processor is waited
// for without it too, and counted; one that asks for it again and again
// (a load of many reads) doesn't keep a waiting one from its turn.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <thread>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "host.hpp"
#include "sched.hpp"
#include "test_crash.hpp"

namespace {
using namespace qilin;
int failures = 0;
#define CHECK(cond)                                                                      \
    do {                                                                                 \
        host::test::at_check(__LINE__, #cond);                                           \
        if (!(cond)) {                                                                   \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                  \
        }                                                                                \
    } while (0)

// Made-up start routines: the call below stands in for them. Each notes it ran.
constexpr uint32_t kWorker = 0x12340000, kLockWorker = 0x12340010, kWriteWorker = 0x12340020, kReadWorker = 0x12340030, kLoader = 0x12340040;
#if defined(_WIN32)
constexpr uint32_t kSender = 0x12340050;
#endif
std::atomic<bool> g_worker_ran{false}, g_lock_worker_ran{false}, g_write_worker_ran{false}, g_read_worker_ran{false};

// A load of many reads: the lock held through each "host read" of 20 ms, the next one asked for at once.
host::sched::TurnLock g_load_lock;
std::atomic<int> g_loads{0};
constexpr int kLoads = 25;
void load() {
    for (int k = 0; k < kLoads; ++k) {
        std::unique_lock held = host::sched::lock_without_processor(g_load_lock);
        host::sched::Blocking read;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        ++g_loads;
        held.unlock();
    }
}

#if defined(_WIN32)
// The game's thread keeps the processor while a graphics driver's thread sends
// the window messages and waits for their answers.
HWND g_window = nullptr;
std::atomic<int> g_answered{-1};
void send_messages() {
    std::thread([] {
        int length = 0;
        for (int k = 0; k < 3; ++k) {
            DWORD_PTR said = 0;
            if (SendMessageTimeoutW(g_window, WM_GETTEXTLENGTH, 0, 0, SMTO_NORMAL, 3000, &said)) length += int(said);
        }
        g_answered = length;
    }).join();
}
#endif

struct Guest {
    std::unique_ptr<uint8_t[]> ram = std::make_unique<uint8_t[]>(0x100000);
    rt::Context c{};
    uint32_t next = 0x1000;
    Guest() {
        std::memset(ram.get(), 0, 0x100000);
        c.mem = ram.get();
        c.mem_size = 0x100000;
    }
    uint32_t alloc(uint32_t n) {
        const uint32_t at = next;
        next = (next + n + 15) & ~15u;
        return at;
    }
    uint32_t u32(uint32_t a) const {
        uint32_t v;
        std::memcpy(&v, ram.get() + a, 4);
        return v;
    }
    uint32_t object_string(const std::string& s) {  // Length, MaximumLength, Buffer
        const uint32_t buf = alloc(uint32_t(s.size() + 1)), str = alloc(8);
        std::memcpy(ram.get() + buf, s.c_str(), s.size() + 1);
        const uint16_t len = uint16_t(s.size()), max = uint16_t(s.size() + 1);
        std::memcpy(ram.get() + str, &len, 2);
        std::memcpy(ram.get() + str + 2, &max, 2);
        std::memcpy(ram.get() + str + 4, &buf, 4);
        return str;
    }
    uint32_t attributes(const std::string& name, uint32_t root) {  // OBJECT_ATTRIBUTES
        const uint32_t oa = alloc(12), str = object_string(name), flags = 0x40;
        std::memcpy(ram.get() + oa, &root, 4);
        std::memcpy(ram.get() + oa + 4, &str, 4);
        std::memcpy(ram.get() + oa + 8, &flags, 4);
        return oa;
    }
    uint32_t call(const char* fn, std::initializer_list<uint32_t> args) {
        const host::KernelExport* e = host::kernel_export(std::string_view(fn));
        c.esp = 0xF0000 - 4 * uint32_t(args.size() + 1);
        const uint32_t ret_to = 0x5555;
        std::memcpy(ram.get() + c.esp, &ret_to, 4);
        uint32_t k = 4;
        for (uint32_t a : args) std::memcpy(ram.get() + c.esp + (k += 4) - 4, &a, 4);
        rt::call_unlifted(c, host::kernel_addr(e->ordinal));
        return c.eax;
    }
};
}  // namespace

int main() {
    host::test::tell_crashes();
    namespace fs = std::filesystem;
    host::use_test_build_tables();
    host::register_kernel();
    const fs::path root = (fs::temp_directory_path() / "qilin_sched_blocking_test").concat("-" + std::to_string(std::random_device{}()));
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "disc", ec);
    std::ofstream(root / "disc" / "data.bin", std::ios::binary) << "0123456789abcdef";
    host::register_kernel_io({root / "disc", root / "hdd"});

    Guest g;
    const host::MemoryMap map{uint32_t(g.c.mem_size)};
    host::set_memory_map(map);
    host::vm().init(g.ram.get(), 0x10000, 0x80000);
    host::init_main_thread(g.c, map.kpcr(), map.kthread(), map.stack_top(), 0x10000, 0);
    {
        host::sched::Blocking before;  // no scheduler yet: nothing to give up
        CHECK(!before.released());
    }
    host::sched::init_main(g.c, map.kthread(), [](rt::Context&, uint32_t fn, std::initializer_list<uint32_t>) {
        if (fn == kWorker) g_worker_ran = true;
        if (fn == kLockWorker) g_lock_worker_ran = true;
        if (fn == kWriteWorker) g_write_worker_ran = true;
        if (fn == kReadWorker) g_read_worker_ran = true;
        if (fn == kLoader) load();
#if defined(_WIN32)
        if (fn == kSender) send_messages();
#endif
    });
    const rt::Mem mem{g.c.mem, g.c.mem_size};
    const uint32_t out = g.alloc(4), immediate = g.alloc(8);

    // A thread of the main one's priority: ready, but the main thread keeps
    // the processor (it never reaches a preemption point here).
    CHECK(g.call("PsCreateSystemThreadEx", {out, 0, 0, 0, 0, kWorker, 0, 0, 0, 0}) == 0);
    const uint32_t worker = g.u32(out);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK(!g_worker_ran);

    // At DISPATCH_LEVEL a host call keeps the processor.
    rt::st8(mem, map.kpcr() + 0x24, 2, 0);
    {
        host::sched::Blocking raised;
        CHECK(!raised.released());
    }
    rt::st8(mem, map.kpcr() + 0x24, 0, 0);

    // In a host call it gives the processor up: the other thread runs (and
    // here ends); then it has the processor back, a step above its priority.
    {
        host::sched::Blocking call;
        CHECK(call.released());
        for (int k = 0; k < 400 && !g_worker_ran; ++k) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        CHECK(g_worker_ran);
        call.end();
        CHECK(!call.released());
        CHECK(rt::ld8(mem, map.kthread() + 0x8C, 0) == 9);  // KTHREAD Priority: 8 and the disk's increment
    }
    CHECK(g.call("NtWaitForSingleObject", {worker, 0, immediate}) == 0);  // the worker ended

    // A lock that a thread without the processor holds (the I/O lock, held
    // through a host read): waited for without the processor, so a thread
    // that is ready runs meanwhile; then the lock is taken, the processor back.
    {
        host::sched::TurnLock m;
        std::atomic<bool> held{false};
        std::thread holder([&] {
            const std::lock_guard hold(m);
            held = true;
            for (int k = 0; k < 400 && !g_lock_worker_ran; ++k) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        });
        while (!held) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        CHECK(g.call("PsCreateSystemThreadEx", {out, 0, 0, 0, 0, kLockWorker, 0, 0, 0, 0}) == 0);
        const uint32_t lock_worker = g.u32(out);
        {
            std::unique_lock taken = host::sched::lock_without_processor(m);
            CHECK(taken.owns_lock() && g_lock_worker_ran);
        }
        holder.join();
        CHECK(g.call("NtWaitForSingleObject", {lock_worker, 0, immediate}) == 0);
        // Uncontended: taken at once, nothing given up.
        std::unique_lock free_lock = host::sched::lock_without_processor(m);
        CHECK(free_lock.owns_lock());
        // Counted for the long-frame log: the one wait for the lock, and the
        // host calls that gave the processor up (this one and the first).
        const host::sched::Contention waits = host::sched::contention_totals();
        CHECK(waits.lock_waits == 1 && waits.lock_wait_ns > 0 && waits.released >= 2);
    }

    // A thread loading with many reads, one right after the other: a read
    // asked for meanwhile waits for the one under way, not for the load.
    {
        CHECK(g.call("PsCreateSystemThreadEx", {out, 0, 0, 0, 0, kLoader, 0, 0, 0, 0}) == 0);
        const uint32_t loader = g.u32(out);
        int worst = 0;
        for (int k = 0; k < 4; ++k) {
            {
                host::sched::Blocking away;  // (the loader has the processor meanwhile)
                std::this_thread::sleep_for(std::chrono::milliseconds(30));
            }
            const int before = g_loads;
            const std::unique_lock mine = host::sched::lock_without_processor(g_load_lock);
            worst = std::max(worst, g_loads - before);
        }
        CHECK(g_loads < kLoads && worst <= 2);
        CHECK(g.call("NtWaitForSingleObject", {loader, 0, 0}) == 0);
        CHECK(g_loads == kLoads);
    }

    // A file read that gives the processor up completes as before: its
    // bytes, its status block, its event set again, the file position on.
    constexpr uint32_t kDos = 0xFFFFFFFD;  // ObDosDevicesDirectory()
    CHECK(g.call("IoCreateSymbolicLink", {g.object_string("\\??\\D:"), g.object_string("\\Device\\CdRom0")}) == 0);
    const uint32_t iosb = g.alloc(8), buf = g.alloc(32), off = g.alloc(8);
    CHECK(g.call("NtOpenFile", {out, 0x80100000, g.attributes("D:\\data.bin", kDos), iosb, 1, 0x60}) == 0);
    const uint32_t file = g.u32(out);
    CHECK(g.call("NtCreateEvent", {out, 0, 0, 1}) == 0);  // a notification event, set
    const uint32_t event = g.u32(out);
    std::memset(g.ram.get() + off, 0, 8);
    std::memcpy(g.ram.get() + off, "\x04", 1);
    CHECK(g.call("PsCreateSystemThreadEx", {out, 0, 0, 0, 0, kReadWorker, 0, 0, 0, 0}) == 0);
    const uint32_t read_worker = g.u32(out);
    CHECK(g.call("NtReadFile", {file, event, 0, 0, iosb, buf, 6, off}) == 0);
    CHECK(g.u32(iosb) == 0 && g.u32(iosb + 4) == 6 && std::memcmp(g.ram.get() + buf, "456789", 6) == 0);
    CHECK(g_read_worker_ran);  // it ran during the host read
    CHECK(g.call("NtWaitForSingleObject", {read_worker, 0, immediate}) == 0);
    CHECK(g.call("NtWaitForSingleObject", {event, 0, immediate}) == 0);
    CHECK(g.call("NtReadFile", {file, 0, 0, 0, iosb, buf, 32, 0}) == 0);  // from the file position
    CHECK(g.u32(iosb + 4) == 6 && std::memcmp(g.ram.get() + buf, "abcdef", 6) == 0);
    CHECK(g.call("NtReadFile", {file, 0, 0, 0, iosb, buf, 32, 0}) == 0xC0000011);  // STATUS_END_OF_FILE
    CHECK(g.call("NtClose", {file}) == 0);

    // A read on a handle opened for asynchronous I/O is counted by how its
    // end would be told (here an event), and still completes in the call.
    CHECK(g.call("NtOpenFile", {out, 0x80100000, g.attributes("D:\\data.bin", kDos), iosb, 1, 0x40}) == 0);
    const uint32_t async_file = g.u32(out);
    std::memcpy(g.ram.get() + off, "\x0A", 1);
    const host::AsyncReads async_before = host::async_reads();
    CHECK(g.call("NtReadFile", {async_file, event, 0, 0, iosb, buf, 4, off}) == 0);
    CHECK(g.u32(iosb) == 0 && g.u32(iosb + 4) == 4 && std::memcmp(g.ram.get() + buf, "abcd", 4) == 0);
    CHECK(host::async_reads().evented == async_before.evented + 1 && host::async_reads().polled == async_before.polled);
    CHECK(g.call("NtClose", {async_file}) == 0 && g.call("NtClose", {event}) == 0);

    // A save's write gives the processor up too, and completes as before:
    // the bytes on the disk, the status block, the file position on, the
    // save history's copy of what it replaced.
    fs::create_directories(root / "hdd" / "partition1", ec);
    std::ofstream(root / "hdd" / "partition1" / "save.dat", std::ios::binary) << "old";
    CHECK(g.call("NtCreateFile", {out, 0xC0100000, g.attributes("\\Device\\Harddisk0\\Partition1\\save.dat", 0), iosb, 0, 0x80, 0, 3, 0x60}) == 0);
    const uint32_t save = g.u32(out);
    std::memcpy(g.ram.get() + buf, "new save", 8);
    CHECK(g.call("PsCreateSystemThreadEx", {out, 0, 0, 0, 0, kWriteWorker, 0, 0, 0, 0}) == 0);
    const uint32_t write_worker = g.u32(out);
    CHECK(g.call("NtWriteFile", {save, 0, 0, 0, iosb, buf, 8, 0}) == 0);
    CHECK(g.u32(iosb) == 0 && g.u32(iosb + 4) == 8);
    CHECK(g_write_worker_ran);  // it ran during the host write
    CHECK(g.call("NtWaitForSingleObject", {write_worker, 0, immediate}) == 0);
    CHECK(g.call("NtWriteFile", {save, 0, 0, 0, iosb, buf, 4, 0}) == 0);  // at the file position: after the first
    CHECK(g.call("NtClose", {save}) == 0);
    host::finish_file_work();
    std::string written, kept;
    std::getline(std::ifstream(root / "hdd" / "partition1" / "save.dat", std::ios::binary), written);
    std::getline(std::ifstream(root / "hdd" / "save-history" / "partition1" / "save.dat" / "1.bin", std::ios::binary), kept);
    CHECK(written == "new savenew ");
    CHECK(kept == "old");

    // The clock's thread rests while no guest thread has the processor, not a
    // look each millisecond; KeTickCount is right as soon as one has it again,
    // and goes on.
    {
        const uint32_t ticks = g.alloc(4);
        host::sched::set_data_export(156, ticks);  // KeTickCount
        const auto now = [] { return std::chrono::steady_clock::now(); };
        host::sched::sleep_until(now() + std::chrono::milliseconds(30));
        uint64_t looked = 0;
        for (int tries = 0; tries < 3 && !(looked >= 1 && looked <= 30); ++tries) {  // (a busy computer can spoil one; a clock that looks each millisecond fails them all)
            const uint32_t first = g.u32(ticks);
            const auto from = now();
            const uint64_t looks = host::sched::clock_looks();
            host::sched::sleep_until(from + std::chrono::milliseconds(400));
            looked = host::sched::clock_looks() - looks;
            CHECK(g.u32(ticks) - first >= 399);
        }
        if (!(looked >= 1 && looked <= 30)) std::printf("the clock's thread looked %llu times in 400 ms\n", static_cast<unsigned long long>(looked));
        CHECK(looked >= 1 && looked <= 30);  // (400 before)
        const uint32_t held = g.u32(ticks);
        for (int k = 0; k < 1000 && g.u32(ticks) - held < 20; ++k) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        CHECK(g.u32(ticks) - held >= 20);  // this thread has the processor: the ticks go on by themselves
    }

#if defined(_WIN32)
    // The window's thread, waiting for the processor, answers what the window
    // is sent. (The game stood still for good.)
    {
        g_window = CreateWindowExW(0, L"STATIC", L"window", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
        CHECK(g_window != nullptr);
        CHECK(g.call("PsCreateSystemThreadEx", {out, 0, 0, 0, 0, kSender, 0, 0, 0, 0}) == 0);
        const auto from = std::chrono::steady_clock::now();
        while (g_answered < 0 && std::chrono::steady_clock::now() - from < std::chrono::seconds(20))
            host::sched::sleep_until(std::chrono::steady_clock::now() + std::chrono::milliseconds(10));
        const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - from).count();
        if (g_answered != 18 || took >= 2000) std::printf("the window's messages: %d answered in %lld ms\n", g_answered / 6, static_cast<long long>(took));
        CHECK(g_answered == 18 && took < 2000);
        DestroyWindow(g_window);
    }
#endif

    fs::remove_all(root, ec);
    if (!failures) std::printf("sched blocking tests passed\n");
    std::fflush(nullptr);
    std::_Exit(failures ? 1 : 0);  // the scheduler's clock thread is detached and keeps running
}
