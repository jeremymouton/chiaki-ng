// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

enum class FrameGenerationMethod { Motion, CameraPan, Blend };

constexpr bool validFrameGenerationMethod(int value)
{
    return value >= int(FrameGenerationMethod::Motion) && value <= int(FrameGenerationMethod::Blend);
}

constexpr const char* frameGenerationMethodName(FrameGenerationMethod method)
{
    return method == FrameGenerationMethod::Motion ? "Local motion"
        : method == FrameGenerationMethod::CameraPan ? "Camera pan" : "Frame blend";
}
