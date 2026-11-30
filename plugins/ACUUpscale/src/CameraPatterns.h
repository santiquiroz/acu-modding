#pragma once

#include <cstddef>
#include <span>
#include <string>
#include <vector>

#include "ProbeFormat.h"

struct CameraSet
{
    Matrix16 viewProjection;
    Matrix16 projection;
    Matrix16 invProjection;
    Matrix16 invViewProjection;
};

struct PatternHit
{
    std::string pattern;
    size_t floatOffset;
    bool transposed;
};

std::vector<PatternHit> FindCameraPatterns(std::span<const float> data, const CameraSet& camera, float tolerance);
