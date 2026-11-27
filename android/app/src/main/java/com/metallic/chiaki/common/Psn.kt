// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

package com.metallic.chiaki.common

import android.content.Context
import android.net.Uri
import android.util.Base64
import com.metallic.chiaki.lib.setPsnCaFile
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import org.json.JSONObject
import java.io.File
import java.io.IOException
import java.net.HttpURLConnection
import java.net.URL
import java.net.URLEncoder
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.security.KeyStore
import java.security.SecureRandom

/** Sony rejected the stored sign-in; the user has to sign in to PSN again. */
class PsnSignInRequired: Exception("PSN sign-in required")

/** PSN sign-in with the client ID and flow the desktop app uses (gui/include/psnaccountid.h). */
class PsnAccount(private val context: Context)
{
	companion object
	{
		private const val CLIENT_ID = "ba495a24-818c-472b-b12d-ff231c1b5745"
		private const val CLIENT_SECRET = "mvaiZkRsAsI1IBkY"
		private const val SCOPE = "psn:clientapp referenceDataService:countryConfig.read pushNotification:webSocket.desktop.connect sessionManager:remotePlaySession.system.update"
		private const val TOKEN_URL = "https://auth.api.sonyentertainmentnetwork.com/2.0/oauth/token"
		const val REDIRECT_URL = "https://remoteplay.dl.playstation.net/remoteplay/redirect"

		private const val ACCESS_TOKEN = "access_token"
		private const val REFRESH_TOKEN = "refresh_token"
		private const val EXPIRY = "expiry"
		private const val ACCOUNT_ID = "account_id"
		private const val REFRESH_MARGIN_MS = 60_000L

		@Volatile private var certificatesInstalled = false

		/** A new client device ID in the format of chiaki_holepunch_generate_client_device_uid. */
		private fun clientDeviceId() =
			"0000000700410080" + ByteArray(16).also { SecureRandom().nextBytes(it) }.joinToString("") { "%02x".format(it) }

		fun loginUrl(): String = Uri.parse("https://auth.api.sonyentertainmentnetwork.com/2.0/oauth/authorize").buildUpon()
			.appendQueryParameter("service_entity", "urn:service-entity:psn")
			.appendQueryParameter("response_type", "code")
			.appendQueryParameter("client_id", CLIENT_ID)
			.appendQueryParameter("redirect_uri", REDIRECT_URL)
			.appendQueryParameter("scope", SCOPE)
			.appendQueryParameter("request_locale", "en_US")
			.appendQueryParameter("ui", "pr")
			.appendQueryParameter("service_logo", "ps")
			.appendQueryParameter("layout_type", "popup")
			.appendQueryParameter("smcid", "remoteplay")
			.appendQueryParameter("prompt", "always")
			.appendQueryParameter("PlatformPrivacyWs1", "minimal")
			.appendQueryParameter("duid", clientDeviceId())
			.build().toString()
	}

	private val preferences = context.getSharedPreferences("psn", Context.MODE_PRIVATE)

	val signedIn get() = preferences.contains(REFRESH_TOKEN)

	val accountId: ByteArray? get() = preferences.getString(ACCOUNT_ID, null)?.let { Base64.decode(it, Base64.DEFAULT) }

	private fun signOut() = preferences.edit().clear().apply()

	/** Turns the code from the sign-in page's redirect into a stored sign-in. */
	suspend fun signIn(code: String) = withContext(Dispatchers.IO) {
		val tokens = requestToken("grant_type" to "authorization_code", "code" to code)
		val userId = request(URL("$TOKEN_URL/${tokens.getString(ACCESS_TOKEN)}"), null).getString("user_id")
		val accountId = ByteBuffer.allocate(8).order(ByteOrder.LITTLE_ENDIAN).putLong(java.lang.Long.parseUnsignedLong(userId)).array()
		storeTokens(tokens).putString(ACCOUNT_ID, Base64.encodeToString(accountId, Base64.NO_WRAP)).apply()
	}

	/** A current access token, refreshed when it is about to expire. Also prepares the native PSN code's TLS trust. */
	suspend fun accessToken(): String = withContext(Dispatchers.IO) {
		installCertificates()
		val refreshToken = preferences.getString(REFRESH_TOKEN, null) ?: throw PsnSignInRequired()
		if(System.currentTimeMillis() + REFRESH_MARGIN_MS >= preferences.getLong(EXPIRY, 0))
			storeTokens(requestToken("grant_type" to "refresh_token", "refresh_token" to refreshToken)).apply()
		preferences.getString(ACCESS_TOKEN, null) ?: throw PsnSignInRequired()
	}

	private fun storeTokens(response: JSONObject) = preferences.edit()
		.putString(ACCESS_TOKEN, response.getString(ACCESS_TOKEN))
		.putString(REFRESH_TOKEN, response.optString(REFRESH_TOKEN).ifEmpty { preferences.getString(REFRESH_TOKEN, null) })
		.putLong(EXPIRY, System.currentTimeMillis() + response.getLong("expires_in") * 1000)

	private fun requestToken(vararg fields: Pair<String, String>): JSONObject
	{
		val body = (fields.toList() + listOf("scope" to SCOPE, "redirect_uri" to REDIRECT_URL))
			.joinToString("&") { (key, value) -> "$key=${URLEncoder.encode(value, "UTF-8")}" }
		try
		{
			return request(URL(TOKEN_URL), body)
		}
		catch(e: PsnSignInRequired)
		{
			signOut()
			throw e
		}
	}

	private fun request(url: URL, formBody: String?): JSONObject
	{
		val connection = url.openConnection() as HttpURLConnection
		try
		{
			val credentials = Base64.encodeToString("$CLIENT_ID:$CLIENT_SECRET".toByteArray(), Base64.NO_WRAP)
			connection.setRequestProperty("Authorization", "Basic $credentials")
			if(formBody != null)
			{
				connection.requestMethod = "POST"
				connection.doOutput = true
				connection.setRequestProperty("Content-Type", "application/x-www-form-urlencoded")
				connection.outputStream.use { it.write(formBody.toByteArray()) }
			}
			when(connection.responseCode)
			{
				HttpURLConnection.HTTP_OK -> return JSONObject(connection.inputStream.bufferedReader().use { it.readText() })
				HttpURLConnection.HTTP_BAD_REQUEST, HttpURLConnection.HTTP_UNAUTHORIZED -> throw PsnSignInRequired()
				else -> throw IOException("PSN answered ${connection.responseCode}")
			}
		}
		finally
		{
			connection.disconnect()
		}
	}

	/** The bundled curl has no CA store on Android, and OpenSSL ignores SSL_CERT_FILE in app processes
	 * (they run with AT_SECURE), so the native PSN requests get Android's trusted roots from this file. */
	private fun installCertificates()
	{
		if(certificatesInstalled)
			return
		val file = File(context.noBackupFilesDir, "ca-certificates.pem")
		val store = KeyStore.getInstance("AndroidCAStore").apply { load(null) }
		file.bufferedWriter().use { out ->
			// Only the system roots, as Android's own HTTPS trusts by default; user-added CAs are left out.
			for(alias in store.aliases().asSequence().filter { it.startsWith("system:") })
			{
				out.write("-----BEGIN CERTIFICATE-----\n")
				out.write(Base64.encodeToString(store.getCertificate(alias).encoded, Base64.DEFAULT))
				out.write("-----END CERTIFICATE-----\n")
			}
		}
		setPsnCaFile(file.path)
		certificatesInstalled = true
	}
}
