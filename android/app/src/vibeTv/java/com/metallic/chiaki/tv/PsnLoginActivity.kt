// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

package com.metallic.chiaki.tv

import android.annotation.SuppressLint
import android.content.Intent
import android.os.Bundle
import android.webkit.CookieManager
import android.webkit.WebResourceRequest
import android.webkit.WebView
import android.webkit.WebViewClient
import androidx.activity.ComponentActivity
import com.metallic.chiaki.common.PsnAccount

/** Sony's PSN sign-in page; returns the authorization code from its redirect. */
class PsnLoginActivity: ComponentActivity()
{
	companion object
	{
		const val EXTRA_CODE = "code"
	}

	private lateinit var web: WebView

	@SuppressLint("SetJavaScriptEnabled")
	override fun onCreate(savedInstanceState: Bundle?)
	{
		super.onCreate(savedInstanceState)
		// Each sign-in starts clean, so a half-finished earlier attempt can't pick the account.
		CookieManager.getInstance().removeAllCookies(null)
		web = WebView(this)
		web.settings.javaScriptEnabled = true
		web.settings.domStorageEnabled = true
		web.webViewClient = object: WebViewClient()
		{
			override fun shouldOverrideUrlLoading(view: WebView, request: WebResourceRequest): Boolean
			{
				if(!request.url.toString().startsWith(PsnAccount.REDIRECT_URL))
					return false
				val code = request.url.getQueryParameter("code")
				setResult(if(code != null) RESULT_OK else RESULT_CANCELED, Intent().putExtra(EXTRA_CODE, code))
				finish()
				return true
			}
		}
		setContentView(web)
		web.loadUrl(PsnAccount.loginUrl())
		web.requestFocus()
	}

	override fun onDestroy()
	{
		super.onDestroy()
		web.destroy()
	}
}
