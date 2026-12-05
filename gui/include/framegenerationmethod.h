// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

// Predict shows each source frame as it arrives and moves it forward along its last motion,
// instead of waiting for the next one.
enum class FrameGenerationMethod { Motion, CameraPan, Blend, Predict };

constexpr bool validFrameGenerationMethod(int value)
{
    return value >= int(FrameGenerationMethod::Motion) && value <= int(FrameGenerationMethod::Predict);
}

constexpr const char* frameGenerationMethodName(FrameGenerationMethod method)
{
    return method == FrameGenerationMethod::Motion ? "Local motion"
        : method == FrameGenerationMethod::CameraPan ? "Camera pan"
        : method == FrameGenerationMethod::Blend ? "Frame blend" : "Low lag";
}
