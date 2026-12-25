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

object Prefs {
    private fun prefs(c: Context) = c.getSharedPreferences("dragoncam", Context.MODE_PRIVATE)

    fun saveLast(c: Context, t: Target) {
        prefs(c).edit()
            .putString("pc", t.pc)
            .putString("source", t.source)
            .putString("hosts", t.hosts.joinToString(","))
            .putInt("port", t.port)
            .apply()
    }

    fun last(c: Context): Target? {
        val p = prefs(c)
        val port = p.getInt("port", 0)
        if (port == 0) return null
        return Target(
            p.getString("pc", "") ?: "",
            p.getString("source", "") ?: "",
            (p.getString("hosts", "") ?: "").split(',').filter { it.isNotBlank() },
            port,
        )
    }

    var autoConnectDone = false

    fun autoConnect(c: Context) = prefs(c).getBoolean("auto", true)
    fun setAutoConnect(c: Context, on: Boolean) = prefs(c).edit().putBoolean("auto", on).apply()
}
