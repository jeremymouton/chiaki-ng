// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "audiobacklog.h"
#include <cstdio>

int main()
{
	AudioBacklog backlog;
	// The 2441 Deck trace had 0-40 ms of ordinary jitter and peaks of 180 ms.
	for(unsigned i = 0; i < 6000; ++i)
		if(backlog.Observe(i % 5, i * 10))
			return 1;
	for(unsigned peak : {12, 15, 18})
	{
		// A burst of packets delivered together, then a short spike and a gap.
		for(unsigned i = 0; i < 40; ++i)
			if(backlog.Observe(peak, 60000))
				return 2;
		for(unsigned i = 0; i < 24; ++i)
			if(backlog.Observe(peak, 60000 + i * 10))
				return 3;
		if(backlog.Observe(peak, 60500) || backlog.Observe(2, 60510))
			return 4;

		// A real backlog fluctuates. Leave 30 ms at its shallowest point.
		for(unsigned i = 0; i < 25; ++i)
			if(backlog.Observe(i == 13 ? peak - 2 : peak, 60520 + i * 10))
				return 5;
		const unsigned skip = backlog.Observe(peak, 60770);
		if(skip != peak - 5)
			return 6;
		std::printf("Peak %u ms, correction %u ms after 250 ms\n", peak * 10, skip * 10);
		for(unsigned i = 0; i < 300; ++i)
			if(backlog.Observe(2, 60780 + i * 10))
				return 7;
		backlog = {};
	}

	// Slower clock drift still uses the original three and thirty second windows.
	for(unsigned i = 1; i <= 300; ++i)
		if(backlog.Observe(5, i * 10) != (i == 300 ? 3u : 0u))
			return 8;
	for(unsigned i = 1; i <= 3000; ++i)
		if(backlog.Observe(3, i * 10) != (i == 3000 ? 2u : 0u))
			return 9;
	return 0;
}
