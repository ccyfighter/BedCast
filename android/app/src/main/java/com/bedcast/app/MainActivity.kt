package com.bedcast.app

import android.content.Context
import android.content.pm.ActivityInfo
import android.net.wifi.WifiManager
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.view.Gravity
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.View
import android.view.WindowManager
import android.widget.Button
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.RadioButton
import android.widget.TextView
import android.widget.Toast
import androidx.activity.OnBackPressedCallback
import androidx.appcompat.app.AppCompatActivity
import androidx.core.view.ViewCompat
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.InetAddress
import java.util.concurrent.ConcurrentHashMap

class MainActivity : AppCompatActivity() {

    private lateinit var panelSetup: LinearLayout
    private lateinit var panelPlayer: View
    private lateinit var tvScanStatus: TextView
    private lateinit var rbPowerSave: RadioButton
    private lateinit var listDiscovered: LinearLayout
    private lateinit var etManualIp: EditText
    private lateinit var btnManualConnect: Button
    private lateinit var surfaceView: SurfaceView
    private lateinit var overlayControls: LinearLayout
    private lateinit var tvStats: TextView
    private lateinit var btnRefreshIdr: Button
    private lateinit var btnDisconnect: Button

    private val mainHandler = Handler(Looper.getMainLooper())
    private var multicastLock: WifiManager.MulticastLock? = null

    @Volatile
    private var scanning = false
    private var scanThread: Thread? = null
    private val discoveredHosts = ConcurrentHashMap<String, String>()

    private var isStreaming = false
    private var pendingIp: String? = null
    private var surfaceReady = false
    private val videoAspect = 16f / 9f

    private val streamClient = StreamClient { fps, kbps ->
        mainHandler.post {
            tvStats.text = "${fps} FPS | ${kbps} kbps"
        }
    }

    private val hideOverlayRunnable = Runnable {
        if (isStreaming) {
            overlayControls.visibility = View.GONE
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_main)

        panelSetup = findViewById(R.id.panelSetup)
        panelPlayer = findViewById(R.id.panelPlayer)
        tvScanStatus = findViewById(R.id.tvScanStatus)
        rbPowerSave = findViewById(R.id.rbPowerSave)
        listDiscovered = findViewById(R.id.listDiscovered)
        etManualIp = findViewById(R.id.etManualIp)
        btnManualConnect = findViewById(R.id.btnManualConnect)
        surfaceView = findViewById(R.id.surfaceView)
        overlayControls = findViewById(R.id.overlayControls)
        tvStats = findViewById(R.id.tvStats)
        btnRefreshIdr = findViewById(R.id.btnRefreshIdr)
        btnDisconnect = findViewById(R.id.btnDisconnect)

        applyOverlaySafeArea()
        panelPlayer.viewTreeObserver.addOnGlobalLayoutListener { fitSurfaceToVideoAspect() }

        val prefs = getSharedPreferences("bedcast", Context.MODE_PRIVATE)
        etManualIp.setText(prefs.getString("last_ip", ""))

        btnManualConnect.setOnClickListener {
            val ip = etManualIp.text.toString().trim()
            if (ip.isEmpty()) {
                Toast.makeText(this, "请输入电脑 IP 地址", Toast.LENGTH_SHORT).show()
                return@setOnClickListener
            }
            prefs.edit().putString("last_ip", ip).apply()
            startStreamingSession(ip)
        }

        btnRefreshIdr.setOnClickListener {
            streamClient.requestKeyFrame()
            resetOverlayTimer()
        }

        btnDisconnect.setOnClickListener {
            stopStreamingSession()
        }

        surfaceView.setOnClickListener {
            if (overlayControls.visibility == View.VISIBLE) {
                overlayControls.visibility = View.GONE
            } else {
                overlayControls.visibility = View.VISIBLE
                resetOverlayTimer()
            }
        }

        surfaceView.holder.addCallback(object : SurfaceHolder.Callback {
            override fun surfaceCreated(holder: SurfaceHolder) {
                surfaceReady = true
                val ip = pendingIp
                if (isStreaming && ip != null) {
                    launchStreamOnSurface(ip)
                }
            }

            override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {
                fitSurfaceToVideoAspect()
            }

            override fun surfaceDestroyed(holder: SurfaceHolder) {
                surfaceReady = false
            }
        })

        onBackPressedDispatcher.addCallback(this, object : OnBackPressedCallback(true) {
            override fun handleOnBackPressed() {
                if (isStreaming) {
                    stopStreamingSession()
                } else {
                    finish()
                }
            }
        })
    }

    override fun onStart() {
        super.onStart()
        if (!isStreaming) {
            startLanDiscovery()
        }
    }

    override fun onStop() {
        super.onStop()
        stopLanDiscovery()
        if (isStreaming) {
            stopStreamingSession()
        }
    }

    private fun startLanDiscovery() {
        if (scanning) return
        scanning = true
        discoveredHosts.clear()
        refreshDiscoveredUI()

        try {
            val wm = applicationContext.getSystemService(Context.WIFI_SERVICE) as WifiManager
            multicastLock = wm.createMulticastLock("BedCastDiscovery").apply {
                setReferenceCounted(false)
                acquire()
            }
        } catch (_: Exception) {
        }

        scanThread = Thread({
            var sock: DatagramSocket? = null
            try {
                sock = DatagramSocket()
                sock.broadcast = true
                sock.soTimeout = 800
                val req = byteArrayOf(Protocol.PKT_DISCOVER_REQ)
                val bcastAddr = InetAddress.getByName("255.255.255.255")
                val rxBuf = ByteArray(256)
                val rxPkt = DatagramPacket(rxBuf, rxBuf.size)

                while (scanning) {
                    try {
                        sock.send(DatagramPacket(req, 1, bcastAddr, Protocol.PORT))
                    } catch (_: Exception) {
                    }

                    val deadline = System.currentTimeMillis() + 1000
                    while (scanning && System.currentTimeMillis() < deadline) {
                        try {
                            sock.receive(rxPkt)
                            if (rxPkt.length >= 2 && rxBuf[0] == Protocol.PKT_DISCOVER_RSP) {
                                val nameLen = rxBuf[1].toInt() and 0xFF
                                if (2 + nameLen <= rxPkt.length) {
                                    val hostName = String(rxBuf, 2, nameLen, Charsets.UTF_8)
                                    val ip = rxPkt.address.hostAddress ?: continue
                                    if (discoveredHosts.put(ip, hostName) != hostName) {
                                        mainHandler.post { refreshDiscoveredUI() }
                                    }
                                }
                            }
                        } catch (_: Exception) {
                        }
                    }
                }
            } catch (_: Exception) {
            } finally {
                try {
                    sock?.close()
                } catch (_: Exception) {
                }
            }
        }, "BedCast-Discovery").apply { start() }
    }

    private fun stopLanDiscovery() {
        scanning = false
        scanThread?.interrupt()
        scanThread = null
        try {
            multicastLock?.release()
        } catch (_: Exception) {
        }
        multicastLock = null
    }

    private fun refreshDiscoveredUI() {
        listDiscovered.removeAllViews()
        if (discoveredHosts.isEmpty()) {
            tvScanStatus.text = "正在扫描同一 Wi-Fi 下的电脑（请确保电脑已启动 BedCast.exe）..."
            return
        }
        tvScanStatus.text = "已发现以下电脑，点击即可投屏："
        for ((ip, hostName) in discoveredHosts) {
            val btn = Button(this).apply {
                text = "$hostName  ($ip)"
                isAllCaps = false
                setOnClickListener {
                    getSharedPreferences("bedcast", Context.MODE_PRIVATE)
                        .edit().putString("last_ip", ip).apply()
                    startStreamingSession(ip)
                }
            }
            listDiscovered.addView(btn)
        }
    }

    private fun startStreamingSession(ip: String) {
        stopLanDiscovery()
        isStreaming = true
        pendingIp = ip

        requestedOrientation = ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        setImmersiveMode(true)

        panelSetup.visibility = View.GONE
        panelPlayer.visibility = View.VISIBLE
        overlayControls.visibility = View.VISIBLE
        tvStats.text = "正在连接 $ip..."
        resetOverlayTimer()

        if (surfaceReady) {
            launchStreamOnSurface(ip)
        }
    }

    private fun launchStreamOnSurface(ip: String) {
        val powerSave = rbPowerSave.isChecked
        val width = if (powerSave) 1280 else 1920
        val height = if (powerSave) 720 else 1080
        val fps = if (powerSave) 30 else 60
        val bitrate = if (powerSave) 2500 else 6000

        streamClient.connect(ip, surfaceView.holder.surface, width, height, fps, bitrate)
    }

    private fun stopStreamingSession() {
        isStreaming = false
        pendingIp = null
        mainHandler.removeCallbacks(hideOverlayRunnable)
        streamClient.disconnect()

        window.clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        setImmersiveMode(false)
        requestedOrientation = ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED

        panelPlayer.visibility = View.GONE
        panelSetup.visibility = View.VISIBLE
        startLanDiscovery()
    }

    private fun resetOverlayTimer() {
        mainHandler.removeCallbacks(hideOverlayRunnable)
        mainHandler.postDelayed(hideOverlayRunnable, 3500)
    }

    private fun fitSurfaceToVideoAspect() {
        val parentW = panelPlayer.width
        val parentH = panelPlayer.height
        if (parentW <= 0 || parentH <= 0) return

        val w: Int
        val h: Int
        if (parentW.toFloat() / parentH > videoAspect) {
            h = parentH
            w = (parentH * videoAspect).toInt()
        } else {
            w = parentW
            h = (parentW / videoAspect).toInt()
        }

        val lp = surfaceView.layoutParams as FrameLayout.LayoutParams
        if (lp.width != w || lp.height != h || lp.gravity != Gravity.CENTER) {
            lp.width = w
            lp.height = h
            lp.gravity = Gravity.CENTER
            surfaceView.layoutParams = lp
        }
    }

    private fun applyOverlaySafeArea() {
        ViewCompat.setOnApplyWindowInsetsListener(overlayControls) { v, insets ->
            val cutout = insets.getInsets(WindowInsetsCompat.Type.displayCutout())
            val bars = insets.getInsets(WindowInsetsCompat.Type.systemBars())
            val base = (16 * resources.displayMetrics.density).toInt()
            val lp = v.layoutParams as FrameLayout.LayoutParams
            lp.setMargins(
                base + maxOf(cutout.left, bars.left),
                base + maxOf(cutout.top, bars.top),
                base + maxOf(cutout.right, bars.right),
                base + maxOf(cutout.bottom, bars.bottom)
            )
            v.layoutParams = lp
            insets
        }
    }

    private fun setImmersiveMode(enable: Boolean) {
        WindowCompat.setDecorFitsSystemWindows(window, !enable)
        val controller = WindowInsetsControllerCompat(window, window.decorView)
        if (enable) {
            controller.hide(WindowInsetsCompat.Type.systemBars())
            controller.systemBarsBehavior =
                WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
        } else {
            controller.show(WindowInsetsCompat.Type.systemBars())
        }
        ViewCompat.requestApplyInsets(overlayControls)
    }
}
