package com.darksky.stacker.skymap

import android.annotation.SuppressLint
import android.content.Context
import android.hardware.GeomagneticField
import android.hardware.Sensor
import android.hardware.SensorEvent
import android.hardware.SensorEventListener
import android.hardware.SensorManager
import android.location.Location
import android.location.LocationManager
import android.view.Surface
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlin.math.cos
import kotlin.math.sin
import kotlin.math.sqrt

data class Place(val latitudeDeg: Double, val longitudeDeg: Double, val altitudeM: Double = 0.0, val measured: Boolean = false)

/** Where the sky is seen from. Remembers the last fix, because dark sites rarely have reception. */
object SkyLocation {
    private val _place = MutableStateFlow(Place(-27.47, 153.02)) // Brisbane, until there is a fix
    val place: StateFlow<Place> = _place.asStateFlow()

    fun load(context: Context) {
        val p = context.getSharedPreferences("sky", Context.MODE_PRIVATE)
        if (!_place.value.measured && p.contains("lat")) {
            _place.value = Place(p.getFloat("lat", 0f).toDouble(), p.getFloat("lon", 0f).toDouble(), p.getFloat("alt", 0f).toDouble(), measured = true)
        }
    }

    /** Uses the newest known fix at once and asks for a fresh one. Needs the location permission. */
    @SuppressLint("MissingPermission")
    fun refresh(context: Context) {
        val lm = context.getSystemService(Context.LOCATION_SERVICE) as LocationManager
        try {
            val providers = lm.getProviders(true)
            providers.mapNotNull { lm.getLastKnownLocation(it) }.maxByOrNull { it.time }?.let { accept(context, it) }
            val provider = listOf(LocationManager.GPS_PROVIDER, LocationManager.NETWORK_PROVIDER).firstOrNull { it in providers } ?: return
            lm.getCurrentLocation(provider, null, context.mainExecutor) { fix: Location? -> fix?.let { accept(context, it) } }
        } catch (_: SecurityException) {
            // Permission not granted: keep the last place
        }
    }

    private fun accept(context: Context, l: Location) {
        _place.value = Place(l.latitude, l.longitude, l.altitude, measured = true)
        context.getSharedPreferences("sky", Context.MODE_PRIVATE).edit()
            .putFloat("lat", l.latitude.toFloat()).putFloat("lon", l.longitude.toFloat()).putFloat("alt", l.altitude.toFloat()).apply()
    }
}

/** Which way the back of the phone points: three perpendicular directions in east-north-up coordinates. */
data class ViewBasis(val right: SkyVector, val up: SkyVector, val forward: SkyVector) {
    /** The same view swung around the vertical, for nudging the compass by hand. */
    fun turned(degrees: Double): ViewBasis {
        val a = Math.toRadians(degrees)
        fun turn(v: SkyVector) = SkyVector(v.x * cos(a) + v.y * sin(a), v.y * cos(a) - v.x * sin(a), v.z)
        return ViewBasis(turn(right), turn(up), turn(forward))
    }

    companion object {
        fun looking(azDeg: Double, altDeg: Double): ViewBasis {
            val f = SkyVector.fromHorizontal(azDeg, altDeg)
            val az = Math.toRadians(azDeg)
            val r = SkyVector(cos(az), -sin(az), 0.0)
            return ViewBasis(r, cross(r, f), f)
        }

        fun cross(a: SkyVector, b: SkyVector) = SkyVector(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x)
    }
}

data class SkySensorState(
    val basis: ViewBasis? = null,
    val compassAccuracy: Int = SensorManager.SENSOR_STATUS_ACCURACY_MEDIUM,
    val magneticFieldMicroTesla: Float = 50f,
    val needsCalibration: Boolean = false
)

class SkySensorController(private val context: Context) : SensorEventListener {

    private val sensorManager = context.getSystemService(Context.SENSOR_SERVICE) as SensorManager
    private val rotationSensor: Sensor? = sensorManager.getDefaultSensor(Sensor.TYPE_ROTATION_VECTOR)
    private val magSensor: Sensor? = sensorManager.getDefaultSensor(Sensor.TYPE_MAGNETIC_FIELD)

    private val _state = MutableStateFlow(SkySensorState())
    val state: StateFlow<SkySensorState> = _state.asStateFlow()
    val hasCompass: Boolean get() = rotationSensor != null

    private val matrix = FloatArray(9)
    private var forward: SkyVector? = null
    private var up: SkyVector? = null
    private var declinationRad = 0.0

    fun start() {
        rotationSensor?.let { sensorManager.registerListener(this, it, SensorManager.SENSOR_DELAY_GAME) }
        magSensor?.let { sensorManager.registerListener(this, it, SensorManager.SENSOR_DELAY_UI) }
    }

    fun stop() = sensorManager.unregisterListener(this)

    /** The compass finds magnetic north. The stars follow true north, which in eastern Australia is about 11 degrees away. */
    fun setPlace(p: Place) {
        val field = GeomagneticField(p.latitudeDeg.toFloat(), p.longitudeDeg.toFloat(), p.altitudeM.toFloat(), System.currentTimeMillis())
        declinationRad = Math.toRadians(field.declination.toDouble())
    }

    override fun onSensorChanged(event: SensorEvent) {
        when (event.sensor.type) {
            Sensor.TYPE_ROTATION_VECTOR -> updateDirection(event.values)
            Sensor.TYPE_MAGNETIC_FIELD -> {
                val (x, y, z) = event.values
                val strength = sqrt(x * x + y * y + z * z)
                // Far outside the Earth's own field means a magnet or a lot of steel nearby
                val disturbed = strength < 20f || strength > 75f
                _state.value = _state.value.copy(
                    magneticFieldMicroTesla = strength,
                    compassAccuracy = event.accuracy,
                    needsCalibration = disturbed || event.accuracy <= SensorManager.SENSOR_STATUS_ACCURACY_LOW
                )
            }
        }
    }

    private fun updateDirection(rotation: FloatArray) {
        SensorManager.getRotationMatrixFromVector(matrix, rotation)
        // Columns of the matrix are the phone's own axes in east-north-up coordinates; turn them to true north.
        val c = cos(declinationRad)
        val s = sin(declinationRad)
        fun axis(i: Int, sign: Double): SkyVector {
            val e = matrix[i] * sign
            val n = matrix[i + 3] * sign
            return SkyVector(e * c + n * s, n * c - e * s, matrix[i + 6] * sign)
        }
        val newForward = axis(2, -1.0) // the camera looks out of the back
        @Suppress("DEPRECATION")
        val newUp = when (runCatching { context.display?.rotation }.getOrNull()) {
            Surface.ROTATION_90 -> axis(0, -1.0)
            Surface.ROTATION_180 -> axis(1, -1.0)
            Surface.ROTATION_270 -> axis(0, 1.0)
            else -> axis(1, 1.0)
        }
        // Smooth hard while still, to calm the jitter of a hand-held phone; follow quickly when it moves.
        val moved = forward?.let { 1.0 - it.dot(newForward) } ?: 1.0
        val follow = (0.10 + moved * 60.0).coerceAtMost(0.6)
        val f = normalise(blend(forward ?: newForward, newForward, follow))
        val u0 = blend(up ?: newUp, newUp, follow)
        val along = u0.dot(f)
        val u = normalise(SkyVector(u0.x - f.x * along, u0.y - f.y * along, u0.z - f.z * along))
        forward = f
        up = u
        _state.value = _state.value.copy(basis = ViewBasis(ViewBasis.cross(f, u), u, f))
    }

    private fun blend(a: SkyVector, b: SkyVector, t: Double) = SkyVector(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t)
    private fun normalise(v: SkyVector): SkyVector = sqrt(v.dot(v)).coerceAtLeast(1e-9).let { SkyVector(v.x / it, v.y / it, v.z / it) }

    override fun onAccuracyChanged(sensor: Sensor?, accuracy: Int) = Unit // read with every magnetometer sample instead
}
