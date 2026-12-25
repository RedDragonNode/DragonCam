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

import android.Manifest
import android.app.Activity
import android.app.AlertDialog
import android.content.Intent
import android.content.pm.PackageManager
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.net.Uri
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.text.SpannableString
import android.text.Spanned
import android.text.style.ForegroundColorSpan
import android.util.TypedValue
import android.view.Gravity
import android.view.ViewGroup
import android.widget.Button
import android.widget.CheckBox
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import com.google.zxing.integration.android.IntentIntegrator

class MainActivity : Activity() {
    private lateinit var list: LinearLayout
    private lateinit var hint: TextView
    private val main = Handler(Looper.getMainLooper())
    @Volatile private var searching = false
    private var visible = false

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.statusBarColor = BG
        window.navigationBarColor = BG

        val column = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(22), dp(36), dp(22), dp(22))
        }
        val title = SpannableString("DragonCam").apply {
            setSpan(ForegroundColorSpan(RED), 6, 9, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE)
        }
        column.addView(text(title, 34f, Color.WHITE, bold = true))
        column.addView(text(getString(R.string.main_subtitle), 15f, 0xB3FFFFFF.toInt()).apply { setPadding(0, 0, 0, dp(18)) })

        column.addView(text(getString(R.string.main_found), 13f, 0x99FFFFFF.toInt(), bold = true))
        list = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        column.addView(list)
        hint = text(getString(R.string.main_searching), 14f, 0xB3FFFFFF.toInt()).apply { setPadding(0, dp(8), 0, dp(8)) }
        column.addView(hint)

        val actions = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL; setPadding(0, dp(14), 0, dp(6)) }
        actions.addView(pill(getString(R.string.main_scan), RED) { scan() }, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f).apply { marginEnd = dp(8) })
        actions.addView(pill(getString(R.string.main_manual), 0x33FFFFFF) { manual() }, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f).apply { marginStart = dp(8) })
        column.addView(actions)

        column.addView(CheckBox(this).apply {
            text = getString(R.string.main_auto)
            setTextColor(0xCCFFFFFF.toInt())
            isChecked = Prefs.autoConnect(this@MainActivity)
            setOnCheckedChangeListener { _, on -> Prefs.setAutoConnect(this@MainActivity, on) }
        })

        column.addView(text(getString(R.string.main_help), 13f, 0x99FFFFFF.toInt()).apply { setPadding(0, dp(18), 0, dp(18)) })

        val footer = text(getString(R.string.footer, BuildConfig.VERSION_NAME), 11f, 0x80FFFFFF.toInt()).apply {
            gravity = Gravity.CENTER
            setOnClickListener { startActivity(Intent(Intent.ACTION_VIEW, Uri.parse(SOURCE_URL))) }
        }
        column.addView(footer, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT))

        val scroll = ScrollView(this).apply {
            setBackgroundColor(BG)
            addView(column)
        }
        setContentView(scroll)

        askPermissions()
        handleLink(intent)
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        handleLink(intent)
    }

    /** dragoncam:// link from the phone's own camera app */
    private fun handleLink(intent: Intent?) {
        val data = intent?.dataString ?: return
        Target.fromUri(data)?.let { connect(it) }
    }

    override fun onResume() {
        super.onResume()
        visible = true
        searchLoop()
    }

    override fun onPause() {
        super.onPause()
        visible = false
    }

    private fun askPermissions() {
        val missing = listOf(Manifest.permission.CAMERA, Manifest.permission.RECORD_AUDIO)
            .filter { checkSelfPermission(it) != PackageManager.PERMISSION_GRANTED }
        if (missing.isNotEmpty()) requestPermissions(missing.toTypedArray(), 1)
    }

    private fun searchLoop() {
        if (!visible || searching) return
        searching = true
        Thread {
            val found = try {
                Discovery.search(this)
            } catch (_: Exception) {
                emptyList()
            }
            main.post {
                searching = false
                show(found)
                if (visible) main.postDelayed({ searchLoop() }, 2500)
            }
        }.start()
    }

    private fun show(found: List<Target>) {
        list.removeAllViews()
        hint.text = getString(if (found.isEmpty()) R.string.main_none else R.string.main_tap)
        for (t in found) {
            val via = if (t.usb) "USB" else getString(R.string.main_wifi, t.hosts.firstOrNull() ?: "")
            val label = "${t.pc} · ${t.source}\n$via" + if (t.busy) " · " + getString(R.string.main_busy) else ""
            list.addView(pill(label, 0x26FFFFFF, left = true) { connect(t) },
                LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply { topMargin = dp(8) })
        }
        /* Back to the last PC by itself, once per app start */
        val last = Prefs.last(this)
        if (last != null && !Prefs.autoConnectDone && Prefs.autoConnect(this)) {
            val match = found.firstOrNull { it.pc == last.pc && it.source == last.source && !it.busy }
            if (match != null) {
                Prefs.autoConnectDone = true
                connect(match)
            }
        }
    }

    private fun connect(t: Target) {
        if (checkSelfPermission(Manifest.permission.CAMERA) != PackageManager.PERMISSION_GRANTED) {
            askPermissions()
            return
        }
        Prefs.autoConnectDone = true
        Prefs.saveLast(this, t)
        /* Also try the other ways to the same PC */
        val hosts = (t.hosts + (Prefs.last(this)?.hosts ?: emptyList())).distinct()
        StreamActivity.start(this, t.copy(hosts = hosts))
    }

    private fun scan() {
        IntentIntegrator(this).apply {
            setDesiredBarcodeFormats(IntentIntegrator.QR_CODE)
            setPrompt(getString(R.string.main_scan_prompt))
            setBeepEnabled(false)
            setOrientationLocked(false)
        }.initiateScan()
    }

    @Deprecated("Deprecated in Java")
    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        val r = IntentIntegrator.parseActivityResult(requestCode, resultCode, data)
        if (r != null) {
            val t = r.contents?.let { Target.fromUri(it) }
            if (t != null) connect(t)
            else if (r.contents != null) AlertDialog.Builder(this).setMessage(R.string.main_bad_qr).setPositiveButton(android.R.string.ok, null).show()
            return
        }
        @Suppress("DEPRECATION")
        super.onActivityResult(requestCode, resultCode, data)
    }

    private fun manual() {
        val input = EditText(this).apply {
            hint = "192.168.1.20:47480"
            setText(Prefs.last(this@MainActivity)?.let { "${it.hosts.firstOrNull() ?: ""}:${it.port}" } ?: "")
        }
        AlertDialog.Builder(this)
            .setTitle(R.string.main_manual)
            .setMessage(R.string.main_manual_text)
            .setView(input)
            .setPositiveButton(R.string.main_connect) { _, _ ->
                val v = input.text.toString().trim()
                val colon = v.lastIndexOf(':')
                val host = if (colon > 0) v.substring(0, colon) else v
                val port = if (colon > 0) v.substring(colon + 1).toIntOrNull() ?: 47480 else 47480
                if (host.isNotEmpty()) connect(Target(host, "", listOf(host), port))
            }
            .setNegativeButton(android.R.string.cancel, null)
            .show()
    }

    private fun text(s: CharSequence, sp: Float, color: Int, bold: Boolean = false) = TextView(this).apply {
        text = s
        setTextSize(TypedValue.COMPLEX_UNIT_SP, sp)
        setTextColor(color)
        if (bold) typeface = Typeface.DEFAULT_BOLD
    }

    private fun pill(label: String, color: Int, left: Boolean = false, onClick: () -> Unit) = Button(this).apply {
        text = label
        isAllCaps = false
        setTextColor(Color.WHITE)
        gravity = if (left) Gravity.START or Gravity.CENTER_VERTICAL else Gravity.CENTER
        background = GradientDrawable().apply { setColor(color); cornerRadius = dp(14).toFloat() }
        setPadding(dp(16), dp(12), dp(16), dp(12))
        stateListAnimator = null
        setOnClickListener { onClick() }
    }

    private fun dp(v: Int) = (v * resources.displayMetrics.density).toInt()

    companion object {
        const val BG = 0xFF140F11.toInt()
        const val RED = 0xFFD92E45.toInt()
        const val SOURCE_URL = "https://github.com/RedDragonNode/DragonCam"
    }
}
