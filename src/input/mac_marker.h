#pragma once

#include <cstdint>

namespace hd::input {

// macOS: every event the agent injects carries this in kCGEventSourceUserData, so the input monitor skips it (the
// user's own input never has it). Test tools that stand in for the user post without it.
constexpr int64_t kInjectedMarker = 0x48594452;  // "HYDR"

}  // namespace hd::input
