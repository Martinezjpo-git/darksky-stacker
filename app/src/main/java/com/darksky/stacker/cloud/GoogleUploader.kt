package com.darksky.stacker.cloud

import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.io.IOException
import java.io.RandomAccessFile
import java.net.HttpURLConnection
import java.net.URL
import java.net.URLEncoder

/** A failure with a sentence that can be shown as it is. */
class CloudException(message: String, val signInAgain: Boolean = false) : IOException(message)

class HttpReply(val code: Int, val body: String, private val header: (String) -> String?) {
    fun header(name: String): String? = header.invoke(name)
    fun json(): JSONObject = runCatching { JSONObject(body) }.getOrDefault(JSONObject())
}

/**
 * Sends one file to Google Drive or Google Photos with a short-lived access token. The token lives in this
 * object only: it is never written to disk or logged, and is sent only to the Google hosts listed here.
 */
class GoogleUploader(
    private val token: String,
    private val pause: (Long) -> Unit = { Thread.sleep(it) },
    private val connect: (URL) -> HttpURLConnection = { it.openConnection() as HttpURLConnection }
) {
    /** Uploads into [folder] of the person's Drive, creating it if need be. Returns the file's web address. */
    fun toDrive(file: File, mime: String, folder: String, progress: (Float) -> Boolean): String {
        val metadata = JSONObject().put("name", file.name).put("parents", JSONArray().put(driveFolder(folder)))
        val start = call(
            "POST", "https://$API_HOST/upload/drive/v3/files?uploadType=resumable&fields=id,webViewLink",
            mapOf("Content-Type" to JSON, "X-Upload-Content-Type" to mime, "X-Upload-Content-Length" to file.length().toString()),
            metadata.toString().toByteArray()
        ).orThrow("Google Drive")
        val session = start.header("Location") ?: throw CloudException("Google Drive did not accept the upload. Try again later.")
        return resumable(session, file, progress).json().optString("webViewLink").ifEmpty { "https://drive.google.com/" }
    }

    private fun driveFolder(name: String): String {
        val query = "name = '${name.replace("\\", "\\\\").replace("'", "\\'")}' and mimeType = '$FOLDER' and trashed = false"
        // With the drive.file permission this only ever finds folders the app made itself
        val found = call("GET", "https://$API_HOST/drive/v3/files?fields=files(id)&q=" + URLEncoder.encode(query, "UTF-8")).orThrow("Google Drive").json().optJSONArray("files")
        found?.optJSONObject(0)?.optString("id")?.takeIf { it.isNotEmpty() }?.let { return it }
        val made = call("POST", "https://$API_HOST/drive/v3/files?fields=id", mapOf("Content-Type" to JSON), JSONObject().put("name", name).put("mimeType", FOLDER).toString().toByteArray()).orThrow("Google Drive")
        return made.json().optString("id").ifEmpty { throw CloudException("Google Drive did not create the folder.") }
    }

    /** Sends the file in pieces and picks up where the server says it stopped after a dropped connection. */
    private fun resumable(session: String, file: File, progress: (Float) -> Boolean): HttpReply {
        val size = file.length()
        var sent = 0L
        var failures = 0 // since the last byte that is known to have arrived
        var unsure = false // after a failure, ask how much arrived before sending more
        RandomAccessFile(file, "r").use { input ->
            val piece = ByteArray(CHUNK)
            while (true) {
                if (!progress(sent.toFloat() / size)) throw CloudException("Upload stopped.")
                val reply = try {
                    if (unsure) call("PUT", session, mapOf("Content-Range" to "bytes */$size"), ByteArray(0))
                    else {
                        val n = minOf(CHUNK.toLong(), size - sent).toInt()
                        input.seek(sent)
                        input.readFully(piece, 0, n)
                        call("PUT", session, mapOf("Content-Range" to "bytes $sent-${sent + n - 1}/$size"), piece, n)
                    }
                } catch (e: CloudException) {
                    throw e
                } catch (_: IOException) {
                    null
                }
                when {
                    reply != null && (reply.code == 200 || reply.code == 201) -> return reply
                    reply != null && reply.code == 308 -> {
                        // "bytes=0-1048575": everything up to and including the last number has arrived
                        val next = reply.header("Range")?.substringAfterLast('-')?.toLongOrNull()?.plus(1) ?: 0L
                        if (next > sent) failures = 0 else if (!unsure && ++failures > MAX_FAILURES) throw CloudException("Google Drive is not taking the file. Try again later.")
                        sent = next.coerceIn(0L, size)
                        unsure = false
                        continue
                    }
                    reply == null || reply.code >= 500 || reply.code == 429 -> {
                        failures++
                        unsure = true
                    }
                    reply.code == 404 -> throw CloudException("The upload took too long and expired. Start it again.")
                    else -> reply.orThrow("Google Drive")
                }
                if (failures > MAX_FAILURES) throw CloudException("The connection keeps dropping. Try again on Wi-Fi.")
                pause(1000L shl failures.coerceAtMost(5))
            }
        }
    }

    /**
     * Adds a picture to Google Photos, in the album [albumId] when it still exists, or a new one called
     * [albumTitle]. Returns the album's id, to be used next time.
     */
    fun toPhotos(file: File, mime: String, albumId: String?, albumTitle: String, progress: (Float) -> Boolean): String {
        if (file.length() > PHOTOS_LIMIT) throw CloudException("Google Photos takes pictures up to 200 MB. Send a JPEG, or put this file in Drive.")
        val upload = call(
            "POST", "https://$PHOTOS_HOST/v1/uploads",
            mapOf("Content-Type" to "application/octet-stream", "X-Goog-Upload-Content-Type" to mime, "X-Goog-Upload-Protocol" to "raw"), file, progress
        ).orThrow("Google Photos").body.trim()
        if (upload.isEmpty()) throw CloudException("Google Photos did not accept the file.")

        fun newAlbum() = call("POST", "https://$PHOTOS_HOST/v1/albums", mapOf("Content-Type" to JSON), JSONObject().put("album", JSONObject().put("title", albumTitle)).toString().toByteArray())
            .orThrow("Google Photos").json().optString("id").ifEmpty { throw CloudException("Google Photos did not create the album.") }

        fun add(album: String): HttpReply {
            val item = JSONObject().put("simpleMediaItem", JSONObject().put("fileName", file.name).put("uploadToken", upload))
            return call("POST", "https://$PHOTOS_HOST/v1/mediaItems:batchCreate", mapOf("Content-Type" to JSON), JSONObject().put("albumId", album).put("newMediaItems", JSONArray().put(item)).toString().toByteArray())
        }

        var album = albumId ?: newAlbum()
        var reply = add(album)
        if (albumId != null && reply.code in listOf(400, 403, 404)) { // deleted since
            album = newAlbum()
            reply = add(album)
        }
        val status = reply.orThrow("Google Photos").json().optJSONArray("newMediaItemResults")?.optJSONObject(0)?.optJSONObject("status")
        if (status != null && status.optInt("code", 0) != 0) throw CloudException("Google Photos refused the picture: ${status.optString("message").take(120)}")
        return album
    }

    private fun HttpReply.orThrow(service: String): HttpReply {
        if (code in 200..299) return this
        val reason = json().optJSONObject("error")?.optString("message").orEmpty().take(160)
        throw when {
            code == 401 -> CloudException("The connection to $service has expired. Connect again.", signInAgain = true)
            code == 403 && "torage" in reason -> CloudException("Your Google storage is full.")
            code == 403 -> CloudException("$service refused access. $reason".trim(), signInAgain = true)
            code == 429 -> CloudException("$service is busy. Wait a minute and try again.")
            else -> CloudException("$service answered with an error ($code). $reason".trim())
        }
    }

    private fun call(method: String, url: String, headers: Map<String, String> = emptyMap(), body: ByteArray? = null, length: Int = body?.size ?: 0): HttpReply =
        send(method, url, headers, body?.let { length.toLong() }) { out -> body?.let { out.write(it, 0, length) } }

    private fun call(method: String, url: String, headers: Map<String, String>, file: File, progress: (Float) -> Boolean): HttpReply =
        send(method, url, headers, file.length()) { out ->
            val buffer = ByteArray(1 shl 16)
            var sent = 0L
            file.inputStream().use { input ->
                while (true) {
                    val n = input.read(buffer)
                    if (n < 0) break
                    out.write(buffer, 0, n)
                    sent += n
                    if (!progress(sent.toFloat() / file.length())) throw CloudException("Upload stopped.")
                }
            }
        }

    private fun send(method: String, address: String, headers: Map<String, String>, length: Long?, write: (java.io.OutputStream) -> Unit): HttpReply {
        val url = URL(address)
        // The session address comes from a server reply, so it is checked like any other input before the token goes there
        if (url.protocol != "https" || url.host !in HOSTS || (url.port != -1 && url.port != 443) || url.userInfo != null) throw CloudException("The upload was sent to an unexpected address and was stopped.")
        val c = connect(url)
        try {
            c.instanceFollowRedirects = false
            c.connectTimeout = 20_000
            c.readTimeout = 60_000
            c.useCaches = false
            c.requestMethod = method
            c.setRequestProperty("Authorization", "Bearer $token")
            headers.forEach { (k, v) -> c.setRequestProperty(k, v) }
            if (length != null) {
                c.doOutput = true
                c.setFixedLengthStreamingMode(length)
                c.outputStream.use(write)
            }
            val code = c.responseCode
            val text = (if (code >= 400) c.errorStream else c.inputStream)?.use(::readReply).orEmpty()
            val names = listOf("Location", "Range").associateWith { c.getHeaderField(it) }
            return HttpReply(code, text) { names[it] }
        } finally {
            c.disconnect()
        }
    }

    private fun readReply(input: java.io.InputStream): String {
        val out = java.io.ByteArrayOutputStream()
        val buffer = ByteArray(8192)
        while (out.size() < MAX_REPLY) {
            val n = input.read(buffer)
            if (n < 0) break
            out.write(buffer, 0, n)
        }
        return out.toString("UTF-8")
    }

    private companion object {
        const val API_HOST = "www.googleapis.com"
        const val PHOTOS_HOST = "photoslibrary.googleapis.com"
        val HOSTS = setOf(API_HOST, PHOTOS_HOST)
        const val JSON = "application/json; charset=UTF-8"
        const val FOLDER = "application/vnd.google-apps.folder"
        const val CHUNK = 8 * 1024 * 1024 // Drive wants multiples of 256 KB
        const val MAX_FAILURES = 6
        const val MAX_REPLY = 1 shl 20
        const val PHOTOS_LIMIT = 200L * 1000 * 1000
    }
}
