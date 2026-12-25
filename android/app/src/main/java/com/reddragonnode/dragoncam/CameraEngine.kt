/*
 * DragonCam - use your phone as a camera in OBS Studio
 * Copyright (C) 2026 RedDragonNode
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 */
package com.reddragonnode.dragoncam

import android.annotation.SuppressLint
import android.content.Context
import android.graphics.Rect
import android.hardware.camera2.CameraCaptureSession
import android.hardware.camera2.CameraCharacteristics
import android.hardware.camera2.CameraDevice
import android.hardware.camera2.CameraManager
import android.hardware.camera2.CaptureRequest
import android.media.MediaCodec
import android.media.MediaCodecInfo
import android.media.MediaFormat
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.SystemClock
import android.util.Log
import android.util.Range
import android.util.Size
import android.view.Surface
import android.view.SurfaceHolder
import org.json.JSONArray
import org.json.JSONObject
import kotlin.math.abs
import kotlin.math.max
import kotlin.math.min
import kotlin.math.roundToInt
import kotlin.math.sqrt

/** Camera2 preview + MediaCodec encoder. All methods run on [handler]'s thread. */
class CameraEngine(private val context: Context, private val handler: Handler, private val sink: Sink) {
    interface Sink {
        /** The preview needs this buffer size (landscape, as the sensor delivers it). */
        fun onPreviewSize(size: Size)
        fun onCodecConfig(hevc: Boolean, width: Int, height: Int, csd: ByteArray)
        fun onFrame(ptsUs: Long, key: Boolean, data: ByteArray)
        fun onCameraInfo(text: String)
        fun onError(message: String)
    }

    private val manager = context.getSystemService(CameraManager::class.java)

    private var config = StreamConfig()
    private var streaming = false

    private var cameraId: String? = null
    private var device: CameraDevice? = null
    private var opening = false
    private var session: CameraCaptureSession? = null
    private var encoder: MediaCodec? = null
    private var encoderSurface: Surface? = null
    private var encoderSize = Size(0, 0)
    private var encoderHevc = false
    private var generation = 0

    private var previewHolder: SurfaceHolder? = null
    private var previewSize: Size? = null
    private var wantedPreview: Size? = null

    /** Clockwise quarter turns to show the picture upright, set from the UI. */
    @Volatile var deviceOrientation = 0

    /** Offset from the camera clock to System.nanoTime, in ns. */
    private var clockOffsetNs = 0L

    fun cameraList(): JSONArray {
        val list = JSONArray()
        for (id in manager.cameraIdList) {
            try {
                val c = manager.getCameraCharacteristics(id)
                val facing = when (c.get(CameraCharacteristics.LENS_FACING)) {
                    CameraCharacteristics.LENS_FACING_FRONT -> "front"
                    CameraCharacteristics.LENS_FACING_BACK -> "back"
                    else -> "external"
                }
                val map = c.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP) ?: continue
                val sizes = JSONArray()
                map.getOutputSizes(MediaCodec::class.java)
                    ?.filter { it.width >= 640 && it.width * 9 == it.height * 16 || it.width == 640 && it.height == 480 }
                    ?.sortedByDescending { it.width }
                    ?.forEach { sizes.put("${it.width}x${it.height}") }
                val fps = JSONArray()
                c.get(CameraCharacteristics.CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES)
                    ?.map { it.upper }?.distinct()?.sorted()?.forEach { fps.put(it) }
                val zoom = zoomRange(c)
                val label = buildString {
                    append(
                        when (facing) {
                            "front" -> context.getString(R.string.camera_front)
                            "back" -> context.getString(R.string.camera_back)
                            else -> context.getString(R.string.camera_external)
                        }
                    )
                    val mm = equivalentFocal(c)
                    if (mm > 0) append(" · $mm mm")
                    append(" (").append(id).append(')')
                }
                list.put(
                    JSONObject()
                        .put("id", id)
                        .put("facing", facing)
                        .put("label", label)
                        .put("sizes", sizes)
                        .put("fps", fps)
                        .put("zoomMin", zoom.lower.toDouble())
                        .put("zoomMax", zoom.upper.toDouble())
                        .put("torch", c.get(CameraCharacteristics.FLASH_INFO_AVAILABLE) == true)
                )
            } catch (e: Exception) {
                Log.w(TAG, "camera $id", e)
            }
        }
        return list
    }

    private fun equivalentFocal(c: CameraCharacteristics): Int {
        val f = c.get(CameraCharacteristics.LENS_INFO_AVAILABLE_FOCAL_LENGTHS)?.firstOrNull() ?: return 0
        val s = c.get(CameraCharacteristics.SENSOR_INFO_PHYSICAL_SIZE) ?: return 0
        val diag = sqrt(s.width * s.width + s.height * s.height)
        return if (diag > 0) (f * 43.27f / diag).roundToInt() else 0
    }

    private fun zoomRange(c: CameraCharacteristics): Range<Float> {
        if (Build.VERSION.SDK_INT >= 30) {
            c.get(CameraCharacteristics.CONTROL_ZOOM_RATIO_RANGE)?.let { return it }
        }
        val maxDigital = c.get(CameraCharacteristics.SCALER_AVAILABLE_MAX_DIGITAL_ZOOM) ?: 1f
        return Range(1f, maxDigital)
    }

    private fun resolveCamera(wanted: String): String? {
        val ids = manager.cameraIdList
        if (wanted.isNotEmpty() && wanted in ids) return wanted
        return ids.firstOrNull {
            manager.getCameraCharacteristics(it).get(CameraCharacteristics.LENS_FACING) == CameraCharacteristics.LENS_FACING_BACK
        } ?: ids.firstOrNull()
    }

    fun setPreview(holder: SurfaceHolder?, width: Int, height: Int) {
        previewHolder = holder
        previewSize = if (holder != null) Size(width, height) else null
        if (needsPreviewOnly() || sessionPreviewMismatch()) restart()
    }

    private fun needsPreviewOnly() = session == null && !opening

    private fun sessionPreviewMismatch(): Boolean {
        val ready = previewReady()
        return session != null && ready != sessionHasPreview
    }

    private var sessionHasPreview = false

    private fun previewReady(): Boolean {
        val want = wantedPreview ?: return false
        val have = previewSize ?: return false
        return previewHolder?.surface?.isValid == true && have == want
    }

    /** New settings from OBS, or streaming switched on/off. */
    fun apply(newConfig: StreamConfig, stream: Boolean) {
        val old = config
        val oldStream = streaming
        config = newConfig
        streaming = stream && !newConfig.paused
        if (newConfig.needsRestart(old) || streaming != oldStream || session == null) {
            restart()
        } else {
            updateRequest()
            if (newConfig.bitrate != old.bitrate) {
                encoder?.setParameters(Bundle().apply { putInt(MediaCodec.PARAMETER_KEY_VIDEO_BITRATE, newConfig.bitrate) })
            }
        }
    }

    fun requestKeyframe() {
        encoder?.setParameters(Bundle().apply { putInt(MediaCodec.PARAMETER_KEY_REQUEST_SYNC_FRAME, 0) })
    }

    fun release() {
        closeSession()
        device?.close()
        device = null
        cameraId = null
    }

    private fun closeSession() {
        generation++
        try {
            session?.close()
        } catch (_: Exception) {
        }
        session = null
        stopEncoder()
    }

    private fun stopEncoder() {
        encoder?.let {
            try {
                it.stop()
            } catch (_: Exception) {
            }
            it.release()
        }
        encoder = null
        encoderSurface?.release()
        encoderSurface = null
    }

    @SuppressLint("MissingPermission")
    private fun restart() {
        closeSession()
        val id = resolveCamera(config.camera) ?: run {
            sink.onError(context.getString(R.string.error_no_camera))
            return
        }
        val chars = manager.getCameraCharacteristics(id)
        sensorOrientation = chars.get(CameraCharacteristics.SENSOR_ORIENTATION) ?: 90
        frontFacing = chars.get(CameraCharacteristics.LENS_FACING) == CameraCharacteristics.LENS_FACING_FRONT
        val map = chars.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP) ?: return
        val streamSize = pickSize(map.getOutputSizes(MediaCodec::class.java), config.width, config.height)
        val pSize = pickSize(
            map.getOutputSizes(SurfaceHolder::class.java),
            min(streamSize.width, 1920), min(streamSize.height, 1080),
            streamSize.width.toFloat() / streamSize.height
        )
        if (wantedPreview != pSize) {
            wantedPreview = pSize
            sink.onPreviewSize(pSize)
        }
        if (id != cameraId || device == null) {
            device?.close()
            device = null
            cameraId = id
            opening = true
            val gen = generation
            try {
                manager.openCamera(id, object : CameraDevice.StateCallback() {
                    override fun onOpened(camera: CameraDevice) {
                        opening = false
                        if (gen != generation || cameraId != id) {
                            camera.close()
                            return
                        }
                        device = camera
                        createSession(chars, streamSize)
                    }

                    override fun onDisconnected(camera: CameraDevice) {
                        opening = false
                        camera.close()
                        if (device == camera) {
                            device = null
                            cameraId = null
                            closeSession()
                        }
                    }

                    override fun onError(camera: CameraDevice, error: Int) {
                        opening = false
                        camera.close()
                        if (device == camera || device == null) {
                            device = null
                            cameraId = null
                            closeSession()
                        }
                        sink.onError(context.getString(R.string.error_camera, error))
                    }
                }, handler)
            } catch (e: Exception) {
                opening = false
                cameraId = null
                sink.onError(e.message ?: "camera")
            }
            return
        }
        createSession(chars, streamSize)
    }

    private fun pickSize(sizes: Array<Size>?, w: Int, h: Int, aspect: Float = w.toFloat() / h): Size {
        val all = sizes?.toList().orEmpty()
        if (all.isEmpty()) return Size(w, h)
        all.firstOrNull { it.width == w && it.height == h }?.let { return it }
        val sameAspect = all.filter { abs(it.width.toFloat() / it.height - aspect) < 0.02f }
        val pool = sameAspect.ifEmpty { all }
        return pool.filter { it.width <= w && it.height <= h }.maxByOrNull { it.width * it.height }
            ?: pool.minByOrNull { it.width * it.height }!!
    }

    private fun createSession(chars: CameraCharacteristics, streamSize: Size) {
        val cam = device ?: return
        val targets = mutableListOf<Surface>()
        val hasPreview = previewReady()
        if (hasPreview) targets.add(previewHolder!!.surface)
        if (streaming) {
            if (!startEncoder(streamSize, chars)) return
            targets.add(encoderSurface!!)
        }
        sessionHasPreview = hasPreview
        if (targets.isEmpty()) return
        val gen = generation
        val ts = chars.get(CameraCharacteristics.SENSOR_INFO_TIMESTAMP_SOURCE)
        clockOffsetNs = if (ts == CameraCharacteristics.SENSOR_INFO_TIMESTAMP_SOURCE_REALTIME)
            SystemClock.elapsedRealtimeNanos() - System.nanoTime() else 0L
        try {
            @Suppress("DEPRECATION")
            cam.createCaptureSession(targets, object : CameraCaptureSession.StateCallback() {
                override fun onConfigured(s: CameraCaptureSession) {
                    if (gen != generation) {
                        s.close()
                        return
                    }
                    session = s
                    updateRequest()
                    sink.onCameraInfo("${streamSize.width}×${streamSize.height}")
                }

                override fun onConfigureFailed(s: CameraCaptureSession) {
                    sink.onError(context.getString(R.string.error_session))
                }
            }, handler)
        } catch (e: Exception) {
            sink.onError(e.message ?: "session")
        }
    }

    private fun startEncoder(size: Size, chars: CameraCharacteristics): Boolean {
        stopEncoder()
        val mime = if (config.hevc) MediaFormat.MIMETYPE_VIDEO_HEVC else MediaFormat.MIMETYPE_VIDEO_AVC
        return try {
            val codec = MediaCodec.createEncoderByType(mime)
            val format = MediaFormat.createVideoFormat(mime, size.width, size.height).apply {
                setInteger(MediaFormat.KEY_COLOR_FORMAT, MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface)
                setInteger(MediaFormat.KEY_BIT_RATE, config.bitrate)
                setInteger(MediaFormat.KEY_FRAME_RATE, config.fps)
                setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, 1)
                setInteger(MediaFormat.KEY_PRIORITY, 0)
                val caps = codec.codecInfo.getCapabilitiesForType(mime)
                if (caps.encoderCapabilities.isBitrateModeSupported(MediaCodecInfo.EncoderCapabilities.BITRATE_MODE_CBR))
                    setInteger(MediaFormat.KEY_BITRATE_MODE, MediaCodecInfo.EncoderCapabilities.BITRATE_MODE_CBR)
                if (!config.hevc && caps.profileLevels.any { it.profile == MediaCodecInfo.CodecProfileLevel.AVCProfileHigh })
                    setInteger(MediaFormat.KEY_PROFILE, MediaCodecInfo.CodecProfileLevel.AVCProfileHigh)
                if (Build.VERSION.SDK_INT >= 30) setInteger(MediaFormat.KEY_LATENCY, 1)
            }
            val gen = generation
            val hevc = config.hevc
            codec.setCallback(object : MediaCodec.Callback() {
                override fun onInputBufferAvailable(c: MediaCodec, index: Int) {}

                override fun onOutputBufferAvailable(c: MediaCodec, index: Int, info: MediaCodec.BufferInfo) {
                    if (gen != generation) return
                    try {
                        val buf = c.getOutputBuffer(index)
                        if (buf != null && info.size > 0) {
                            buf.position(info.offset)
                            buf.limit(info.offset + info.size)
                            val data = ByteArray(info.size)
                            buf.get(data)
                            if (info.flags and MediaCodec.BUFFER_FLAG_CODEC_CONFIG != 0) {
                                sink.onCodecConfig(hevc, size.width, size.height, data)
                            } else {
                                val pts = info.presentationTimeUs - clockOffsetNs / 1000
                                sink.onFrame(pts, info.flags and MediaCodec.BUFFER_FLAG_KEY_FRAME != 0, data)
                            }
                        }
                        c.releaseOutputBuffer(index, false)
                    } catch (_: IllegalStateException) {
                    }
                }

                override fun onError(c: MediaCodec, e: MediaCodec.CodecException) {
                    Log.w(TAG, "encoder", e)
                    if (gen == generation) sink.onError(context.getString(R.string.error_encoder))
                }

                override fun onOutputFormatChanged(c: MediaCodec, format: MediaFormat) {
                    /* Some encoders give SPS/PPS only here */
                    if (gen != generation) return
                    val parts = listOf("csd-0", "csd-1", "csd-2").mapNotNull { k ->
                        format.getByteBuffer(k)?.let { b -> ByteArray(b.remaining()).also { b.duplicate().get(it) } }
                    }
                    if (parts.isNotEmpty()) {
                        val all = parts.fold(ByteArray(0)) { a, b -> a + b }
                        sink.onCodecConfig(hevc, size.width, size.height, all)
                    }
                }
            }, handler)
            codec.configure(format, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE)
            encoderSurface = codec.createInputSurface()
            codec.start()
            encoder = codec
            encoderSize = size
            encoderHevc = hevc
            true
        } catch (e: Exception) {
            Log.w(TAG, "encoder start", e)
            stopEncoder()
            sink.onError(context.getString(R.string.error_encoder))
            false
        }
    }

    private fun updateRequest() {
        val s = session ?: return
        val cam = device ?: return
        val id = cameraId ?: return
        val chars = manager.getCameraCharacteristics(id)
        try {
            val b = cam.createCaptureRequest(CameraDevice.TEMPLATE_RECORD)
            if (sessionHasPreview && previewReady()) b.addTarget(previewHolder!!.surface)
            encoderSurface?.let { b.addTarget(it) }
            b.set(CaptureRequest.CONTROL_MODE, CaptureRequest.CONTROL_MODE_AUTO)
            chars.get(CameraCharacteristics.CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES)?.let { ranges ->
                val exact = ranges.filter { it.upper == config.fps }.maxByOrNull { it.lower }
                val best = exact ?: ranges.minByOrNull { abs(it.upper - config.fps) * 100 - it.lower }
                if (best != null) b.set(CaptureRequest.CONTROL_AE_TARGET_FPS_RANGE, best)
            }
            val afModes = chars.get(CameraCharacteristics.CONTROL_AF_AVAILABLE_MODES) ?: intArrayOf()
            val minFocus = chars.get(CameraCharacteristics.LENS_INFO_MINIMUM_FOCUS_DISTANCE) ?: 0f
            if (config.focusInfinity && minFocus > 0f) {
                b.set(CaptureRequest.CONTROL_AF_MODE, CaptureRequest.CONTROL_AF_MODE_OFF)
                b.set(CaptureRequest.LENS_FOCUS_DISTANCE, 0f)
            } else if (CaptureRequest.CONTROL_AF_MODE_CONTINUOUS_VIDEO in afModes) {
                b.set(CaptureRequest.CONTROL_AF_MODE, CaptureRequest.CONTROL_AF_MODE_CONTINUOUS_VIDEO)
            }
            val flash = chars.get(CameraCharacteristics.FLASH_INFO_AVAILABLE) == true
            b.set(
                CaptureRequest.FLASH_MODE,
                if (config.torch && flash) CaptureRequest.FLASH_MODE_TORCH else CaptureRequest.FLASH_MODE_OFF
            )
            val stabModes = chars.get(CameraCharacteristics.CONTROL_AVAILABLE_VIDEO_STABILIZATION_MODES) ?: intArrayOf()
            if (CaptureRequest.CONTROL_VIDEO_STABILIZATION_MODE_ON in stabModes) {
                b.set(
                    CaptureRequest.CONTROL_VIDEO_STABILIZATION_MODE,
                    if (config.stabilize) CaptureRequest.CONTROL_VIDEO_STABILIZATION_MODE_ON
                    else CaptureRequest.CONTROL_VIDEO_STABILIZATION_MODE_OFF
                )
            }
            val range = zoomRange(chars)
            val zoom = config.zoom.toFloat().coerceIn(range.lower, range.upper)
            if (Build.VERSION.SDK_INT >= 30 && chars.get(CameraCharacteristics.CONTROL_ZOOM_RATIO_RANGE) != null) {
                b.set(CaptureRequest.CONTROL_ZOOM_RATIO, zoom)
            } else if (zoom > 1f) {
                val active = chars.get(CameraCharacteristics.SENSOR_INFO_ACTIVE_ARRAY_SIZE)
                if (active != null) {
                    val w = (active.width() / zoom).toInt()
                    val h = (active.height() / zoom).toInt()
                    val l = (active.width() - w) / 2
                    val t = (active.height() - h) / 2
                    b.set(CaptureRequest.SCALER_CROP_REGION, Rect(l, t, l + w, t + h))
                }
            }
            s.setRepeatingRequest(b.build(), null, handler)
        } catch (e: Exception) {
            Log.w(TAG, "request", e)
        }
    }

    @Volatile private var sensorOrientation = 90
    @Volatile private var frontFacing = false

    /** Clockwise turns of the sensor picture so it shows upright. */
    fun streamTurns(): Int {
        val sensor = sensorOrientation
        val front = frontFacing
        val dev = deviceOrientation
        val deg = if (front) (sensor - dev + 360) % 360 else (sensor + dev) % 360
        return (deg / 90) % 4
    }

    fun isStreaming() = streaming && encoder != null

    fun currentSize() = encoderSize

    companion object {
        private const val TAG = "DragonCam"
        fun clamp(v: Int, lo: Int, hi: Int) = max(lo, min(hi, v))
    }
}
