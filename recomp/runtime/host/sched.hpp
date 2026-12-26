// The kernel's threads and scheduler. The Xbox has one processor: one
// guest thread runs at a time, the highest-priority ready one, preempted
// when its quantum ends with another of its priority ready, or at once by
// a higher one or a DPC (unless it runs at DISPATCH_LEVEL or above). Each
// guest thread here is a host thread with its own registers; the one that
// holds the processor runs, the others block. Switches happen where lifted
// code ticks (its backward branches, QILIN_TICK) and in the kernel's waits.
#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <initializer_list>
#include <mutex>

#include "guest.hpp"

namespace qilin::host::sched {

using Clock = std::chrono::steady_clock;

// The main thread: the host thread that calls this, already holding the
// processor, with the KTHREAD init_main_thread set up. Starts the clock.
// `call` runs a guest function from the runtime (host::call_guest; passed in
// so the library doesn't need lifted code linked).
using GuestCall = void (*)(rt::Context&, uint32_t, std::initializer_list<uint32_t>);
void init_main(rt::Context& c, uint32_t kthread, GuestCall call);
// A guest function called from kernel code (an APC's routine), through the
// call init_main was given, so the kernel needs no lifted code to link.
void call_guest(rt::Context& c, uint32_t fn, std::initializer_list<uint32_t> args);
bool started();
bool on_main_thread();  // the host thread the runtime started on (SDL's events go there)

// The calling guest thread gives up the processor until `t` (Swap's vblank
// wait, which blocks the thread on the console), letting others run.
void sleep_until(Clock::time_point t);
// The frame pacing's waits (d3d.cpp, from GBTGhoulies), on the host's clock:
// with virtual time each returns at once (the frame's wait is then a plain
// sleep_until, which moves virtual time on).
// yield_until: sleep_until, but over as soon as no other guest thread is
// ready to run (and no DPC waits): giving way to the others without idling
// the processor once they're done (a late frame).
void yield_until(Clock::time_point t);
// pace_until: sleep_until for a frame's wait: at `t` the thread takes the
// processor from one of its own priority at once rather than at that one's
// next wait or quantum's end (up to 20 ms), which left frames late with the
// game's work long done.
void pace_until(Clock::time_point t);
// precise_wait_until: waits on the host until `t`, holding the processor,
// to within a few microseconds (a high-resolution timer, then a short spin
// at a raised priority): the last stretch of a frame's wait, after
// pace_until has let the others run. In precise_wait.cpp.
void precise_wait_until(Clock::time_point t);
// How long before a wait's end its sleep is to end next, the rest spent looking at the clock: twice what the last one ended
// late, `least` to 2 ms. One that ends later counts at once, and is forgotten over some 16 waits. In precise_wait.cpp.
std::chrono::microseconds next_spin(std::chrono::microseconds was, std::chrono::microseconds late, std::chrono::microseconds least);
// Windows: that spin follows the timer's lateness, as it does elsewhere,
// rather than being 2 ms whatever happens: always but with the console's own
// frame rate (frame_pacing). A timer suddenly later than it has been ends
// that one frame late.
void spare_processor(bool spare);
// Windows: the process at above-normal priority (QILIN_PRIORITY=normal
// leaves it), so a busy machine's other programs (a build, say) don't take
// the processor from the game's threads for seconds: in GBTGhoulies' self
// test a ready thread at the same priority as theirs waited up to 2.8 s for
// its turn.
// Elsewhere the calling thread alone, the program's main one, as
// thread_priority.hpp has it. In precise_wait.cpp.
void run_above_background();
// Windows: the calling thread (the guest's clock, asleep but for a moment each
// millisecond) goes before the program's others when its time comes. At their
// priority it waited for its turn on a busy computer, some 20 ms, and the
// guest's timers and waits with it. Elsewhere as
// thread_priority.hpp has it for a clock. In precise_wait.cpp.
void run_on_time();
// The calling thread's work can wait, but holds what others may want
// meanwhile (a graphics driver's locks): a little behind the game's threads,
// never so far that it stands still with one. In precise_wait.cpp.
void run_behind();

// A host call that blocks (a file read): for its length the calling guest
// thread gives up the processor, as a thread waiting on a transfer does on
// the console, and the others run. At the end it is ready again with the
// disk's priority increment (1, the disc's and the hard disk's) and has the
// processor back before end() returns. Only in real time, on a guest thread
// holding the processor below DISPATCH_LEVEL; otherwise (virtual time, so
// deterministic runs stay so; before the scheduler starts; a DPC; at
// DISPATCH_LEVEL) the call holds the processor as before. While given up,
// the thread runs no guest code and touches no guest memory but what the
// transfer fills; kernel state it uses needs a lock of its own.
class Blocking {
public:
    Blocking();
    ~Blocking() { end(); }
    Blocking(const Blocking&) = delete;
    Blocking& operator=(const Blocking&) = delete;
    bool released() const { return released_; }
    void end();  // the processor taken back (once; the destructor's otherwise)

private:
    bool released_ = false;
};

// A lock that a thread may hold while it has given the processor up (the
// I/O manager's, held through a file's host read), taken by a guest thread
// without holding the processor while it waits: the others run meanwhile.
// It waits in Blocking until the lock is free, takes the processor back and
// tries again, so it never holds the lock while it waits for the processor
// (the thread running then may be waiting for the lock). Where Blocking
// keeps the processor (virtual time, DISPATCH_LEVEL, off a guest thread),
// a plain lock.
//
// In turn, as the console's drive takes its requests: once the lock is
// free, a call that comes later goes behind those waiting. (With a plain
// mutex the thread that had just let go took it again for its next read
// before a waiting one had the processor back: a level's load of many
// reads could keep a block of music waiting through all of them.) A turn
// not taken within kTurn (its thread suspended, or kept from the processor
// by one of a higher priority) holds nobody up, but isn't lost.
class TurnLock {
public:
    void lock();      // whoever waits: for calls that keep the processor
    bool try_lock();  // only if nobody's turn it is
    void unlock();

private:
    friend std::unique_lock<TurnLock> lock_without_processor(TurnLock& m);
    static constexpr auto kTurn = std::chrono::milliseconds(20);
    uint64_t wait_in_line();
    void wait_for_turn(uint64_t turn);  // until the lock is free for it (it isn't taken yet)
    bool take_turn(uint64_t turn);      // false: another has the lock (the turn stays)
    void leave_line(uint64_t turn);
    bool passed_over() const { return std::chrono::steady_clock::now() - freed_ >= kTurn; }

    std::mutex mutex_;  // held for moments only
    std::condition_variable changed_;
    bool held_ = false;
    std::chrono::steady_clock::time_point freed_{};
    std::deque<uint64_t> line_;
    uint64_t next_ = 0;
};
std::unique_lock<TurnLock> lock_without_processor(TurnLock& m);

// How often those two waited, for the long-frame log and the run's end:
// host calls that gave the processor up (Blocking), lock_without_processor
// calls that found the lock held and how long they waited for it, and
// Blocking ends that found another thread on the processor and how long
// they waited to have it back. Real time only (nothing waits otherwise).
struct Contention {
    uint64_t released = 0;
    uint64_t lock_waits = 0, lock_wait_ns = 0;
    uint64_t processor_waits = 0, processor_wait_ns = 0;
};
Contention contention_totals();  // since the start
Contention take_contention();    // since the last call (one caller: the long-frame log)

// Sets a KEVENT in guest memory from runtime code (a DirectSound packet's
// completion event, a critical section's hand-over, an I/O's completion),
// waking what waits on it, as KeSetEvent with that priority increment.
void set_event(uint32_t event, int increment);
bool signal_event_handle(uint32_t handle);

// A user-mode APC for the calling guest thread (an I/O completion routine),
// run the next time it waits alertably: as NtQueueApcThread on itself.
void queue_apc_self(uint32_t routine, uint32_t context, uint32_t arg1, uint32_t arg2);

// How often the clock's thread has woken (tests).
uint64_t clock_looks();

// The interrupt clock: 100 ns since the runtime started.
uint64_t interrupt_time();

// The objects behind data exports the scheduler keeps (by ordinal).
void set_data_export(uint32_t ordinal, uint32_t addr);

// KeSetTimer[Ex] and KeCancelTimer: armed timers fire on the clock.
uint32_t set_timer(rt::Context& c, uint32_t timer, int64_t due, uint32_t period_ms, uint32_t dpc);
bool cancel_timer(rt::Context& c, uint32_t timer);

// A wait from runtime code on behalf of the calling guest thread (a
// critical section's event): KeWaitForSingleObject with no timeout.
void wait_object(uint32_t object);

// The kernel object a handle names (an event's KEVENT), or 0: what
// ObReferenceObjectByHandle would give a library that keeps the object.
uint32_t handle_object(uint32_t handle);
uint32_t event_object(uint32_t handle);

// NtClose on a kernel object's handle: true if it was one.
bool close_handle(uint32_t handle);

// For runtime code that keeps a kernel object past the call (DirectSound's
// completion and notification events): the handle's object with a
// reference taken, as ObReferenceObjectByHandle (0, and none taken, for no
// object, or with event_only for one that isn't an event); and the
// reference given back (ObDereferenceObject), the object freed if nothing
// else keeps it.
uint32_t reference_object(uint32_t handle, bool event_only = false);
void dereference_object(uint32_t object);
// Another reference to an object already referenced (ObReferenceObject).
void add_reference(uint32_t object);

// The kernel pool's blocks in use (tests: objects closed are freed).
size_t pool_blocks_in_use();

// Allocating RTL conversions use the same kernel pool as ExAllocatePoolWithTag.
uint32_t allocate_pool(uint32_t bytes);
void free_pool(uint32_t address);

void register_kernel_sched();

}  // namespace qilin::host::sched
