// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

package com.metallic.chiaki.common.ext

import android.app.Activity
import android.os.Build
import android.view.Display

val Activity.screen: Display? get() =
	if(Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) display
	else @Suppress("DEPRECATION") windowManager.defaultDisplay

// A TV that is off, or with HDR turned off in Android's display settings, reports no HDR types.
val Activity.screenIsHdr10: Boolean get()
{
	@Suppress("DEPRECATION")
	val types = screen?.hdrCapabilities?.supportedHdrTypes ?: return false
	return Display.HdrCapabilities.HDR_TYPE_HDR10 in types
}
