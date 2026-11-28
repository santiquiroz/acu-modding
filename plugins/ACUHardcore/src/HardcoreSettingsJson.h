#pragma once

#include "HardcoreSettings.h"

#include <filesystem>
#include <optional>

std::optional<HardcoreSettings> LoadSettings(const std::filesystem::path& path);
bool SaveSettings(const std::filesystem::path& path, const HardcoreSettings& settings);