#pragma once

#include <string>
#include <vector>

namespace ControlLine
{
struct Choice
{
    bool enabled = false;
    bool framegen = false;
    float sharpness = 0.5f;
    bool neural = false;
    int neuralReuse = 0;
    float neuralIntensity = 1.0f;
    bool neuralSmall = false;
    float neuralReject = 1.0f;
    float neuralTemporal = 0.67f;
};

std::vector<std::string> Split(const std::string& text);
bool IsEnabled(const std::vector<std::string>& words);
std::string Compose(const std::vector<std::string>& existing, const Choice& choice);
}
