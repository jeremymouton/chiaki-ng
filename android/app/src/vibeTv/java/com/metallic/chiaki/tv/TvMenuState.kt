// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

package com.metallic.chiaki.tv

import com.metallic.chiaki.common.DiscoveredDisplayHost
import com.metallic.chiaki.common.DisplayHost
import com.metallic.chiaki.common.ManualDisplayHost
import com.metallic.chiaki.common.Preferences
import com.metallic.chiaki.common.RegisteredHost
import com.metallic.chiaki.discovery.serverMac
import com.metallic.chiaki.lib.DiscoveryHost
import org.json.JSONArray
import org.json.JSONObject

// Android has one stream setting; the menu keeps one per console and connection.
private val streamProfiles = listOf("LocalPS5", "RemotePS5", "LocalPS4", "RemotePS4")

val DisplayHost.routeId get() = when(this)
{
	is DiscoveredDisplayHost -> "discovered-${discoveredHost.hostId ?: host}"
	is ManualDisplayHost -> "manual-${manualHost.id}"
}

val DisplayHost.label get() = name ?: host

fun hostsJson(hosts: List<DisplayHost>) = JSONArray(hosts.map { host ->
	val discovered = (host as? DiscoveredDisplayHost)?.discoveredHost
	JSONObject()
		.put("id", host.routeId)
		.put("console", (host.registeredHost?.serverMac ?: discovered?.serverMac)?.toString() ?: host.routeId)
		.put("name", host.label)
		.put("ps5", if(discovered != null || host.isRegistered) host.isPS5 else JSONObject.NULL)
		.put("registered", host.isRegistered)
		.put("route", if(discovered != null) "Local network" else "Manual connection")
		.put("removable", host is ManualDisplayHost)
		.put("state", when(discovered?.state)
		{
			DiscoveryHost.State.READY -> "ready"
			DiscoveryHost.State.STANDBY -> "standby"
			else -> ""
		})
})

/** [hdr]: the screen is HDR10. Without it a saved HDR choice streams, and so reads, as H.265. */
fun settingValues(preferences: Preferences, hdr: Boolean): JSONObject
{
	val values = JSONObject()
		.put("swapCrossMoon", preferences.swapCrossMoon)
		.put("rumbleEnabled", preferences.rumbleEnabled)
		.put("motionEnabled", preferences.motionSource != Preferences.MotionSource.OFF)
		.put("adaptiveTriggers", preferences.adaptiveTriggers)
		.put("fsrSharpening", preferences.fsrSharpening)
		.put("fsrSharpness", preferences.fsrSharpness)
		.put("tunneledVideo", preferences.tunneledVideo)
		.put("logVerbose", preferences.logVerbose)
		.put("wifiStreamingMode", preferences.wifiStreamingMode)
	val resolution = Preferences.resolutionAll.indexOf(preferences.resolution) + 1
	val fps = preferences.fps.value.toInt()
	val bitrate = preferences.bitrate ?: 0
	val codec = (if(hdr) preferences.codec else minOf(preferences.codec, Preferences.Codec.CODEC_H265)).ordinal
	for(profile in streamProfiles)
	{
		values.put("resolution$profile", resolution)
		values.put("fps$profile", fps)
		values.put("bitrate$profile", bitrate)
		if(profile.endsWith("PS5"))
			values.put("codec$profile", codec)
	}
	return values
}

fun writeSetting(preferences: Preferences, key: String, value: Any?)
{
	when
	{
		key == "swapCrossMoon" -> preferences.swapCrossMoon = value as? Boolean ?: return
		key == "rumbleEnabled" -> preferences.rumbleEnabled = value as? Boolean ?: return
		// The menu shows one toggle; AUTO picks the controller's own sensors, which a TV has.
		key == "motionEnabled" -> preferences.motionSource =
			if(value as? Boolean ?: return) Preferences.MotionSource.AUTO else Preferences.MotionSource.OFF
		key == "adaptiveTriggers" -> preferences.adaptiveTriggers = value as? Boolean ?: return
		key == "fsrSharpening" -> preferences.fsrSharpening = value as? Boolean ?: return
		key == "fsrSharpness" -> preferences.fsrSharpness = (value as? Number ?: return).toInt()
		key == "tunneledVideo" -> preferences.tunneledVideo = value as? Boolean ?: return
		key == "logVerbose" -> preferences.logVerbose = value as? Boolean ?: return
		key == "wifiStreamingMode" -> preferences.wifiStreamingMode = value as? Boolean ?: return
		key.startsWith("resolution") ->
			preferences.resolution = Preferences.resolutionAll.getOrNull((value as? Int ?: return) - 1) ?: return
		key.startsWith("fps") ->
			preferences.fps = Preferences.fpsAll.firstOrNull { it.value == value.toString() } ?: return
		key.startsWith("bitrate") -> preferences.bitrate = (value as? Int ?: return).takeIf { it > 0 }
		key.startsWith("codec") ->
			preferences.codec = Preferences.codecAll.getOrNull(value as? Int ?: return) ?: return
	}
}

private fun action(id: String, label: String, validate: Boolean = false) =
	JSONObject().put("id", id).put("label", label).put("validate", validate)

private fun option(value: String, label: String) = JSONObject().put("value", value).put("label", label)

private fun form(id: String, title: String, text: String?, fields: List<JSONObject>, actions: List<JSONObject>) =
	JSONObject().put("id", id).put("title", title).put("text", text)
		.put("fields", JSONArray(fields)).put("actions", JSONArray(actions))

fun addConsoleForm(registeredHosts: List<RegisteredHost>): JSONObject
{
	val fields = mutableListOf(JSONObject().put("id", "host").put("label", "Address").put("type", "text")
		.put("required", true).put("placeholder", "192.168.1.10"))
	if(registeredHosts.isNotEmpty())
		fields += JSONObject().put("id", "console").put("label", "Console").put("type", "choice")
			.put("options", JSONArray(registeredHosts.map {
				option(it.id.toString(), it.serverNickname ?: it.serverMac.toString())
			} + option("", "Register later")))
	return form("addConsole", "Add console", "Enter your console's IP address or host name.", fields,
		listOf(action("add", "Add console", validate = true), action("cancel", "Cancel")))
}

/** [entered] refills the form after a failed attempt; [error] says why it failed. */
fun registerForm(host: DisplayHost, entered: JSONObject? = null, error: String? = null): JSONObject
{
	val ps5 = if(host is DiscoveredDisplayHost) host.isPS5 else null
	val steps = when(ps5)
	{
		true -> "On your PS5, open Settings > System > Remote Play > Link Device, then enter the code shown there."
		false -> "On your PS4, open Settings > Remote Play Connection Settings > Add Device, then enter the code shown there."
		null -> "On your console, open the Remote Play settings and choose Link Device (PS5) or Add Device (PS4), then enter the code shown there."
	}
	val fields = mutableListOf<JSONObject>()
	if(ps5 == null)
		fields += JSONObject().put("id", "console").put("label", "Console").put("type", "choice")
			.put("value", entered?.optString("console") ?: "ps5")
			.put("options", JSONArray(listOf(option("ps5", "PS5"), option("ps4", "PS4"))))
	fields += JSONObject().put("id", "account").put("label", "PSN account ID (Base64)").put("type", "text")
		.put("required", true).put("value", entered?.optString("account") ?: "")
	fields += JSONObject().put("id", "pin").put("label", "Link code").put("type", "pin")
		.put("required", true).put("pattern", "[0-9]{8}").put("max", 8)
	return form("register", "Register ${host.label}", listOfNotNull(error, steps).joinToString(" "), fields,
		listOf(action("register", "Register", validate = true), action("cancel", "Cancel")))
}

/** How to register a PS5 found on the network: through a PSN sign-in, or with a link code. */
fun registerChoiceForm(host: DisplayHost, signedIn: Boolean, error: String? = null) =
	form("registerChoice", "Register ${host.label}",
		error ?: "Sign in to PlayStation Network and ${host.label} registers without a link code.", listOf(),
		listOf(action("psn", if(signedIn) "Register through PSN" else "Sign in to PSN"),
			action("code", "Use a link code"), action("cancel", "Cancel")))

fun registeringForm(host: DisplayHost) =
	form("registering", "Registering ${host.label}…", "This takes a few seconds.", listOf(),
		// Not "cancel": the menu would carry that focus over to Cancel when the register form returns.
		listOf(action("back", "Cancel")))

fun removeConsoleForm(host: DisplayHost) =
	form("removeConsole", "Remove ${host.host}?", null, listOf(),
		listOf(action("remove", "Remove"), action("cancel", "Cancel")))
