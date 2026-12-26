#pragma once
extern "C" {
#include <libavutil/frame.h>
}

// A Vulkan frame carries these 8-bit luma samples in opaque_ref. A private
// tag distinguishes them from the renderer and comparison references.
namespace cadence {
inline constexpr int columns = 96, rows = 54;
inline char samplesTag;
}

// A decoder may switch bit depth without changing the outer hardware format.
bool samePictureLayout(const AVFrame* previous, const AVFrame* current);

// Remote Play sends a 30 fps game's frames twice in its 60 Hz stream. Small encoder refinements
// still count as a repeat; movement across the picture does not.
bool repeatsFrame(const AVFrame* previous, const AVFrame* current);

// Output frames from one source frame to the next at the target rate, counting the newer source frame.
int outputSteps(double sourceInterval, int fps);

// Seconds each generated frame of a pair may take, in order, for all of them to be on time. Frame k of
// steps is shown (1 - k / steps) of the interval before the newer source frame, which is shown one
// look-ahead after it arrives; the whole pair must also finish before the next one arrives.
double frameBudget(double sourceInterval, int steps, double lookahead);
