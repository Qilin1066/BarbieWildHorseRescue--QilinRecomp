// sched::Blocking on the real-time scheduler (host_tests runs the scheduler
// on virtual time, where it never gives the processor up): a guest thread in
// a host call lets another of its priority run, has the processor back with
// the disk's priority increment after, and a file read through it completes
// as before (its bytes, status block, event and file position).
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
#include <string>
#include <thread>

#include "host.hpp"
#include "sched.hpp"

namespace {
using namespace qilin;
int failures = 0;
#define CHECK(cond)                                                                      \
    do {                                                                                 \
        if (!(cond)) {                                                                   \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                  \
        }                                                                                \
    } while (0)

constexpr uint32_t kWorker = 0x12340000;  // a made-up start routine: the call below stands in for it
std::atomic<bool> g_worker_ran{false};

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
    namespace fs = std::filesystem;
    host::use_test_build_tables();
    host::register_kernel();
    const fs::path root = fs::temp_directory_path() / "qilin_sched_blocking_test";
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
    CHECK(g.call("NtReadFile", {file, event, 0, 0, iosb, buf, 6, off}) == 0);
    CHECK(g.u32(iosb) == 0 && g.u32(iosb + 4) == 6 && std::memcmp(g.ram.get() + buf, "456789", 6) == 0);
    CHECK(g.call("NtWaitForSingleObject", {event, 0, immediate}) == 0);
    CHECK(g.call("NtReadFile", {file, 0, 0, 0, iosb, buf, 32, 0}) == 0);  // from the file position
    CHECK(g.u32(iosb + 4) == 6 && std::memcmp(g.ram.get() + buf, "abcdef", 6) == 0);
    CHECK(g.call("NtReadFile", {file, 0, 0, 0, iosb, buf, 32, 0}) == 0xC0000011);  // STATUS_END_OF_FILE
    CHECK(g.call("NtClose", {file}) == 0 && g.call("NtClose", {event}) == 0);

    fs::remove_all(root, ec);
    if (!failures) std::printf("sched blocking tests passed\n");
    std::fflush(nullptr);
    std::_Exit(failures ? 1 : 0);  // the scheduler's clock thread is detached and keeps running
}
