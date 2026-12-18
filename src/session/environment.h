#pragma once

// What the agent should know about this computer (the `environment` sentence or two in hello): the system, the
// desktop, its keyboard conventions, the default browser and everyday apps with the commands that start them.
// One implementation per platform (environment_linux.cpp, environment_mac.mm).

#include <string>

namespace hd {

std::string DescribeComputer();

}  // namespace hd
