#pragma once
extern "C" {
#include <libavutil/frame.h>
}

// Remote Play sends a 30 fps game's frames twice in its 60 Hz stream. Small encoder refinements
// still count as a repeat; movement across the picture does not.
bool repeatsFrame(const AVFrame* previous, const AVFrame* current);

// Output frames from one source frame to the next at the target rate, counting the newer source frame.
int outputSteps(double sourceInterval, int fps);
