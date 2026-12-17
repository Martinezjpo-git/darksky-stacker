package com.darksky.stacker.skymap

import android.annotation.SuppressLint
import android.content.Context
import android.hardware.Sensor
import android.hardware.SensorEvent
import android.hardware.SensorEventListener
import android.hardware.SensorManager
import android.location.LocationManager
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlin.math.*

data class SkySensorState(
    val azimuthDeg: Double = 180.0,
    val altitudeDeg: Double = 35.0,
    val rollDeg: Double = 0.0,
    val compassAccuracy: Int = SensorManager.SENSOR_STATUS_ACCURACY_MEDIUM,
    val magneticFieldMicroTesla: Float = 50f,
    val needsCalibration: Boolean = false,
    val latitudeDeg: Double = -27.47,   // Default Brisbane / QLD until GPS fix
    val longitudeDeg: Double = 153.02,
    val hasGpsFix: Boolean = false
)

class SkySensorController(private val context: Context) : SensorEventListener {

    private val sensorManager = context.getSystemService(Context.SENSOR_SERVICE) as SensorManager
    private val rotationSensor: Sensor? = sensorManager.getDefaultSensor(Sensor.TYPE_ROTATION_VECTOR)
    private val magSensor: Sensor? = sensorManager.getDefaultSensor(Sensor.TYPE_MAGNETIC_FIELD)

    private val _state = MutableStateFlow(SkySensorState())
    val state: StateFlow<SkySensorState> = _state.asStateFlow()

    private val rotMatrix = FloatArray(9)
    private val remappedMatrix = FloatArray(9)
    private val orientation = FloatArray(3)
    private var smoothAzSin = 0.0
    private var smoothAzCos = -1.0
    private var smoothAlt = 35.0
    private var smoothInitialized = false

    fun start() {
        rotationSensor?.let {
            sensorManager.registerListener(this, it, SensorManager.SENSOR_DELAY_GAME)
        }
        magSensor?.let {
            sensorManager.registerListener(this, it, SensorManager.SENSOR_DELAY_UI)
        }
        refreshLocation()
    }

    fun stop() {
        sensorManager.unregisterListener(this)
    }

    @SuppressLint("MissingPermission")
    fun refreshLocation() {
        try {
            val lm = context.getSystemService(Context.LOCATION_SERVICE) as LocationManager
            val providers = listOf(LocationManager.GPS_PROVIDER, LocationManager.NETWORK_PROVIDER, LocationManager.PASSIVE_PROVIDER)
            for (p in providers) {
                val loc = runCatching { lm.getLastKnownLocation(p) }.getOrNull()
                if (loc != null) {
                    _state.value = _state.value.copy(
                        latitudeDeg = loc.latitude,
                        longitudeDeg = loc.longitude,
                        hasGpsFix = true
                    )
                    return
                }
            }
        } catch (_: Exception) {
            // Keep fallback coordinates if permission not granted yet
        }
    }

    override fun onSensorChanged(event: SensorEvent) {
        when (event.sensor.type) {
            Sensor.TYPE_ROTATION_VECTOR -> {
                SensorManager.getRotationMatrixFromVector(rotMatrix, event.values)
                // Remap so the back camera (negative Z axis) points at the sky when held upright
                SensorManager.remapCoordinateSystem(
                    rotMatrix,
                    SensorManager.AXIS_X,
                    SensorManager.AXIS_Z,
                    remappedMatrix
                )
                SensorManager.getOrientation(remappedMatrix, orientation)

                val rawAz = (Math.toDegrees(orientation[0].toDouble()) + 360.0) % 360.0
                val rawAlt = -Math.toDegrees(orientation[1].toDouble()).coerceIn(-89.5, 89.5)
                val rawRoll = Math.toDegrees(orientation[2].toDouble())

                // Low-pass filter for buttery-smooth AR sky overlay
                val alpha = 0.18
                val azRad = Math.toRadians(rawAz)
                if (!smoothInitialized) {
                    smoothAzSin = sin(azRad)
                    smoothAzCos = cos(azRad)
                    smoothAlt = rawAlt
                    smoothInitialized = true
                } else {
                    smoothAzSin = smoothAzSin * (1 - alpha) + sin(azRad) * alpha
                    smoothAzCos = smoothAzCos * (1 - alpha) + cos(azRad) * alpha
                    smoothAlt = smoothAlt * (1 - alpha) + rawAlt * alpha
                }
                val filteredAz = (Math.toDegrees(atan2(smoothAzSin, smoothAzCos)) + 360.0) % 360.0

                _state.value = _state.value.copy(
                    azimuthDeg = filteredAz,
                    altitudeDeg = smoothAlt,
                    rollDeg = rawRoll
                )
            }
            Sensor.TYPE_MAGNETIC_FIELD -> {
                val bx = event.values[0]
                val by = event.values[1]
                val bz = event.values[2]
                val mag = sqrt(bx * bx + by * by + bz * bz)
                val anomaly = mag < 20f || mag > 75f
                val lowAcc = event.accuracy <= SensorManager.SENSOR_STATUS_ACCURACY_LOW
                _state.value = _state.value.copy(
                    magneticFieldMicroTesla = mag,
                    compassAccuracy = event.accuracy,
                    needsCalibration = lowAcc || anomaly
                )
            }
        }
    }

    override fun onAccuracyChanged(sensor: Sensor?, accuracy: Int) {
        if (sensor?.type == Sensor.TYPE_MAGNETIC_FIELD || sensor?.type == Sensor.TYPE_ROTATION_VECTOR) {
            _state.value = _state.value.copy(
                compassAccuracy = accuracy,
                needsCalibration = accuracy <= SensorManager.SENSOR_STATUS_ACCURACY_LOW
            )
        }
    }
}
