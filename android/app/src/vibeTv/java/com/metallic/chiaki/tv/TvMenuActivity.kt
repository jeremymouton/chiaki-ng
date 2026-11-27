// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

package com.metallic.chiaki.tv

import android.annotation.SuppressLint
import android.content.Intent
import android.graphics.Color
import android.os.Bundle
import android.util.Base64
import android.view.KeyEvent
import android.view.inputmethod.InputMethodManager
import android.webkit.JavascriptInterface
import android.webkit.WebView
import androidx.activity.ComponentActivity
import androidx.lifecycle.ViewModelProvider
import androidx.lifecycle.asFlow
import androidx.lifecycle.lifecycleScope
import com.metallic.chiaki.common.DiscoveredDisplayHost
import com.metallic.chiaki.common.DisplayHost
import com.metallic.chiaki.common.ManualDisplayHost
import com.metallic.chiaki.common.ManualHost
import com.metallic.chiaki.common.Preferences
import com.metallic.chiaki.common.ext.viewModelFactory
import com.metallic.chiaki.common.getDatabase
import com.metallic.chiaki.lib.ConnectInfo
import com.metallic.chiaki.lib.DiscoveryHost
import com.metallic.chiaki.lib.RegistInfo
import com.metallic.chiaki.lib.Target
import com.metallic.chiaki.main.MainViewModel
import com.metallic.chiaki.regist.RegistExecuteViewModel
import com.metallic.chiaki.stream.StreamActivity
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.flow.mapNotNull
import kotlinx.coroutines.launch
import kotlinx.coroutines.withTimeoutOrNull
import org.json.JSONArray
import org.json.JSONObject

/** Hosts the desktop TV menu page (gui/src/tv) and connects it to the Android client. */
class TvMenuActivity: ComponentActivity()
{
	companion object
	{
		// CSS pixels across the screen: the size the menu has in a 720p desktop window.
		private const val PAGE_WIDTH = 1280
		private const val WAKE_TIMEOUT_MS = 60_000L
	}

	private lateinit var web: WebView
	private lateinit var viewModel: MainViewModel
	private lateinit var preferences: Preferences

	private var ready = false
	private var hosts = listOf<DisplayHost>()
	private var form: JSONObject? = null
	private var formHost: DisplayHost? = null
	private var registration: RegistExecuteViewModel? = null
	private var registrations = 0
	private var waking: Job? = null

	@SuppressLint("SetJavaScriptEnabled")
	override fun onCreate(savedInstanceState: Bundle?)
	{
		super.onCreate(savedInstanceState)
		preferences = Preferences(this)
		viewModel = ViewModelProvider(this, viewModelFactory { MainViewModel(getDatabase(this), preferences) })
			.get(MainViewModel::class.java)

		web = WebView(this)
		web.setBackgroundColor(Color.rgb(0x12, 0x13, 0x15))
		web.settings.javaScriptEnabled = true
		web.settings.allowFileAccess = false
		web.settings.allowContentAccess = false
		web.settings.blockNetworkLoads = true
		web.setInitialScale(100 * resources.displayMetrics.widthPixels / PAGE_WIDTH)
		web.addJavascriptInterface(Bridge(), "ChiakiAndroid")
		setContentView(web)
		web.loadDataWithBaseURL(null, page(), "text/html", "utf-8", null)
		web.requestFocus()

		viewModel.displayHosts.observe(this) {
			hosts = it
			push()
		}
		viewModel.discoveryActive.observe(this) { push() }
	}

	override fun onStart()
	{
		super.onStart()
		viewModel.discoveryManager.resume()
	}

	override fun onStop()
	{
		super.onStop()
		viewModel.discoveryManager.pause()
		waking?.cancel()
		registration?.stop()
	}

	override fun onDestroy()
	{
		super.onDestroy()
		web.destroy()
	}

	/** Assembles the page the way gui/src/tv/tvmenu.cpp does. */
	private fun page(): String
	{
		fun bytes(name: String) = assets.open(name).use { it.readBytes() }
		fun text(name: String) = bytes(name).toString(Charsets.UTF_8)
		fun data(type: String, name: String) =
			"data:$type;base64," + Base64.encodeToString(bytes(name), Base64.NO_WRAP)

		val catalog = JSONObject(text("tv/settings.json"))
		val android = JSONObject(text("tv-android.json"))
		for(key in android.keys())
			catalog.put(key, android.get(key))
		return text("tv/index.html")
			.replace("/* EMBED_STYLE */", text("tv/build.css"))
			.replace("/* EMBED_SCRIPT */", text("tv/menu.js"))
			.replace("/* EMBED_CATALOG */", catalog.toString())
			.replace("asset:film", data("image/webp", "tv/assets/film.webp"))
			.replace("asset:figtree", data("font/ttf", "tv/assets/figtree.ttf"))
			.replace("<kbd>Enter</kbd>", "<kbd>OK</kbd>")
			.replace("<kbd>Esc</kbd>", "<kbd>Back</kbd>")
	}

	private inner class Bridge
	{
		@JavascriptInterface
		fun post(message: String)
		{
			runOnUiThread { receive(JSONObject(message)) }
		}
	}

	private fun push()
	{
		if(!ready)
			return
		val form = form
		val state = JSONObject()
			.put("screen", if(form != null) "form" else "home")
			.put("form", form ?: JSONObject())
			.put("hosts", hostsJson(hosts))
			.put("values", settingValues(preferences))
			.put("devices", JSONObject())
			.put("discovery", viewModel.discoveryManager.active)
			.put("nativePages", JSONArray(listOf("add")))
			.put("descriptions", JSONObject()
				.put("Input", "Set up your controller.")
				.put("General", "Logs for troubleshooting."))
			.put("oneStreamProfile", true)
		web.evaluateJavascript("window.tvUpdate($state)", null)
	}

	private fun notice(text: String)
	{
		web.evaluateJavascript("window.tvNotice(${JSONObject.quote(text)})", null)
	}

	private fun showForm(next: JSONObject?, host: DisplayHost? = null)
	{
		form = next
		formHost = host
		push()
	}

	private fun receive(message: JSONObject)
	{
		val action = message.optString("action")
		if(action == "ready")
		{
			ready = true
			push()
			return
		}
		if(form != null)
		{
			if(action == "form" && message.optString("id") == form?.optString("id"))
				submitForm(message.optString("button"), message.optJSONObject("fields") ?: JSONObject())
			return
		}
		val host = hosts.firstOrNull { it.routeId == message.optString("id") }
		when(action)
		{
			"setting" ->
			{
				writeSetting(preferences, message.optString("key"), message.opt("value"))
				push()
			}
			"discovery" ->
			{
				viewModel.discoveryManager.active = !viewModel.discoveryManager.active
				push()
			}
			"quit" -> finish()
			"connect" -> host?.let(::connect)
			"wake" -> host?.let {
				wake(it)
				notice("Wake signal sent to ${it.label}")
			}
			"remove" -> if(host is ManualDisplayHost) showForm(removeConsoleForm(host), host)
			"native" -> if(message.optString("page") == "add")
				lifecycleScope.launch {
					showForm(addConsoleForm(viewModel.database.registeredHostDao().getAll().first()))
				}
		}
	}

	private fun submitForm(button: String, fields: JSONObject)
	{
		val host = formHost
		when(form?.optString("id") + "/" + button)
		{
			"addConsole/add" -> lifecycleScope.launch(Dispatchers.IO) {
				viewModel.database.manualHostDao().insert(ManualHost(
					host = fields.optString("host").trim(),
					registeredHost = fields.optString("console").toLongOrNull()))
			}
			"removeConsole/remove" -> (host as? ManualDisplayHost)?.let { viewModel.deleteManualHost(it.manualHost) }
			"register/register" ->
			{
				host?.let { register(it, fields) }
				return
			}
			"registering/back" ->
			{
				// The registration reports that it stopped, which closes the form.
				registration?.stop()
				return
			}
		}
		showForm(null)
	}

	private fun connect(host: DisplayHost)
	{
		val registeredHost = host.registeredHost
		if(registeredHost == null)
		{
			showForm(registerForm(host), host)
			return
		}
		if(host is DiscoveredDisplayHost && host.discoveredHost.state == DiscoveryHost.State.STANDBY)
		{
			wakeAndConnect(host)
			return
		}
		val connectInfo = ConnectInfo(host.isPS5, host.host, registeredHost.rpRegistKey, registeredHost.rpKey, preferences.videoProfile)
		startActivity(Intent(this, StreamActivity::class.java).putExtra(StreamActivity.EXTRA_CONNECT_INFO, connectInfo))
	}

	private fun wake(host: DisplayHost)
	{
		val registeredHost = host.registeredHost ?: return
		viewModel.discoveryManager.sendWakeup(host.host, registeredHost.rpRegistKey, registeredHost.target.isPS5)
	}

	private fun wakeAndConnect(host: DisplayHost)
	{
		wake(host)
		notice("Waking ${host.label}…")
		waking?.cancel()
		waking = lifecycleScope.launch {
			val awake = withTimeoutOrNull(WAKE_TIMEOUT_MS) {
				viewModel.displayHosts.asFlow().mapNotNull { all ->
					all.firstOrNull {
						it.routeId == host.routeId && it is DiscoveredDisplayHost &&
							it.discoveredHost.state == DiscoveryHost.State.READY
					}
				}.first()
			}
			if(awake != null)
				connect(awake)
			else
				notice("${host.label} did not wake up")
		}
	}

	private fun register(host: DisplayHost, fields: JSONObject)
	{
		val account = try { Base64.decode(fields.optString("account").trim(), Base64.DEFAULT) }
			catch(e: IllegalArgumentException) { null }
		val pin = fields.optString("pin").toIntOrNull()
		if(account?.size != RegistInfo.ACCOUNT_ID_SIZE || pin == null)
		{
			showForm(registerForm(host, fields, "That PSN account ID is not valid."), host)
			return
		}
		val ps5 = if(host is DiscoveredDisplayHost) host.isPS5 else fields.optString("console") != "ps4"
		val info = RegistInfo(if(ps5) Target.PS5_1 else Target.PS4_10, host.host, false, null, account, pin)

		// A RegistExecuteViewModel runs once, so each attempt gets its own.
		val attempt = ViewModelProvider(this, viewModelFactory { RegistExecuteViewModel(getDatabase(this)) })
			.get("regist-${++registrations}", RegistExecuteViewModel::class.java)
		registration = attempt
		showForm(registeringForm(host), host)
		attempt.state.observe(this) {
			when(it)
			{
				RegistExecuteViewModel.State.SUCCESSFUL ->
				{
					showForm(null)
					notice("${host.label} registered")
				}
				// Registering a console again replaces its old keys.
				RegistExecuteViewModel.State.SUCCESSFUL_DUPLICATE -> attempt.saveHost()
				RegistExecuteViewModel.State.FAILED -> showForm(registerForm(host, fields,
					"Registration failed. Check the account ID and link code, then try again."), host)
				RegistExecuteViewModel.State.STOPPED -> showForm(null)
				else -> {}
			}
		}
		attempt.start(info, (host as? ManualDisplayHost)?.manualHost?.id)
	}

	override fun dispatchKeyEvent(event: KeyEvent): Boolean
	{
		val key = when(event.keyCode)
		{
			KeyEvent.KEYCODE_DPAD_LEFT -> "ArrowLeft"
			KeyEvent.KEYCODE_DPAD_RIGHT -> "ArrowRight"
			KeyEvent.KEYCODE_DPAD_UP -> "ArrowUp"
			KeyEvent.KEYCODE_DPAD_DOWN -> "ArrowDown"
			KeyEvent.KEYCODE_DPAD_CENTER, KeyEvent.KEYCODE_BUTTON_A -> "Enter"
			KeyEvent.KEYCODE_BACK, KeyEvent.KEYCODE_BUTTON_B -> "Escape"
			else -> null
		}
		if(key == null || !ready)
			return super.dispatchKeyEvent(event)
		if(event.action == KeyEvent.ACTION_DOWN && (event.repeatCount == 0 || key.startsWith("Arrow")))
			web.evaluateJavascript("window.tvNavigate('$key'); document.activeElement.tagName") { focused ->
				// The page cannot open the on-screen keyboard itself.
				if(key == "Enter" && focused == "\"INPUT\"")
					getSystemService(InputMethodManager::class.java).showSoftInput(web, 0)
			}
		return true
	}
}
