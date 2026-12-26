// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include <algorithm>
#include <cstdint>

// All queue depths are in whole 10 ms audio frames. Only the minimum that
// survives every dip in a window is spare. Short bursts can drain naturally.
class AudioBacklog
{
	struct Window
	{
		uint32_t frames, trigger, keep;
		uint32_t minimum = UINT32_MAX, count = 0;

		uint32_t Observe(uint32_t queued)
		{
			minimum = std::min(minimum, queued);
			if(++count < frames)
				return 0;
			const uint32_t spare = minimum >= trigger ? minimum - keep : 0;
			minimum = UINT32_MAX;
			count = 0;
			return spare;
		}
	};

	Window drift[2] = {{300, 5, 2}, {3000, 3, 1}};
	uint32_t high_min = UINT32_MAX;
	uint64_t high_since = 0, last = 0;

	public:
		uint32_t Observe(uint32_t queued, uint64_t now_ms)
		{
			// Packet count alone mistakes a burst delivered all at once for
			// a sustained delay. Restart after any gap in the observations.
			if(queued < 8 || now_ms - last > 50)
				high_min = UINT32_MAX;
			last = now_ms;
			if(queued >= 8)
			{
				if(high_min == UINT32_MAX)
					high_since = now_ms;
				high_min = std::min(high_min, queued);
				if(now_ms - high_since >= 250)
					return Correct(high_min - 3);
			}
			for(auto &window : drift)
			{
				const uint32_t spare = window.Observe(queued);
				if(spare)
					return Correct(spare);
			}
			return 0;
		}

	private:
		uint32_t Correct(uint32_t spare)
		{
			// A second window must not correct the same backlog again.
			*this = {};
			return spare;
		}
};
