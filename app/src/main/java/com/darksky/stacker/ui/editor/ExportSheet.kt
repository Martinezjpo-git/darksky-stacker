package com.darksky.stacker.ui.editor

import androidx.compose.foundation.clickable
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.unit.dp
import com.darksky.stacker.cloud.CloudService
import com.darksky.stacker.data.ExportFormat
import com.darksky.stacker.data.ExportLayer
import com.darksky.stacker.data.ExportRequest
import com.darksky.stacker.nativeengine.PictureFrame
import com.darksky.stacker.ui.components.Dial
import kotlin.math.roundToInt

enum class Destination(val label: String) {
    GALLERY("Save to this phone"),
    SHARE("Share with an app"),
    PHOTOS("Google Photos"),
    DRIVE("Google Drive"),
    FILES("Choose a folder")
}

private val sizes = listOf("Full size" to 0, "4096 px" to 4096, "2048 px" to 2048, "1080 px" to 1080)

@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun ExportSheet(
    frame: PictureFrame,
    request: ExportRequest,
    connected: Set<CloudService>,
    onRequest: (ExportRequest) -> Unit,
    onSend: (Destination) -> Unit,
    onConnect: (CloudService) -> Unit,
    onDisconnect: () -> Unit,
    onDismiss: () -> Unit
) {
    ModalBottomSheet(onDismissRequest = onDismiss, sheetState = rememberModalBottomSheetState(skipPartiallyExpanded = true)) {
        Column(Modifier.fillMaxWidth().verticalScroll(rememberScrollState()).padding(horizontal = 20.dp).padding(bottom = 24.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
            val raw = request.format == ExportFormat.FITS
            Choices(ExportFormat.entries, request.format, { it.label }) { onRequest(request.copy(format = it)) }
            Text(request.format.detail, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
            if (!raw) {
                Choices(sizes.filter { it.second == 0 || it.second < maxOf(frame.width, frame.height) }, sizes.first { it.second == request.longEdge }, { it.first }) { onRequest(request.copy(longEdge = it.second)) }
                Choices(ExportLayer.entries, request.layer, { it.label }) { onRequest(request.copy(layer = it)) }
                val (w, h) = frame.sizeFor(request.longEdge)
                Text("$w × $h pixels", style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
            }
            if (request.format == ExportFormat.JPEG) Dial("JPEG quality", request.quality.toFloat(), 60f..100f, "${request.quality}") { onRequest(request.copy(quality = it.roundToInt())) }

            HorizontalDivider(Modifier.padding(vertical = 4.dp))
            Destination.entries.forEach { d ->
                val service = when (d) {
                    Destination.PHOTOS -> CloudService.PHOTOS
                    Destination.DRIVE -> CloudService.DRIVE
                    else -> null
                }
                Row(Modifier.fillMaxWidth().heightIn(min = 52.dp).clickable { onSend(d) }, verticalAlignment = Alignment.CenterVertically) {
                    Column(Modifier.weight(1f)) {
                        Text(d.label, style = MaterialTheme.typography.bodyLarge)
                        val detail = when {
                            service == null -> null
                            service in connected -> "Uploads straight away"
                            else -> "Hands it to the ${service.label.removePrefix("Google ")} app"
                        }
                        if (detail != null) Text(detail, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
                    }
                    if (service != null && service !in connected) TextButton(onClick = { onConnect(service) }) { Text("Connect") }
                }
            }
            if (connected.isNotEmpty()) TextButton(onClick = onDisconnect) { Text("Disconnect Google account") }
        }
    }
}

@Composable
private fun <T> Choices(all: List<T>, selected: T, label: (T) -> String, onSelect: (T) -> Unit) = Row(
    Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
    horizontalArrangement = Arrangement.spacedBy(8.dp)
) {
    all.forEach { v -> FilterChip(selected = v == selected, onClick = { onSelect(v) }, label = { Text(label(v)) }) }
}
