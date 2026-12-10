// XInput (the XPP library: the Xbox's controller ports), replaced natively
// over platform::Input (SDL3's gamepads, and the keyboard on port 1).
//
// From GBTGhoulies--QilinRecomp's, with the functions found by name in this
// game's XDK build (xdk_symbols.inc) and one difference: the engine here
// also asks about memory units, microphones and headphones (its start-up
// reports how many of each are connected). The runtime has none of those
// plugged in, so for a device type that isn't the gamepad's it answers what
// the console does with nothing in the slots: no devices, no changes.
// Opening one stops the runtime.
//
// The engine's input code (bInput, called from 0x115E12 at start-up) calls
// XInitDevices, then XGetDevices and XGetDeviceChanges per type, opens and
// closes ports as they change, reads every open port with XInputGetState,
// and sends rumble with XInputSetState.
#include <algorithm>
#include <array>
#include <string>
#include <unordered_map>

#include "host.hpp"
#include "input.hpp"
#include "strf.hpp"

namespace qilin::host {
namespace {

uint32_t g_gamepad = 0;         // XDEVICE_TYPE_GAMEPAD: the library's descriptor (g_DeviceType_Gamepad)
uint32_t g_set_last_error = 0;  // XAPI's SetLastError, lifted
constexpr uint32_t kHandleBase = 0x58490000;  // the first handle; the game only passes them back
constexpr uint32_t kErrorSuccess = 0, kErrorInvalidDrive = 15, kErrorSharingViolation = 32, kErrorIoPending = 997,
                   kErrorDeviceNotConnected = 1167;

platform::Input* g_input = nullptr;

// Each XInputOpen gets a handle of its own, for the connection it opened
// (The Simpsons: Road Rage's design): a controller pulled out and another
// put in the port is a new connection, so the old handle reads
// ERROR_DEVICE_NOT_CONNECTED and stays closeable while the game opens the
// new one, in either order.
struct OpenController {
    uint32_t port;
    uint64_t connection;
    uint32_t packet = 0;  // XINPUT_STATE.dwPacketNumber: steps when the state changes
    platform::PadState last;
};
// What is in a port: the device's identity (platform::Input::connection_id,
// or the scripted presses'), a generation that steps whenever it changes,
// and the generation the game was last told about.
struct Connection {
    uint64_t source = 0;
    uint64_t generation = 0;
    uint64_t reported = 0;
};
std::array<Connection, platform::Input::kPorts> g_connections;
std::unordered_map<uint32_t, OpenController> g_open;
std::array<uint32_t, platform::Input::kPorts> g_last_handle{};
uint32_t g_next_handle = kHandleBase;

rt::Mem mem(const rt::Context& c) { return rt::Mem{c.mem, c.mem_size}; }
void st(const rt::Context& c, uint32_t a, uint32_t v) { rt::st32(mem(c), a, v, 0); }

[[noreturn]] void unmodelled(const char* fn, const std::string& what) {
    static std::string why;
    why = strf("%s: %s isn't modelled yet", fn, what.c_str());
    rt::trap(0, why.c_str());
}

void gamepads_only(const char* fn, uint32_t type) {
    if (type != g_gamepad) unmodelled(fn, strf("device type %08X (only gamepads, %08X, are)", type, g_gamepad));
}

// The connection in a port now (its generation), or 0 with none.
uint64_t connection_id(uint32_t port) {
    uint64_t source = 0;
    if (scripted_ports() & (1u << port)) source = uint64_t(2) << 32;
    else if (g_input) source = g_input->connection_id(port);
    Connection& slot = g_connections[port];
    if (source != slot.source) {
        slot.source = source;
        ++slot.generation;
    }
    return source ? slot.generation : 0;
}

OpenController& controller_handle(rt::Context& c, const char* fn) {
    const uint32_t handle = arg(c, 0);
    const auto it = g_open.find(handle);
    if (it == g_open.end()) unmodelled(fn, strf("handle %08X, which isn't open", handle));
    return it->second;
}

// VOID XInitDevices(DWORD dwPreallocTypeCount, PXDEVICE_PREALLOC_TYPE PreallocTypes):
// starts the USB stack and reserves handles for the device types listed.
void x_init_devices(rt::Context& c) {
    // (Handles reserved for memory units and voice devices cost nothing here.)
    ret(c, c.eax, 8);
}

// DWORD XGetDevices(PXPP_DEVICE_TYPE DeviceType): a bitmap of the ports with
// a device of that type. What it reports is where XGetDeviceChanges counts
// from. A port whose device changed since it was last reported reads empty
// once first, so a caller that only polls this sees the removal, closes the
// old handle, and opens the new device on a later poll.
void x_get_devices(rt::Context& c) {
    if (arg(c, 0) != g_gamepad) return ret(c, 0, 4);  // a memory unit or a voice device: none plugged in
    uint32_t present = 0;
    for (uint32_t port = 0; port < g_connections.size(); ++port) {
        const uint64_t now = connection_id(port);
        uint64_t& reported = g_connections[port].reported;
        reported = reported && now != reported ? 0 : now;
        if (reported) present |= 1u << port;
    }
    ret(c, present, 4);
}

// BOOL XGetDeviceChanges(PXPP_DEVICE_TYPE DeviceType, PDWORD pdwInsertions,
//     PDWORD pdwRemovals): what was plugged in or removed since the last
// call; both, for a port another device took in between.
void x_get_device_changes(rt::Context& c) {
    if (arg(c, 0) != g_gamepad) {  // none came, none went
        st(c, arg(c, 1), 0);
        st(c, arg(c, 2), 0);
        return ret(c, 0, 12);
    }
    uint32_t insertions = 0, removals = 0;
    for (uint32_t port = 0; port < g_connections.size(); ++port) {
        const uint64_t now = connection_id(port);
        uint64_t& reported = g_connections[port].reported;
        if (now == reported) continue;
        if (now) insertions |= 1u << port;
        if (reported) removals |= 1u << port;
        reported = now;
    }
    st(c, arg(c, 1), insertions);
    st(c, arg(c, 2), removals);
    ret(c, (insertions | removals) ? 1 : 0, 12);
}

// HANDLE XInputOpen(PXPP_DEVICE_TYPE DeviceType, DWORD dwPort, DWORD dwSlot,
//     PXINPUT_POLLING_PARAMETERS pPollingParameters): a handle to the
// controller in a port (dwSlot is for devices plugged into a controller,
// XDEVICE_NO_SLOT here), or NULL with ERROR_DEVICE_NOT_CONNECTED; the same
// connection opened again is NULL with ERROR_SHARING_VIOLATION.
void x_input_open(rt::Context& c) {
    gamepads_only("XInputOpen", arg(c, 0));
    const uint32_t port = arg(c, 1), slot = arg(c, 2), polling = arg(c, 3);
    if (slot != 0) unmodelled("XInputOpen", strf("slot %u", slot));
    if (polling) unmodelled("XInputOpen", "polling parameters (the game's own polling rate)");
    const uint64_t connection = port < g_connections.size() ? connection_id(port) : 0;
    if (!connection) {
        call_guest(c, g_set_last_error, {kErrorDeviceNotConnected});
        return ret(c, 0, 16);
    }
    const auto previous = g_open.find(g_last_handle[port]);
    if (previous != g_open.end() && previous->second.connection == connection) {
        call_guest(c, g_set_last_error, {kErrorSharingViolation});
        return ret(c, 0, 16);
    }
    const uint32_t handle = g_next_handle++;
    g_open.emplace(handle, OpenController{port, connection, 0, {}});
    g_last_handle[port] = handle;
    ret(c, handle, 16);
}

// VOID XInputClose(HANDLE hDevice). Rumble stops with it, as the device's
// state is cleared on the console (if the device is still the one opened).
void x_input_close(rt::Context& c) {
    const OpenController& pad = controller_handle(c, "XInputClose");
    if (g_input && pad.connection == connection_id(pad.port)) g_input->rumble(pad.port, 0, 0);
    g_open.erase(arg(c, 0));
    ret(c, c.eax, 4);
}

// DWORD XInputGetState(HANDLE hDevice, PXINPUT_STATE pState): the
// controller's state as XINPUT_STATE { dwPacketNumber; XINPUT_GAMEPAD
// { wButtons; bAnalogButtons[8]; sThumbLX, sThumbLY, sThumbRX, sThumbRY } },
// or ERROR_DEVICE_NOT_CONNECTED once it's been removed.
void x_input_get_state(rt::Context& c) {
    OpenController& p = controller_handle(c, "XInputGetState");
    if (p.connection != connection_id(p.port)) return ret(c, kErrorDeviceNotConnected, 8);
    const platform::PadState s = with_script(p.port, g_input ? g_input->state(p.port) : platform::PadState{});
    if (!s.connected) return ret(c, kErrorDeviceNotConnected, 8);
    if (s != p.last) {
        ++p.packet;
        p.last = s;
    }
    const rt::Mem m = mem(c);
    const uint32_t out = arg(c, 1);
    rt::st32(m, out, p.packet, 0);
    rt::st16(m, out + 4, s.buttons, 0);
    for (uint32_t i = 0; i < 8; ++i) rt::st8(m, out + 6 + i, s.analog[i], 0);
    for (uint32_t i = 0; i < 4; ++i) rt::st16(m, out + 14 + 2 * i, uint16_t(s.thumbs[i]), 0);
    ret(c, kErrorSuccess, 8);
}

// DWORD XInputSetState(HANDLE hDevice, PXINPUT_FEEDBACK pFeedback): rumble,
// sent to the controller asynchronously. XINPUT_FEEDBACK is a header {
// dwStatus, hEvent, Reserved[58] } and XINPUT_RUMBLE { wLeftMotorSpeed,
// wRightMotorSpeed } at +0x42. The original returns ERROR_IO_PENDING and
// later sets dwStatus and signals hEvent; here the rumble is sent at once,
// so the request is complete as it returns. A handle whose device has gone
// gets ERROR_DEVICE_NOT_CONNECTED in dwStatus too.
void x_input_set_state(rt::Context& c) {
    const OpenController& pad = controller_handle(c, "XInputSetState");
    const uint32_t fb = arg(c, 1);
    if (rt::ld32(mem(c), fb + 4, 0)) unmodelled("XInputSetState", "a completion event (hEvent)");
    if (pad.connection != connection_id(pad.port)) {
        st(c, fb, kErrorDeviceNotConnected);
        return ret(c, kErrorDeviceNotConnected, 8);
    }
    if (g_input) g_input->rumble(pad.port, rt::ld16(mem(c), fb + 0x42, 0), rt::ld16(mem(c), fb + 0x44, 0));
    st(c, fb, kErrorSuccess);
    ret(c, kErrorIoPending, 8);
}

// DWORD XMountMUA(DWORD dwPort, DWORD dwSlot, PCHAR pchDrive) and
// DWORD XUnmountMU(DWORD dwPort, DWORD dwSlot): a memory unit. None is ever
// plugged in (XGetDevices), and the engine mounts only what it was told of
// (0x1294DF), so these answer as the console does for an empty slot: no
// drive letter, and nothing mounted to unmount.
void x_mount_mu(rt::Context& c) {
    if (const uint32_t drive = arg(c, 2)) rt::st8(mem(c), drive, 0, 0);
    ret(c, kErrorDeviceNotConnected, 12);
}
void x_unmount_mu(rt::Context& c) { ret(c, kErrorInvalidDrive, 8); }

}  // namespace

void register_xinput(platform::Input* input) {
    g_input = input;
    auto symbol = [](const char* name) {
        const XdkSymbol* s = xdk_symbol(name);
        if (!s) {
            static std::string why;
            why = strf("the controller library's %s isn't in xdk_symbols.inc", name);
            rt::trap(0, why.c_str());
        }
        return s->address;
    };
    g_gamepad = symbol("g_DeviceType_Gamepad");
    g_set_last_error = symbol("SetLastError");
    register_hle(0x20421F, "XInitDevices", x_init_devices);  // the library's jump to it, which the engine calls
    register_hle(symbol("XInitDevices"), "XInitDevices", x_init_devices);
    register_hle(symbol("XGetDevices"), "XGetDevices", x_get_devices);
    register_hle(symbol("XGetDeviceChanges"), "XGetDeviceChanges", x_get_device_changes);
    register_hle(symbol("XInputOpen"), "XInputOpen", x_input_open);
    register_hle(symbol("XInputClose"), "XInputClose", x_input_close);
    register_hle(symbol("XInputGetState"), "XInputGetState", x_input_get_state);
    register_hle(symbol("XInputSetState"), "XInputSetState", x_input_set_state);
    register_hle(symbol("XMountMUA"), "XMountMUA", x_mount_mu);
    register_hle(symbol("XUnmountMU"), "XUnmountMU", x_unmount_mu);
}

}  // namespace qilin::host
