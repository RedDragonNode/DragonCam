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

import java.io.BufferedOutputStream
import java.io.DataInputStream
import java.io.DataOutputStream
import java.net.InetSocketAddress
import java.net.Socket
import java.util.concurrent.LinkedBlockingDeque
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicLong

/** One TCP connection to a DragonCam source. */
class Connection(private val listener: Listener) {
    interface Listener {
        fun onWelcome(json: String)
        fun onConfig(config: StreamConfig)
        fun onKeyframeRequest()
        fun onClosed()
    }

    private class Packet(val type: Int, val data: ByteArray, val video: Boolean = false)

    private var socket: Socket? = null
    private val queue = LinkedBlockingDeque<Packet>()
    private val queuedBytes = AtomicLong(0)
    private val open = AtomicBoolean(false)
    @Volatile private var dropUntilKey = false
    @Volatile var maxQueueBytes = 3L * 1024 * 1024
    @Volatile var host: String = ""
        private set

    /** Tries each host in turn. Blocking. */
    fun connect(target: Target): Boolean {
        for (h in target.hosts.distinct()) {
            val s = Socket()
            try {
                s.tcpNoDelay = true
                s.sendBufferSize = 1 shl 20
                s.connect(InetSocketAddress(h, target.port), if (h == "127.0.0.1") 500 else 2000)
                s.soTimeout = 6000
                socket = s
                host = h
                open.set(true)
                Thread({ writer(s) }, "dragoncam-send").start()
                Thread({ reader(s) }, "dragoncam-recv").start()
                return true
            } catch (_: Exception) {
                try {
                    s.close()
                } catch (_: Exception) {
                }
            }
        }
        return false
    }

    val isOpen: Boolean get() = open.get()

    fun close() {
        if (open.getAndSet(false)) {
            try {
                socket?.close()
            } catch (_: Exception) {
            }
            queue.clear()
            queue.offer(Packet(-1, ByteArray(0)))
            listener.onClosed()
        }
    }

    fun send(type: Int, data: ByteArray) {
        if (!open.get()) return
        queuedBytes.addAndGet(data.size.toLong())
        queue.offer(Packet(type, data))
    }

    /** Returns false if the frame was dropped because the network is too slow. */
    fun sendVideo(data: ByteArray, key: Boolean): Boolean {
        if (!open.get()) return false
        if (key) {
            dropUntilKey = false
        } else if (dropUntilKey || queuedBytes.get() > maxQueueBytes) {
            if (!dropUntilKey) {
                dropUntilKey = true
                listener.onKeyframeRequest()
            }
            return false
        }
        queuedBytes.addAndGet(data.size.toLong())
        queue.offer(Packet(Protocol.VIDEO, data, true))
        return true
    }

    private fun writer(s: Socket) {
        try {
            val out = DataOutputStream(BufferedOutputStream(s.getOutputStream(), 256 * 1024))
            while (open.get()) {
                val p = queue.poll(500, TimeUnit.MILLISECONDS) ?: continue
                if (p.type < 0) break
                out.writeByte(p.type)
                out.writeInt(p.data.size)
                out.write(p.data)
                queuedBytes.addAndGet(-p.data.size.toLong())
                if (queue.isEmpty()) out.flush()
            }
        } catch (e: Exception) {
            if (open.get()) android.util.Log.w("DragonCam", "send ended", e)
        }
        close()
    }

    private fun reader(s: Socket) {
        try {
            val inp = DataInputStream(s.getInputStream().buffered())
            while (open.get()) {
                val type = inp.readUnsignedByte()
                val len = inp.readInt()
                if (len < 0 || len > 4 * 1024 * 1024) break
                val data = ByteArray(len)
                inp.readFully(data)
                when (type) {
                    Protocol.WELCOME -> listener.onWelcome(String(data))
                    Protocol.CONFIG -> listener.onConfig(StreamConfig.parse(String(data)))
                    Protocol.PING -> {
                        queuedBytes.addAndGet(data.size.toLong())
                        queue.offerFirst(Packet(Protocol.PONG, data))
                    }
                    Protocol.KEYFRAME -> listener.onKeyframeRequest()
                }
            }
        } catch (e: Exception) {
            if (open.get()) android.util.Log.w("DragonCam", "receive ended", e)
        }
        close()
    }
}
