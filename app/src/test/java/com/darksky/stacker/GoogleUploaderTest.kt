package com.darksky.stacker

import com.darksky.stacker.cloud.CloudException
import com.darksky.stacker.cloud.GoogleUploader
import org.json.JSONObject
import org.junit.Assert.*
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.ByteArrayInputStream
import java.io.ByteArrayOutputStream
import java.io.IOException
import java.io.InputStream
import java.io.OutputStream
import java.net.HttpURLConnection
import java.net.URL

/** Runs the uploader against a stand-in for Google that keeps what it receives. */
class GoogleUploaderTest {
    @get:Rule
    val temp = TemporaryFolder()

    private class Request(val method: String, val url: URL, val headers: Map<String, String>, val body: ByteArray)
    private class Reply(val code: Int, val body: String = "", val headers: Map<String, String> = emptyMap())

    private inner class Connection(url: URL, private val serve: (Request) -> Reply) : HttpURLConnection(url) {
        private val sent = ByteArrayOutputStream()
        private val seen = mutableMapOf<String, String>()
        private val reply by lazy { serve(Request(requestMethod, url, seen, sent.toByteArray()).also { log += it }) }
        override fun connect() = Unit
        override fun disconnect() = Unit
        override fun usingProxy() = false
        override fun setRequestProperty(key: String, value: String) { seen[key] = value }
        override fun getOutputStream(): OutputStream = sent
        override fun getResponseCode(): Int = reply.code
        override fun getInputStream(): InputStream = ByteArrayInputStream(reply.body.toByteArray())
        override fun getErrorStream(): InputStream = ByteArrayInputStream(reply.body.toByteArray())
        override fun getHeaderField(name: String): String? = reply.headers[name]
    }

    private val log = mutableListOf<Request>()
    private fun uploader(serve: (Request) -> Reply) = GoogleUploader("secret-token", pause = {}) { Connection(it, serve) }
    private fun file(bytes: Int) = temp.newFile("Mount Barney.jpg").apply { writeBytes(ByteArray(bytes) { (it * 31 + it / 7).toByte() }) }

    private val session = "https://www.googleapis.com/upload/drive/v3/files?uploadType=resumable&upload_id=abc"

    /** Drive with one flaw: it loses the connection or half a piece when told to. */
    private inner class Drive(private val flaw: (Int) -> String?) {
        val stored = ByteArrayOutputStream()
        private var puts = 0
        fun serve(r: Request): Reply = when {
            r.method == "GET" -> Reply(200, """{"files":[]}""")
            r.method == "POST" && r.url.path == "/drive/v3/files" -> Reply(200, """{"id":"folder1"}""")
            r.method == "POST" -> Reply(200, headers = mapOf("Location" to session))
            else -> {
                val range = r.headers.getValue("Content-Range")
                val total = range.substringAfter('/').toInt()
                if (range.startsWith("bytes */")) progress(total)
                else {
                    val from = range.substringAfter("bytes ").substringBefore('-').toInt()
                    assertEquals("no gaps or repeats", stored.size(), from)
                    when (flaw(++puts)) {
                        "drop" -> throw IOException("connection reset")
                        "half" -> { stored.write(r.body, 0, 256 * 1024); progress(total) }
                        "busy" -> Reply(503)
                        else -> { stored.write(r.body); progress(total) }
                    }
                }
            }
        }
        private fun progress(total: Int) = if (stored.size() == total) Reply(200, """{"id":"f","webViewLink":"https://drive.google.com/file/d/f/view"}""")
            else Reply(308, headers = if (stored.size() > 0) mapOf("Range" to "bytes=0-${stored.size() - 1}") else emptyMap())
    }

    @Test
    fun driveGetsTheWholeFileInTheRightFolder() {
        val f = file(20_000_000)
        val drive = Drive { null }
        val link = uploader(drive::serve).toDrive(f, "image/jpeg", "DarkSky Stacker") { true }
        assertEquals("https://drive.google.com/file/d/f/view", link)
        assertArrayEquals(f.readBytes(), drive.stored.toByteArray())
        val start = log.first { "uploadType=resumable" in it.url.query.orEmpty() && it.method == "POST" }
        val metadata = JSONObject(String(start.body))
        assertEquals("Mount Barney.jpg", metadata.getString("name"))
        assertEquals("folder1", metadata.getJSONArray("parents").getString(0))
        assertTrue(log.filter { it.method == "PUT" }.dropLast(1).all { it.body.size % (256 * 1024) == 0 })
        assertTrue(log.all { it.headers["Authorization"] == "Bearer secret-token" && it.url.protocol == "https" })
    }

    @Test
    fun driveUploadSurvivesABadConnection() {
        val f = file(30_000_000)
        val drive = Drive { listOf("drop", null, "half", "busy", "drop", null).getOrNull(it - 1) }
        uploader(drive::serve).toDrive(f, "image/jpeg", "DarkSky Stacker") { true }
        assertArrayEquals(f.readBytes(), drive.stored.toByteArray())
    }

    @Test
    fun driveGivesUpWhenNothingGetsThrough() {
        val e = assertThrows(CloudException::class.java) { uploader(Drive { "drop" }::serve).toDrive(file(1000), "image/jpeg", "x") { true } }
        assertTrue(e.message!!.contains("connection"))
    }

    @Test
    fun theTokenOnlyGoesToGoogle() {
        for (bad in listOf("https://evil.example/upload", "http://www.googleapis.com/upload", "https://www.googleapis.com.evil.example/u", "https://www.googleapis.com@evil.example/u", "https://www.googleapis.com:8443/u")) {
            log.clear()
            assertThrows(bad, CloudException::class.java) {
                uploader { if (it.method == "GET") Reply(200, """{"files":[{"id":"a"}]}""") else Reply(200, headers = mapOf("Location" to bad)) }.toDrive(file(10).also { it.deleteOnExit() }, "image/jpeg", "x") { true }
            }
            assertTrue(bad, log.none { it.url.toString() == bad })
            temp.root.listFiles()!!.forEach { it.delete() }
        }
    }

    @Test
    fun expiredSignInIsReportedAsSuch() {
        val e = assertThrows(CloudException::class.java) { uploader { Reply(401, """{"error":{"message":"Invalid Credentials"}}""") }.toDrive(file(10), "image/jpeg", "x") { true } }
        assertTrue(e.signInAgain)
        assertFalse(e.toString().contains("secret-token"))
    }

    @Test
    fun uploadsStopWhenAskedTo() {
        val e = assertThrows(CloudException::class.java) { uploader(Drive { null }::serve).toDrive(file(20_000_000), "image/jpeg", "x") { it < 0.3f } }
        assertEquals("Upload stopped.", e.message)
    }

    private fun photos(r: Request): Reply = when (r.url.path) {
        "/v1/uploads" -> Reply(200, "upload-token-1")
        "/v1/albums" -> Reply(200, """{"id":"new-album"}""")
        "/v1/mediaItems:batchCreate" -> if ("old-album" in String(r.body)) Reply(404, """{"error":{"message":"not found"}}""")
            else Reply(200, """{"newMediaItemResults":[{"status":{"message":"Success"},"mediaItem":{"id":"m"}}]}""")
        else -> Reply(500)
    }

    @Test
    fun photosGetsTheFileAndRemembersItsAlbum() {
        val f = file(300_000)
        assertEquals("new-album", uploader(::photos).toPhotos(f, "image/jpeg", null, "DarkSky Stacker") { true })
        assertArrayEquals(f.readBytes(), log.first { it.url.path == "/v1/uploads" }.body)
        assertEquals("image/jpeg", log[0].headers["X-Goog-Upload-Content-Type"])
        val item = JSONObject(String(log.last().body))
        assertEquals("new-album", item.getString("albumId"))
        assertEquals("upload-token-1", item.getJSONArray("newMediaItems").getJSONObject(0).getJSONObject("simpleMediaItem").getString("uploadToken"))
    }

    @Test
    fun aDeletedAlbumIsReplaced() = assertEquals("new-album", uploader(::photos).toPhotos(file(1000), "image/jpeg", "old-album", "DarkSky Stacker") { true })

    @Test
    fun aRefusedPictureIsAnError() {
        val e = assertThrows(CloudException::class.java) {
            uploader { if (it.url.path.endsWith("batchCreate")) Reply(200, """{"newMediaItemResults":[{"status":{"code":3,"message":"Unsupported format"}}]}""") else photos(it) }
                .toPhotos(file(1000), "image/tiff", "a", "x") { true }
        }
        assertTrue(e.message!!.contains("Unsupported format"))
    }
}
