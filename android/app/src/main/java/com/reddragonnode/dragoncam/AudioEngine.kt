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
import android.media.AudioFormat
import android.media.AudioRecord
import android.media.AudioTimestamp
import android.media.MediaRecorder
import android.util.Log

/** Microphone as 48 kHz 16-bit PCM in 10 ms pieces, timed on System.nanoTime. */
class AudioEngine(private val sink: (ptsUs: Long, pcm: ByteArray) -> Unit) {
    @Volatile private var running = false
    private var thread: Thread? = null
    var channels = 1
        private set

    @SuppressLint("MissingPermission")
    fun start(stereo: Boolean): Boolean {
        stop()
        channels = if (stereo) 2 else 1
        val rate = RATE
        val chanMask = if (stereo) AudioFormat.CHANNEL_IN_STEREO else AudioFormat.CHANNEL_IN_MONO
        val minBuf = AudioRecord.getMinBufferSize(rate, chanMask, AudioFormat.ENCODING_PCM_16BIT)
        if (minBuf <= 0) return false
        val rec = try {
            AudioRecord(MediaRecorder.AudioSource.CAMCORDER, rate, chanMask, AudioFormat.ENCODING_PCM_16BIT, maxOf(minBuf, rate / 5 * 2 * channels))
        } catch (e: Exception) {
            Log.w("DragonCam", "audio", e)
            return false
        }
        if (rec.state != AudioRecord.STATE_INITIALIZED) {
            rec.release()
            return false
        }
        running = true
        val ch = channels
        thread = Thread({
            val frames = rate / 100
            val bytes = frames * 2 * ch
            var total = 0L
            val ts = AudioTimestamp()
            try {
                rec.startRecording()
                while (running) {
                    val buf = ByteArray(bytes)
                    var got = 0
                    while (got < bytes && running) {
                        val n = rec.read(buf, got, bytes - got)
                        if (n <= 0) break
                        got += n
                    }
                    if (got < bytes) break
                    /* Time of the first sample of this piece */
                    val ptsNs = if (rec.getTimestamp(ts, AudioTimestamp.TIMEBASE_MONOTONIC) == AudioRecord.SUCCESS) {
                        ts.nanoTime + (total - ts.framePosition) * 1_000_000_000L / rate
                    } else {
                        System.nanoTime() - frames * 1_000_000_000L / rate
                    }
                    total += frames
                    sink(ptsNs / 1000, buf)
                }
            } catch (e: Exception) {
                Log.w("DragonCam", "audio loop", e)
            } finally {
                try {
                    rec.stop()
                } catch (_: Exception) {
                }
                rec.release()
            }
        }, "dragoncam-audio")
        thread!!.start()
        return true
    }

    fun stop() {
        running = false
        thread?.join(500)
        thread = null
    }

    val isRunning get() = running

    companion object {
        const val RATE = 48000
    }
}
