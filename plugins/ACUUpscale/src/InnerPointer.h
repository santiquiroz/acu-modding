#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <span>

std::optional<size_t> FindInnerPointer(std::span<const uintptr_t> fields, const std::function<bool(uintptr_t)>& isReal);
