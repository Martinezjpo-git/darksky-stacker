package com.darksky.stacker.cloud

import android.app.Activity
import android.content.Context
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.ActivityResult
import androidx.activity.result.IntentSenderRequest
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import com.google.android.gms.auth.api.identity.AuthorizationRequest
import com.google.android.gms.auth.api.identity.AuthorizationResult
import com.google.android.gms.auth.api.identity.ClearTokenRequest
import com.google.android.gms.auth.api.identity.Identity
import com.google.android.gms.common.api.ApiException
import com.google.android.gms.common.api.CommonStatusCodes
import com.google.android.gms.common.api.Scope
import com.google.android.gms.tasks.Task
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.NonCancellable
import kotlinx.coroutines.currentCoroutineContext
import kotlinx.coroutines.isActive
import kotlinx.coroutines.suspendCancellableCoroutine
import kotlinx.coroutines.withContext
import java.io.File
import java.net.HttpURLConnection
import java.net.URL
import java.net.URLEncoder
import kotlin.coroutines.resume
import kotlin.coroutines.resumeWithException

/** Each service asks for the narrowest permission Google offers: add files, and see only what this app added. */
enum class CloudService(val label: String, val detail: String, val scope: String) {
    DRIVE("Google Drive", "Puts exports in a folder called DarkSky Stacker. The app cannot see your other files.", "https://www.googleapis.com/auth/drive.file"),
    PHOTOS("Google Photos", "Adds exports to an album called DarkSky Stacker. The app cannot see your other photos.", "https://www.googleapis.com/auth/photoslibrary.appendonly")
}

/**
 * The link to the person's Google account. Google Play services shows the consent screen and keeps the
 * sign-in; this class asks it for a token when one is needed and remembers only which services are on.
 */
class GoogleConnection(private val activity: Activity, private val askConsent: suspend (IntentSenderRequest) -> ActivityResult) {
    private val prefs = activity.getSharedPreferences("cloud", Context.MODE_PRIVATE)
    var connected by mutableStateOf(CloudService.entries.filter { prefs.getBoolean(it.name, false) }.toSet())
        private set

    suspend fun connect(service: CloudService) {
        token(service)
        remember(service, true)
    }

    /** Withdraws the permission at Google, which covers both services, and forgets everything kept here. */
    suspend fun disconnect() {
        val any = connected.firstOrNull()
        withContext(NonCancellable) {
            if (any != null) runCatching {
                val token = authorize(any).accessToken ?: return@runCatching
                withContext(Dispatchers.IO) { revoke(token) }
                clear(token)
            }
            prefs.edit().clear().apply()
            connected = emptySet()
        }
    }

    /** Sends [file] and returns a sentence saying where it went. */
    suspend fun upload(service: CloudService, file: File, mime: String, progress: (Float) -> Unit): String {
        var token = token(service)
        val context = currentCoroutineContext()
        val step = { f: Float -> progress(f); context.isActive }
        for (attempt in 0..1) {
            try {
                return withContext(Dispatchers.IO) {
                    val google = GoogleUploader(token)
                    when (service) {
                        CloudService.DRIVE -> {
                            google.toDrive(file, mime, FOLDER, step)
                            "Uploaded to Drive, in the folder $FOLDER"
                        }
                        CloudService.PHOTOS -> {
                            val album = google.toPhotos(file, mime, prefs.getString(ALBUM, null), FOLDER, step)
                            prefs.edit().putString(ALBUM, album).apply()
                            "Added to Google Photos, in the album $FOLDER"
                        }
                    }
                }
            } catch (e: CloudException) {
                if (!e.signInAgain || attempt == 1) throw e
                clear(token) // Play services hands out the same token until told it no longer works
                token = token(service)
            }
        }
        throw CloudException("The upload did not finish.")
    }

    private suspend fun token(service: CloudService): String {
        val result = try {
            val first = authorize(service)
            val consent = first.pendingIntent
            if (first.hasResolution() && consent != null) {
                val reply = askConsent(IntentSenderRequest.Builder(consent.intentSender).build())
                if (reply.resultCode != Activity.RESULT_OK) throw CloudException("${service.label} was not connected.")
                Identity.getAuthorizationClient(activity).getAuthorizationResultFromIntent(reply.data)
            } else first
        } catch (e: ApiException) {
            throw CloudException(
                when (e.statusCode) {
                    CommonStatusCodes.DEVELOPER_ERROR -> "Google does not know this copy of the app yet. It has to be registered once: see docs/google-setup.md in the project."
                    CommonStatusCodes.CANCELED -> "${service.label} was not connected."
                    CommonStatusCodes.NETWORK_ERROR -> "There is no internet connection."
                    else -> "Google sign-in failed (${e.statusCode})."
                }
            )
        }
        if (service.scope !in result.grantedScopes) throw CloudException("${service.label} was not connected, because the permission was left unticked.")
        return result.accessToken ?: throw CloudException("Google sign-in gave no access. Try again.")
    }

    private suspend fun authorize(service: CloudService): AuthorizationResult =
        Identity.getAuthorizationClient(activity).authorize(AuthorizationRequest.builder().setRequestedScopes(listOf(Scope(service.scope))).build()).await()

    private suspend fun clear(token: String) {
        runCatching { Identity.getAuthorizationClient(activity).clearToken(ClearTokenRequest.builder().setToken(token).build()).await() }
    }

    private fun revoke(token: String) {
        val c = URL("https://oauth2.googleapis.com/revoke").openConnection() as HttpURLConnection
        try {
            c.requestMethod = "POST"
            c.connectTimeout = 15_000
            c.readTimeout = 15_000
            c.doOutput = true
            c.setRequestProperty("Content-Type", "application/x-www-form-urlencoded")
            c.outputStream.use { it.write("token=${URLEncoder.encode(token, "UTF-8")}".toByteArray()) }
            c.responseCode
        } finally {
            c.disconnect()
        }
    }

    private fun remember(service: CloudService, on: Boolean) {
        prefs.edit().putBoolean(service.name, on).apply()
        connected = if (on) connected + service else connected - service
    }

    private companion object {
        const val FOLDER = "DarkSky Stacker"
        const val ALBUM = "photos_album"
    }
}

private suspend fun <T> Task<T>.await(): T = suspendCancellableCoroutine { c ->
    addOnSuccessListener { c.resume(it) }
    addOnFailureListener { c.resumeWithException(it) }
    addOnCanceledListener { c.cancel() }
}

@Composable
fun rememberGoogleConnection(activity: Activity): GoogleConnection {
    val waiting = remember { arrayOfNulls<CompletableDeferred<ActivityResult>>(1) }
    val launcher = rememberLauncherForActivityResult(ActivityResultContracts.StartIntentSenderForResult()) { waiting[0]?.complete(it) }
    return remember(activity) {
        GoogleConnection(activity) { request ->
            val reply = CompletableDeferred<ActivityResult>()
            waiting[0]?.cancel()
            waiting[0] = reply
            launcher.launch(request)
            reply.await()
        }
    }
}
