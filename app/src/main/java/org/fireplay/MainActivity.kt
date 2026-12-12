package org.fireplay

import android.app.Activity
import android.content.Intent
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.util.DisplayMetrics
import android.util.Log
import android.view.Surface
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.View
import android.view.WindowManager
import android.widget.FrameLayout
import android.widget.TextView
import java.util.Locale

class MainActivity : Activity(), SurfaceHolder.Callback {

    private lateinit var surfaceView: SurfaceView
    private var splash: View? = null
    private lateinit var playbackMode: TextView
    private var displayModes = ""
    private val updateMode = object : Runnable {
        override fun run() {
            val mode = nativePlayoutMode()
            playbackMode.visibility = if (mode == '\u0000') View.GONE else View.VISIBLE
            if (mode != '\u0000') {
                val label = mode.toString()
                if (playbackMode.text != label) playbackMode.text = label
                nativeReportDisplay(windowManager.defaultDisplay.refreshRate, displayModes)
            }
            mainHandler.postDelayed(this, 200)
        }
    }

    companion object {
        private const val TAG = "FirePlay"
        private val mainHandler = Handler(Looper.getMainLooper())
        init { System.loadLibrary("fireplay") }

        @JvmStatic external fun nativeStart(name: String, airplayPort: Int, raopPort: Int, mac: String, pi: String, keyFile: String): Int
        @JvmStatic external fun nativeStop()
        @JvmStatic external fun nativeSetSurface(surface: Surface?)
        @JvmStatic external fun nativePlayoutMode(): Char
        @JvmStatic external fun nativeReportDisplay(refreshRate: Float, modes: String)
        @JvmStatic external fun nativeGetTxtRecordsAirplay(): Map<String, String>
        @JvmStatic external fun nativeGetTxtRecordsRaop(): Map<String, String>

        // Renderer notifies us when first video frame renders so we hide splash.
        @JvmStatic fun onFirstFrame() {
            instance?.runOnUiThread { instance?.splash?.visibility = View.GONE }
        }
        @JvmStatic fun onMediaIdle() {
            mainHandler.post {
                instance?.splash?.visibility = View.VISIBLE
                instance?.moveTaskToBack(true)
            }
        }
        @JvmStatic fun onVideoSizeChanged(width: Int, height: Int) {
            instance?.runOnUiThread { instance?.applyAspectRatio(width, height) }
        }
        @JvmStatic
        fun onConnectionStart() {
            mainHandler.post {
                val ctx = appContext ?: instance ?: return@post
                Log.i(TAG, "onConnectionStart: launching Activity from ${ctx.javaClass.simpleName}")
                val intent = Intent(ctx, MainActivity::class.java).apply {
                    flags = Intent.FLAG_ACTIVITY_NEW_TASK or
                            Intent.FLAG_ACTIVITY_REORDER_TO_FRONT or
                            Intent.FLAG_ACTIVITY_CLEAR_TOP
                    addCategory(Intent.CATEGORY_LAUNCHER)
                    action = Intent.ACTION_MAIN
                }
                ctx.startActivity(intent)
            }
        }
        var appContext: android.content.Context? = null
        var instance: MainActivity? = null
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        setContentView(R.layout.activity_main)
        surfaceView = findViewById(R.id.surface)
        splash = findViewById(R.id.splash)
        playbackMode = findViewById(R.id.playbackMode)
        surfaceView.holder.addCallback(this)
        instance = this
        appContext = applicationContext
        scheduleAutoStart()

        val intent = Intent(this, FirePlayService::class.java)
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) startForegroundService(intent)
        else startService(intent)
        Log.i(TAG, "MainActivity: FirePlayService requested")
    }

    override fun onDestroy() {
        super.onDestroy()
        if (instance === this) instance = null
    }

    override fun onStart() {
        super.onStart()
        displayModes = windowManager.defaultDisplay.supportedModes.joinToString(",") {
            String.format(Locale.ROOT, "%dx%d@%.3f", it.physicalWidth, it.physicalHeight, it.refreshRate)
        }
        mainHandler.post(updateMode)
    }

    override fun onStop() {
        mainHandler.removeCallbacks(updateMode)
        super.onStop()
    }

    private fun scheduleAutoStart() {
        val req = androidx.work.PeriodicWorkRequestBuilder<StartWorker>(
            15, java.util.concurrent.TimeUnit.MINUTES
        ).build()
        androidx.work.WorkManager.getInstance(this)
            .enqueueUniquePeriodicWork(
                "fireplay-keepalive",
                androidx.work.ExistingPeriodicWorkPolicy.KEEP,
                req
            )
        Log.i(TAG, "WorkManager keepalive scheduled")
    }

    fun applyAspectRatio(videoWidth: Int, videoHeight: Int) {
        if (videoWidth <= 0 || videoHeight <= 0) return
        val metrics = DisplayMetrics()
        windowManager.defaultDisplay.getMetrics(metrics)
        val screenW = metrics.widthPixels
        val screenH = metrics.heightPixels

        val videoAR = videoWidth.toFloat() / videoHeight.toFloat()
        val screenAR = screenW.toFloat() / screenH.toFloat()

        val (viewW, viewH) = if (videoAR > screenAR) {
            screenW to (screenW / videoAR).toInt()
        } else {
            (screenH * videoAR).toInt() to screenH
        }

        val lp = surfaceView.layoutParams as FrameLayout.LayoutParams
        lp.width = viewW
        lp.height = viewH
        lp.gravity = android.view.Gravity.CENTER
        surfaceView.layoutParams = lp
        Log.i(TAG, "aspect ratio applied: video=${videoWidth}x${videoHeight} -> view=${viewW}x${viewH} (screen=${screenW}x${screenH})")
    }

    override fun surfaceCreated(holder: SurfaceHolder) {
        Log.i(TAG, "surfaceCreated")
        nativeSetSurface(holder.surface)
    }
    override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {
        Log.i(TAG, "surfaceChanged ${width}x${height}")
        nativeSetSurface(holder.surface)
    }
    override fun surfaceDestroyed(holder: SurfaceHolder) {
        Log.i(TAG, "surfaceDestroyed")
        nativeSetSurface(null)
    }

}
