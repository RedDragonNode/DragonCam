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

import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.os.BatteryManager
import android.os.Build
import android.os.Handler
import android.os.HandlerThread
import android.provider.Settings
import android.util.Size
import android.view.SurfaceHolder
import org.json.JSONObject
import java.nio.ByteBuffer

/** Keeps the connection to OBS alive and feeds it camera and microphone. */
class StreamEngine(private val context: Context, initial: Target, private val ui: Ui) :
    Connection.Listener, CameraEngine.Sink {

    interface Ui {
        fun onState(state: State)
        fun onPreviewSize(size: Size)
    }

    data class State(
        val connected: Boolean,
        val target: Target,
        val via: String = "",
        val streaming: Boolean = false,
        val size: String = "",
        val fps: Int = 0,
        val kbps: Int = 0,
        val dropped: Int = 0,
        val paused: Boolean = false,
        val error: String = "",
    )

    private val thread = HandlerThread("dragoncam-engine").apply { start() }
    private val handler = Handler(thread.looper)
    private val camera = CameraEngine(context, handler, this)
    private val audio = AudioEngine { pts, pcm -> sendAudio(pts, pcm) }

    @Volatile private var target = initial
    @Volatile private var conn: Connection? = null
    @Volatile private var running = false
    private var config = StreamConfig()
    private var loop: Thread? = null

    /* Statistics (engine thread and encoder callbacks) */
    @Volatile private var frames = 0
    @Volatile private var bytes = 0L
    @Volatile private var dropped = 0
    @Volatile private var lastError = ""
    @Volatile private var sizeText = ""

    fun start() {
        running = true
        handler.post { camera.apply(config, false) }
        loop = Thread({ connectLoop() }, "dragoncam-connect").apply { start() }
    }

    fun stop() {
        running = false
        conn?.close()
        loop?.interrupt()
        audio.stop()
        handler.post { camera.release() }
        thread.quitSafely()
    }

    fun setPreview(holder: SurfaceHolder?, width: Int, height: Int) {
        handler.post { camera.setPreview(holder, width, height) }
    }

    fun setOrientation(degrees: Int) {
        camera.deviceOrientation = degrees
    }

    private fun connectLoop() {
        var failures = 0
        var lastStatus = 0L
        var lastStats = System.currentTimeMillis()
        while (running) {
            val c = conn
            if (c == null || !c.isOpen) {
                publish(false)
                val next = Connection(this)
                if (next.connect(target)) {
                    failures = 0
                    conn = next
                    sendHello(next)
                    publish(true)
                } else {
                    failures++
                    /* The PC may have a new address: search again */
                    if (failures % 3 == 0) {
                        val again = Discovery.search(context, 1000)
                            .filter { it.pc == target.pc && it.source == target.source }
                        if (again.isNotEmpty()) {
                            target = target.copy(hosts = (again.flatMap { it.hosts } + target.hosts).distinct(), port = again[0].port)
                        }
                    }
                    sleep(1500)
                }
                continue
            }
            val now = System.currentTimeMillis()
            if (now - lastStatus > 2000) {
                lastStatus = now
                sendStatus(c)
            }
            if (now - lastStats >= 1000) {
                publish(true, (now - lastStats))
                lastStats = now
            }
            sleep(250)
        }
    }

    private fun sleep(ms: Long) {
        try {
            Thread.sleep(ms)
        } catch (_: InterruptedException) {
        }
    }

    private fun publish(connected: Boolean, intervalMs: Long = 0) {
        val c = conn
        val f = frames
        val b = bytes
        if (intervalMs > 0) {
            frames = 0
            bytes = 0
        }
        val fps = if (intervalMs > 0) (f * 1000 / intervalMs).toInt() else 0
        val kbps = if (intervalMs > 0) (b * 8 / intervalMs).toInt() else 0
        ui.onState(
            State(
                connected = connected && c?.isOpen == true,
                target = target,
                via = if (c?.host == "127.0.0.1") "USB" else c?.host ?: "",
                streaming = camera.isStreaming(),
                size = sizeText,
                fps = fps,
                kbps = kbps,
                dropped = dropped,
                paused = config.paused,
                error = lastError,
            )
        )
    }

    private fun deviceName(): String {
        val name = try {
            Settings.Global.getString(context.contentResolver, Settings.Global.DEVICE_NAME)
        } catch (_: Exception) {
            null
        }
        if (!name.isNullOrBlank()) return name
        val maker = Build.MANUFACTURER.replaceFirstChar { it.uppercase() }
        return if (Build.MODEL.startsWith(maker, true)) Build.MODEL else "$maker ${Build.MODEL}"
    }

    private fun sendHello(c: Connection) {
        handler.post {
            val j = JSONObject()
                .put("proto", Protocol.VERSION)
                .put("device", deviceName())
                .put("app", BuildConfig.VERSION_NAME)
                .put("hevc", true)
                .put("cameras", camera.cameraList())
            c.send(Protocol.HELLO, j.toString().toByteArray())
        }
    }

    private fun sendStatus(c: Connection) {
        val battery = context.registerReceiver(null, IntentFilter(Intent.ACTION_BATTERY_CHANGED))
        val j = JSONObject()
        if (battery != null) {
            val level = battery.getIntExtra(BatteryManager.EXTRA_LEVEL, -1)
            val scale = battery.getIntExtra(BatteryManager.EXTRA_SCALE, 100)
            if (level >= 0) j.put("battery", level * 100 / maxOf(scale, 1))
            val plugged = battery.getIntExtra(BatteryManager.EXTRA_PLUGGED, 0)
            j.put("charging", plugged != 0)
            val temp = battery.getIntExtra(BatteryManager.EXTRA_TEMPERATURE, Int.MIN_VALUE)
            if (temp != Int.MIN_VALUE) j.put("temp", temp / 10.0)
        }
        j.put("camera", config.camera)
        j.put("zoom", config.zoom)
        j.put("torch", config.torch)
        c.send(Protocol.STATUS, j.toString().toByteArray())
    }

    private fun sendAudio(ptsUs: Long, pcm: ByteArray) {
        val c = conn ?: return
        val buf = ByteBuffer.allocate(8 + pcm.size)
        buf.putLong(ptsUs)
        buf.put(pcm)
        c.send(Protocol.AUDIO, buf.array())
    }

    /* -------------------------------------------------- Connection.Listener */

    override fun onWelcome(json: String) {
        try {
            val j = JSONObject(json)
            val pc = j.optString("pc", target.pc)
            val source = j.optString("source", target.source)
            target = target.copy(pc = pc, source = source)
            Prefs.saveLast(context, target)
        } catch (_: Exception) {
        }
    }

    override fun onConfig(config: StreamConfig) {
        handler.post {
            this.config = config
            lastError = ""
            conn?.maxQueueBytes = maxOf(512L * 1024, config.bitrate / 8L * 6 / 10)
            camera.apply(config, true)
            val wantAudio = config.audio && !config.paused
            if (wantAudio && (!audio.isRunning || audio.channels != (if (config.stereo) 2 else 1))) {
                if (audio.start(config.stereo)) {
                    val b = ByteBuffer.allocate(5)
                    b.putInt(AudioEngine.RATE)
                    b.put(audio.channels.toByte())
                    conn?.send(Protocol.AUDIO_CONFIG, b.array())
                }
            } else if (!wantAudio) {
                audio.stop()
            }
        }
    }

    override fun onKeyframeRequest() {
        handler.post { camera.requestKeyframe() }
    }

    override fun onClosed() {
        handler.post {
            audio.stop()
            if (running) camera.apply(config.copy(paused = false), false)
            sizeText = ""
        }
        publish(false)
    }

    /* -------------------------------------------------- CameraEngine.Sink */

    override fun onPreviewSize(size: Size) = ui.onPreviewSize(size)

    override fun onCodecConfig(hevc: Boolean, width: Int, height: Int, csd: ByteArray) {
        val b = ByteBuffer.allocate(5 + csd.size)
        b.put(if (hevc) 1 else 0)
        b.putShort(width.toShort())
        b.putShort(height.toShort())
        b.put(csd)
        conn?.send(Protocol.VIDEO_CONFIG, b.array())
    }

    override fun onFrame(ptsUs: Long, key: Boolean, data: ByteArray) {
        val c = conn ?: return
        val flags = (if (key) 1 else 0) or (camera.streamTurns() shl 1)
        val b = ByteBuffer.allocate(9 + data.size)
        b.putLong(ptsUs)
        b.put(flags.toByte())
        b.put(data)
        if (c.sendVideo(b.array(), key)) {
            frames++
            bytes += data.size
        } else {
            dropped++
        }
    }

    override fun onCameraInfo(text: String) {
        sizeText = text
    }

    override fun onError(message: String) {
        lastError = message
        publish(conn?.isOpen == true)
    }
}
