#pragma once

#include <windows.h>

namespace leonidaradio::runtime {

void run_script(HMODULE module) noexcept;
void shutdown() noexcept;

}  // namespace leonidaradio::runtime
