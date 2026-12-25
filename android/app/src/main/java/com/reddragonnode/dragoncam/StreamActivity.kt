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

import android.app.Activity
import android.content.Context
import android.content.Intent
import android.graphics.Color
import android.graphics.drawable.GradientDrawable
import android.os.Bundle
import android.util.Size
import android.util.TypedValue
import android.view.Gravity
import android.view.OrientationEventListener
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.View
import android.view.ViewGroup
import android.view.WindowInsets
import android.view.WindowInsetsController
import android.view.WindowManager
import android.widget.Button
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.TextView

/** Full-screen camera preview while the phone sends to OBS. */
class StreamActivity : Activity(), StreamEngine.Ui {
    private lateinit var engine: StreamEngine
    private lateinit var preview: AspectSurfaceView
    private lateinit var status: TextView
    private lateinit var dim: View
    private var orientation: OrientationEventListener? = null

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        val target = Target(
            intent.getStringExtra(EXTRA_PC) ?: "",
            intent.getStringExtra(EXTRA_SOURCE) ?: "",
            intent.getStringArrayListExtra(EXTRA_HOSTS) ?: arrayListOf(),
            intent.getIntExtra(EXTRA_PORT, 47480),
        )

        val root = FrameLayout(this).apply { setBackgroundColor(Color.BLACK) }
        preview = AspectSurfaceView(this)
        root.addView(preview, FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.CENTER))

        status = TextView(this).apply {
            setTextColor(Color.WHITE)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 14f)
            setPadding(dp(14), dp(10), dp(14), dp(10))
            background = GradientDrawable().apply { setColor(0xB0000000.toInt()); cornerRadius = dp(12).toFloat() }
        }
        root.addView(status, FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.TOP or Gravity.CENTER_HORIZONTAL).apply { topMargin = dp(36) })

        val bar = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER
        }
        bar.addView(button(getString(R.string.stream_dim)) { setDim(true) })
        bar.addView(button(getString(R.string.stream_disconnect)) { finish() })
        root.addView(bar, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.BOTTOM).apply { bottomMargin = dp(36) })

        dim = View(this).apply {
            setBackgroundColor(Color.BLACK)
            visibility = View.GONE
            setOnClickListener { setDim(false) }
        }
        root.addView(dim, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT))
        setContentView(root)
        hideSystemBars()

        engine = StreamEngine(this, target, this)
        preview.holder.addCallback(object : SurfaceHolder.Callback {
            override fun surfaceCreated(holder: SurfaceHolder) {}
            override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {
                engine.setPreview(holder, width, height)
            }
            override fun surfaceDestroyed(holder: SurfaceHolder) {
                engine.setPreview(null, 0, 0)
            }
        })
        orientation = object : OrientationEventListener(this) {
            override fun onOrientationChanged(deg: Int) {
                if (deg == ORIENTATION_UNKNOWN) return
                engine.setOrientation(((deg + 45) / 90 * 90) % 360)
            }
        }
        status.text = getString(R.string.stream_connecting, target.pc, target.source)
        engine.start()
    }

    override fun onResume() {
        super.onResume()
        orientation?.enable()
    }

    override fun onPause() {
        super.onPause()
        orientation?.disable()
    }

    override fun onDestroy() {
        engine.stop()
        super.onDestroy()
    }

    private fun hideSystemBars() {
        if (android.os.Build.VERSION.SDK_INT >= 30) {
            window.insetsController?.let {
                it.hide(WindowInsets.Type.systemBars())
                it.systemBarsBehavior = WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
            }
        } else {
            @Suppress("DEPRECATION")
            window.decorView.systemUiVisibility = View.SYSTEM_UI_FLAG_FULLSCREEN or View.SYSTEM_UI_FLAG_HIDE_NAVIGATION or View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
        }
    }

    private fun setDim(on: Boolean) {
        dim.visibility = if (on) View.VISIBLE else View.GONE
        val lp = window.attributes
        lp.screenBrightness = if (on) 0.01f else WindowManager.LayoutParams.BRIGHTNESS_OVERRIDE_NONE
        window.attributes = lp
    }

    private fun button(text: String, onClick: () -> Unit) = Button(this).apply {
        this.text = text
        isAllCaps = false
        setTextColor(Color.WHITE)
        background = GradientDrawable().apply { setColor(0xCCD92E45.toInt()); cornerRadius = dp(24).toFloat() }
        setPadding(dp(22), dp(8), dp(22), dp(8))
        setOnClickListener { onClick() }
        layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply { setMargins(dp(10), 0, dp(10), 0) }
    }

    private fun dp(v: Int) = (v * resources.displayMetrics.density).toInt()

    override fun onState(state: StreamEngine.State) {
        runOnUiThread {
            val t = state.target
            status.text = when {
                !state.connected -> getString(R.string.stream_connecting, t.pc, t.source) +
                    (if (state.error.isNotEmpty()) "\n" + state.error else "")
                state.paused -> getString(R.string.stream_paused, t.pc, t.source)
                !state.streaming -> getString(R.string.stream_connected, t.pc, t.source, state.via) +
                    (if (state.error.isNotEmpty()) "\n" + state.error else "")
                else -> getString(R.string.stream_live, t.pc, t.source, state.via) + "\n" +
                    "${state.size} · ${state.fps} fps · ${"%.1f".format(state.kbps / 1000.0)} Mbit/s" +
                    (if (state.dropped > 0) " · " + getString(R.string.stream_dropped, state.dropped) else "")
            }
        }
    }

    override fun onPreviewSize(size: Size) {
        runOnUiThread {
            preview.holder.setFixedSize(size.width, size.height)
            /* Portrait screen: the landscape sensor picture shows turned */
            preview.setAspect(size.height, size.width)
        }
    }

    companion object {
        const val EXTRA_PC = "pc"
        const val EXTRA_SOURCE = "source"
        const val EXTRA_HOSTS = "hosts"
        const val EXTRA_PORT = "port"

        fun start(context: Context, t: Target) {
            context.startActivity(Intent(context, StreamActivity::class.java).apply {
                putExtra(EXTRA_PC, t.pc)
                putExtra(EXTRA_SOURCE, t.source)
                putStringArrayListExtra(EXTRA_HOSTS, ArrayList(t.hosts))
                putExtra(EXTRA_PORT, t.port)
            })
        }
    }
}

/** SurfaceView that keeps an aspect ratio and fits the screen. */
class AspectSurfaceView(context: Context) : SurfaceView(context) {
    private var aw = 9
    private var ah = 16

    fun setAspect(w: Int, h: Int) {
        aw = w
        ah = h
        requestLayout()
    }

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        val w = MeasureSpec.getSize(widthMeasureSpec)
        val h = MeasureSpec.getSize(heightMeasureSpec)
        if (w * ah > h * aw) setMeasuredDimension(h * aw / ah, h) else setMeasuredDimension(w, w * ah / aw)
    }
}
