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
import android.net.ConnectivityManager
import android.net.LinkProperties
import org.json.JSONObject
import java.io.BufferedReader
import java.io.InputStreamReader
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.Inet4Address
import java.net.InetAddress
import java.net.InetSocketAddress
import java.net.Socket
import java.net.SocketTimeoutException

/** Finds DragonCam sources: UDP broadcast on the Wi-Fi, TCP on 127.0.0.1 for USB. */
object Discovery {
    private const val QUERY = "DRAGONCAM?1"

    fun search(context: Context, timeoutMs: Int = 1200): List<Target> {
        val found = LinkedHashMap<String, Target>()
        val usb = Thread { searchUsb()?.forEach { synchronized(found) { found.putIfAbsent(it.key + "#usb", it) } } }
        usb.start()
        try {
            searchWifi(context, timeoutMs).forEach { synchronized(found) { found[it.key + "#" + it.hosts[0]] = it } }
        } catch (_: Exception) {
        }
        usb.join(timeoutMs.toLong() + 500)
        synchronized(found) {
            /* USB first: it is the faster, steadier link */
            return found.values.sortedWith(compareBy({ !it.usb }, { it.pc }, { it.source }))
        }
    }

    private fun parse(text: String, host: String, usb: Boolean): List<Target> {
        val j = JSONObject(text)
        if (j.optInt("dragoncam", 0) < 1) return emptyList()
        val pc = j.optString("pc", host)
        val list = j.optJSONArray("sources") ?: return emptyList()
        return (0 until list.length()).map {
            val s = list.getJSONObject(it)
            Target(pc, s.optString("name"), listOf(host), s.optInt("port"), usb, s.optBoolean("busy"))
        }
    }

    private fun searchUsb(): List<Target>? = try {
        Socket().use { s ->
            s.connect(InetSocketAddress("127.0.0.1", Protocol.DISCOVERY_PORT), 400)
            s.soTimeout = 1000
            s.getOutputStream().write("$QUERY\n".toByteArray())
            val line = BufferedReader(InputStreamReader(s.getInputStream())).readLine()
            if (line == null) null else parse(line, "127.0.0.1", true)
        }
    } catch (_: Exception) {
        null
    }

    private fun broadcastAddresses(context: Context): List<InetAddress> {
        val result = mutableListOf<InetAddress>(InetAddress.getByName("255.255.255.255"))
        val cm = context.getSystemService(ConnectivityManager::class.java)
        for (net in cm.allNetworks) {
            val lp: LinkProperties = cm.getLinkProperties(net) ?: continue
            for (la in lp.linkAddresses) {
                val a = la.address as? Inet4Address ?: continue
                if (a.isLoopbackAddress) continue
                val prefix = la.prefixLength
                val ip = a.address
                val v = ((ip[0].toInt() and 255) shl 24) or ((ip[1].toInt() and 255) shl 16) or
                    ((ip[2].toInt() and 255) shl 8) or (ip[3].toInt() and 255)
                val mask = if (prefix == 0) 0 else (-1 shl (32 - prefix))
                val b = v or mask.inv()
                result.add(InetAddress.getByAddress(byteArrayOf((b ushr 24).toByte(), (b ushr 16).toByte(), (b ushr 8).toByte(), b.toByte())))
            }
        }
        return result.distinct()
    }

    private fun searchWifi(context: Context, timeoutMs: Int): List<Target> {
        val result = mutableListOf<Target>()
        DatagramSocket().use { sock ->
            sock.broadcast = true
            sock.soTimeout = 200
            val query = QUERY.toByteArray()
            val end = System.currentTimeMillis() + timeoutMs
            var nextSend = 0L
            val buf = ByteArray(65536)
            while (System.currentTimeMillis() < end) {
                if (System.currentTimeMillis() >= nextSend) {
                    for (addr in broadcastAddresses(context)) {
                        try {
                            sock.send(DatagramPacket(query, query.size, addr, Protocol.DISCOVERY_PORT))
                        } catch (_: Exception) {
                        }
                    }
                    nextSend = System.currentTimeMillis() + 400
                }
                try {
                    val p = DatagramPacket(buf, buf.size)
                    sock.receive(p)
                    val host = p.address.hostAddress ?: continue
                    if (host == "127.0.0.1") continue
                    val list = parse(String(p.data, 0, p.length), host, false)
                    for (t in list) if (result.none { it.key == t.key && it.hosts == t.hosts }) result.add(t)
                } catch (_: SocketTimeoutException) {
                } catch (_: Exception) {
                }
            }
        }
        return result
    }
}
