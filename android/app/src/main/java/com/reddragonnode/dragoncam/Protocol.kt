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

import org.json.JSONObject

/** DragonCam protocol version 1, see docs/protocol.md in the plugin repo. */
object Protocol {
    const val VERSION = 1
    const val DISCOVERY_PORT = 47479

    const val HELLO = 0x01
    const val VIDEO_CONFIG = 0x02
    const val VIDEO = 0x03
    const val AUDIO_CONFIG = 0x04
    const val AUDIO = 0x05
    const val STATUS = 0x06
    const val PONG = 0x07

    const val WELCOME = 0x81
    const val CONFIG = 0x82
    const val PING = 0x83
    const val KEYFRAME = 0x84
}

/** What OBS asks for (CONFIG message). */
data class StreamConfig(
    val camera: String = "",
    val width: Int = 1920,
    val height: Int = 1080,
    val fps: Int = 30,
    val bitrate: Int = 12_000_000,
    val hevc: Boolean = false,
    val audio: Boolean = true,
    val stereo: Boolean = false,
    val torch: Boolean = false,
    val zoom: Double = 1.0,
    val focusInfinity: Boolean = false,
    val stabilize: Boolean = false,
    val paused: Boolean = false,
) {
    /** Changes that need a new camera session and encoder. */
    fun needsRestart(o: StreamConfig?): Boolean =
        o == null || camera != o.camera || width != o.width || height != o.height ||
            fps != o.fps || hevc != o.hevc || paused != o.paused

    companion object {
        fun parse(json: String): StreamConfig {
            val j = JSONObject(json)
            return StreamConfig(
                camera = j.optString("camera", ""),
                width = j.optInt("width", 1920),
                height = j.optInt("height", 1080),
                fps = j.optInt("fps", 30),
                bitrate = j.optInt("bitrate", 12_000_000),
                hevc = j.optString("codec", "h264") == "hevc",
                audio = j.optBoolean("audio", true),
                stereo = j.optBoolean("stereo", false),
                torch = j.optBoolean("torch", false),
                zoom = j.optDouble("zoom", 1.0),
                focusInfinity = j.optString("focus", "auto") == "infinity",
                stabilize = j.optBoolean("stabilize", false),
                paused = j.optBoolean("paused", false),
            )
        }
    }
}

/** One DragonCam source in OBS, found on the network or from a QR code. */
data class Target(
    val pc: String,
    val source: String,
    val hosts: List<String>,
    val port: Int,
    val usb: Boolean = false,
    val busy: Boolean = false,
) {
    val key: String get() = "$pc/$source"

    companion object {
        /** dragoncam://host1,host2:port/source?pc=NAME */
        fun fromUri(text: String): Target? {
            if (!text.startsWith("dragoncam://")) return null
            return try {
                val rest = text.removePrefix("dragoncam://")
                val slash = rest.indexOf('/')
                val hostPort = if (slash >= 0) rest.substring(0, slash) else rest
                val colon = hostPort.lastIndexOf(':')
                val hosts = hostPort.substring(0, colon).split(',').filter { it.isNotBlank() }
                val port = hostPort.substring(colon + 1).toInt()
                var source = ""
                var pc = ""
                if (slash >= 0) {
                    val pathQuery = rest.substring(slash + 1)
                    val q = pathQuery.indexOf('?')
                    source = java.net.URLDecoder.decode(if (q >= 0) pathQuery.substring(0, q) else pathQuery, "UTF-8")
                    if (q >= 0) {
                        for (pair in pathQuery.substring(q + 1).split('&')) {
                            val kv = pair.split('=', limit = 2)
                            if (kv.size == 2 && kv[0] == "pc") pc = java.net.URLDecoder.decode(kv[1], "UTF-8")
                        }
                    }
                }
                Target(pc, source, hosts + "127.0.0.1", port)
            } catch (e: Exception) {
                null
            }
        }
    }
}
