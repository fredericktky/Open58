package com.kepyur.app

import android.annotation.SuppressLint
import android.content.Context
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.DashPathEffect
import android.graphics.LinearGradient
import android.graphics.Paint
import android.graphics.Path
import android.graphics.Rect
import android.graphics.RectF
import android.graphics.Shader
import android.util.TypedValue
import android.view.Gravity
import android.view.MotionEvent
import android.view.View
import android.widget.HorizontalScrollView
import android.widget.LinearLayout
import android.widget.TextView
import kotlin.math.abs
import kotlin.math.ceil
import kotlin.math.floor
import kotlin.math.max
import kotlin.math.roundToInt

/** Full-screen 5.8 GHz RF spectrum analyzer, channel bar graph, and waterfall sheet. */
class SpectrumScreen(
    ctx: Context,
    private val channels: List<Channel>,
    initialCenterMhz: Double,
    initialKind: Int,
    private val onTune: (Tuned) -> Unit,
    private val onBack: () -> Unit,
) : LinearLayout(ctx) {

    private var barsMode = false
    private var rangeMode = 0 // 0 = 5.8G Main, 1 = Full + Low, 2 = Live 40M
    private var liveCenterMhz = initialCenterMhz.coerceIn(5120.0, 6080.0)
    private val bandCycle = listOf("R", "F", "E", "B", "A", "L", "Off")
    private var bandIdx = 0
    private var wifiOn = false
    private var imdOn = true
    private var cleanestOn = false
    private var peakOn = true
    private var tuneKind = initialKind
    private var markerMhz: Double? = null

    private val meta = DoubleArray(5)
    private val rawBins = FloatArray(1536)
    private var lastSeq = 0
    private var lastAlerts: List<BaselineAlert> = emptyList()
    private var lastBest: ChannelBar? = null

    private val canvasView: SpectrumCanvasView
    private val rangeSeg: Segmented
    private val modeBtn: TextView
    private val bandBtn: TextView
    private val wifiBtn: TextView
    private val imdBtn: TextView
    private val cleanBtn: TextView
    private val peakBtn: TextView
    private val baseBtn: TextView
    private val alertBanner: TextView
    private val cleanPill: TextView
    private val readoutLabel: TextView
    private val zoomBtn: TextView
    private val kindBtn: TextView
    private val tuneBtn: TextView
    private val markerActions: LinearLayout

    init {
        orientation = VERTICAL
        setBackgroundColor(K.SURFACE)
        isClickable = true

        val d = { v: Float -> ctx.dpi(v) }

        // Top bar
        val bar = LinearLayout(ctx).apply {
            gravity = Gravity.CENTER_VERTICAL
            setPadding(d(8f), 0, d(10f), 0)
        }
        bar.addView(TextView(ctx).apply {
            text = "Back"
            typeface = Fonts.sans(ctx, 500)
            setTextSize(TypedValue.COMPLEX_UNIT_DIP, 14f)
            setTextColor(K.TEXT2)
            gravity = Gravity.CENTER_VERTICAL
            isClickable = true
            isFocusable = true
            setCompoundDrawablesWithIntrinsicBounds(
                ctx.getDrawable(R.drawable.ic_back)!!.mutate().apply { setTint(K.TEXT2) },
                null, null, null
            )
            setPadding(d(6f), 0, d(8f), 0)
            setOnClickListener { onBack() }
        }, LayoutParams(-2, d(42f)))

        bar.addView(label(ctx, "Spectrum", 16f, 600, K.TEXT), LayoutParams(-2, -2).apply { marginStart = d(4f); marginEnd = d(10f) })

        val ctrlRow = LinearLayout(ctx).apply { gravity = Gravity.CENTER_VERTICAL }

        modeBtn = pillButton(ctx, "Bars", active = false) {
            barsMode = !barsMode
            stylePill(modeBtn, barsMode)
            canvasView.setBarsMode(barsMode)
        }
        ctrlRow.addView(modeBtn, LayoutParams(-2, d(34f)))

        rangeSeg = Segmented(ctx, listOf("5.8G", "Full", "40M"), 0, 34f) { idx ->
            rangeMode = idx
            if (idx == 2 && markerMhz != null) liveCenterMhz = markerMhz!!.coerceIn(5120.0, 6080.0)
            startSweep()
        }
        ctrlRow.addView(rangeSeg, LayoutParams(d(168f), -2).apply { marginStart = d(6f) })

        bandBtn = pillButton(ctx, "Band: R", active = true) {
            bandIdx = (bandIdx + 1) % bandCycle.size
            val b = bandCycle[bandIdx]
            bandBtn.text = "Band: $b"
            stylePill(bandBtn, b != "Off")
            canvasView.setBandConfig(currentBandChannels(), b != "Off")
        }
        ctrlRow.addView(bandBtn, LayoutParams(-2, d(34f)).apply { marginStart = d(6f) })

        wifiBtn = pillButton(ctx, "Wi-Fi", active = false) {
            wifiOn = !wifiOn
            stylePill(wifiBtn, wifiOn)
            canvasView.setWifiEnabled(wifiOn)
        }
        ctrlRow.addView(wifiBtn, LayoutParams(-2, d(34f)).apply { marginStart = d(6f) })

        imdBtn = pillButton(ctx, "IMD", active = true) {
            imdOn = !imdOn
            stylePill(imdBtn, imdOn)
            canvasView.setImdEnabled(imdOn)
        }
        ctrlRow.addView(imdBtn, LayoutParams(-2, d(34f)).apply { marginStart = d(6f) })

        cleanBtn = pillButton(ctx, "Clean", active = false) {
            cleanestOn = !cleanestOn
            stylePill(cleanBtn, cleanestOn)
            canvasView.setCleanestEnabled(cleanestOn)
            cleanPill.visibility = if (cleanestOn && lastBest != null) VISIBLE else GONE
        }
        ctrlRow.addView(cleanBtn, LayoutParams(-2, d(34f)).apply { marginStart = d(6f) })

        peakBtn = pillButton(ctx, "Peak", active = true) {
            peakOn = !peakOn
            stylePill(peakBtn, peakOn)
            canvasView.setPeakEnabled(peakOn)
        }
        ctrlRow.addView(peakBtn, LayoutParams(-2, d(34f)).apply { marginStart = d(6f) })

        baseBtn = pillButton(ctx, "Base", active = false) {
            val active = canvasView.toggleBaseline()
            baseBtn.text = if (active) "Base: ON" else "Base"
            stylePill(baseBtn, active)
            if (!active) {
                lastAlerts = emptyList()
                alertBanner.visibility = GONE
            }
        }
        ctrlRow.addView(baseBtn, LayoutParams(-2, d(34f)).apply { marginStart = d(6f) })

        val clearBtn = pillButton(ctx, "Clear", active = false) { canvasView.clearPeak() }
        ctrlRow.addView(clearBtn, LayoutParams(-2, d(34f)).apply { marginStart = d(6f) })

        val scroll = HorizontalScrollView(ctx).apply {
            isHorizontalScrollBarEnabled = false
            addView(ctrlRow)
        }
        bar.addView(scroll, LayoutParams(0, -2, 1f))
        addView(bar, LayoutParams(-1, d(50f)))

        // Baseline "New Signal" alert banner (hidden until a new spike > 10 dB appears)
        alertBanner = TextView(ctx).apply {
            typeface = Fonts.mono(ctx, 600)
            setTextSize(TypedValue.COMPLEX_UNIT_DIP, 12f)
            setTextColor(0xFFFFB2A7.toInt())
            setBackgroundColor(0xFF2B1412.toInt())
            setPadding(d(14f), d(5f), d(14f), d(5f))
            visibility = GONE
            isClickable = true
            setOnClickListener {
                lastAlerts.firstOrNull()?.let { a ->
                    markerMhz = a.mhz
                    canvasView.setMarker(a.mhz)
                    updateReadout()
                }
            }
        }
        addView(alertBanner, LayoutParams(-1, -2))

        // Spectrum + Waterfall / Channel Bars canvas
        canvasView = SpectrumCanvasView(ctx, channels) { mhz ->
            markerMhz = mhz
            updateReadout()
        }
        canvasView.setBandConfig(currentBandChannels(), true)
        addView(canvasView, LayoutParams(-1, 0, 1f))

        // Bottom readout + Cleanest pill + Tune bar
        val foot = LinearLayout(ctx).apply {
            gravity = Gravity.CENTER_VERTICAL
            setPadding(d(12f), d(5f), d(12f), d(7f))
            setBackgroundColor(K.CARD_GROUND)
        }

        cleanPill = TextView(ctx).apply {
            typeface = Fonts.mono(ctx, 600)
            setTextSize(TypedValue.COMPLEX_UNIT_DIP, 11f)
            setTextColor(0xFF5CE89E.toInt())
            background = box(0xFF10281E.toInt(), 7f, ctx, 0xFF2B6E4F.toInt())
            setPadding(d(8f), d(4f), d(8f), d(4f))
            visibility = GONE
            isClickable = true
            setOnClickListener {
                lastBest?.let { b ->
                    markerMhz = b.mhz.toDouble()
                    canvasView.setMarker(b.mhz.toDouble())
                    updateReadout()
                }
            }
        }
        foot.addView(cleanPill, LayoutParams(-2, -2).apply { marginEnd = d(8f) })

        readoutLabel = TextView(ctx).apply {
            typeface = Fonts.mono(ctx, 500)
            setTextSize(TypedValue.COMPLEX_UNIT_DIP, 12f)
            setTextColor(K.TEXT2)
            maxLines = 1
            text = "Sweeping 5.8 GHz\u2026"
        }
        foot.addView(readoutLabel, LayoutParams(0, -2, 1f))

        markerActions = LinearLayout(ctx).apply {
            gravity = Gravity.CENTER_VERTICAL
            visibility = GONE
        }
        zoomBtn = pillButton(ctx, "40M", active = false) {
            markerMhz?.let { m ->
                liveCenterMhz = m.coerceIn(5120.0, 6080.0)
                rangeMode = 2
                rangeSeg.selected = 2
                barsMode = false
                stylePill(modeBtn, false)
                canvasView.setBarsMode(false)
                startSweep()
            }
        }
        markerActions.addView(zoomBtn, LayoutParams(-2, d(34f)))

        kindBtn = pillButton(ctx, if (tuneKind == Native.HDZERO) "HDZero" else "Analog", active = false) {
            tuneKind = if (tuneKind == Native.HDZERO) Native.ANALOG else Native.HDZERO
            kindBtn.text = if (tuneKind == Native.HDZERO) "HDZero" else "Analog"
            kindBtn.setTextColor(if (tuneKind == Native.HDZERO) K.HDZERO else K.ACCENT)
        }.apply {
            setTextColor(if (tuneKind == Native.HDZERO) K.HDZERO else K.ACCENT)
        }
        markerActions.addView(kindBtn, LayoutParams(-2, d(34f)).apply { marginStart = d(6f) })

        tuneBtn = TextView(ctx).apply {
            typeface = Fonts.sans(ctx, 600)
            setTextSize(TypedValue.COMPLEX_UNIT_DIP, 13f)
            setTextColor(K.ON_ACCENT)
            gravity = Gravity.CENTER
            background = box(K.ACCENT, 8f, ctx)
            setPadding(d(12f), 0, d(12f), 0)
            isClickable = true
            isFocusable = true
            setOnClickListener {
                markerMhz?.let { m ->
                    val near = nearestChannel(channels, m)
                    val targetMhz = if (near != null && abs(near.mhz - m) <= 3.0) near.mhz.toDouble() else m.roundToInt().toDouble()
                    onTune(Tuned(targetMhz * 1e6, tuneKind))
                }
            }
        }
        markerActions.addView(tuneBtn, LayoutParams(-2, d(34f)).apply { marginStart = d(6f) })

        foot.addView(markerActions, LayoutParams(-2, -2))
        addView(foot, LayoutParams(-1, d(46f)))

        startSweep()
    }

    private fun stylePill(v: TextView, active: Boolean) {
        v.background = box(if (active) K.SELECTED else K.RAISED, 8f, context, if (active) K.ACCENT else K.BUTTON_LINE)
        v.setTextColor(if (active) K.ACCENT else K.TEXT2)
    }

    private fun pillButton(ctx: Context, labelText: String, active: Boolean, onClick: () -> Unit) = TextView(ctx).apply {
        text = labelText
        typeface = Fonts.sans(ctx, 500)
        setTextSize(TypedValue.COMPLEX_UNIT_DIP, 12f)
        setTextColor(if (active) K.ACCENT else K.TEXT2)
        gravity = Gravity.CENTER
        background = box(if (active) K.SELECTED else K.RAISED, 8f, ctx, if (active) K.ACCENT else K.BUTTON_LINE)
        setPadding(ctx.dpi(9f), 0, ctx.dpi(9f), 0)
        isClickable = true
        isFocusable = true
        setOnClickListener { onClick() }
    }

    private fun currentBandChannels(): List<Channel> {
        val b = bandCycle[bandIdx]
        val prefix = if (b == "Off") "R" else b
        return channels.filter { it.name.startsWith(prefix) }.sortedBy { it.mhz }
    }

    private fun startSweep() {
        val (sMhz, eMhz) = when (rangeMode) {
            1 -> 5340.0 to 5960.0
            2 -> (liveCenterMhz - 20.0) to (liveCenterMhz + 20.0)
            else -> 5640.0 to 5960.0
        }
        lastSeq = 0
        lastAlerts = emptyList()
        alertBanner.visibility = GONE
        baseBtn.text = "Base"
        stylePill(baseBtn, false)
        canvasView.reset(sMhz, eMhz)
        Native.spectrum(sMhz * 1e6, eMhz * 1e6)
        updateReadout()
    }

    /** Called every 50 ms on the UI thread while this screen is visible. */
    fun poll() {
        val seq = Native.spectrumData(meta, rawBins)
        if (seq <= 0 || seq == lastSeq) return
        val count = meta[4].toInt().coerceIn(0, rawBins.size)
        if (count < 2) return
        lastSeq = seq
        canvasView.updateFrame(meta[0], meta[1], meta[2].toFloat(), meta[3].toFloat(), rawBins, count)

        lastBest = canvasView.bandAnalysis.best
        if (cleanestOn && lastBest != null) {
            cleanPill.text = "Clean: ${lastBest!!.name}"
            cleanPill.visibility = VISIBLE
        } else {
            cleanPill.visibility = GONE
        }

        lastAlerts = canvasView.baselineAlerts
        if (lastAlerts.isNotEmpty()) {
            val summary = lastAlerts.joinToString("  \u00b7  ") { a ->
                val lbl = if (a.channel.isNotEmpty()) "${a.channel} (${a.mhz.roundToInt()})" else "${a.mhz.roundToInt()} MHz"
                "$lbl +${a.deltaDb.roundToInt()} dB"
            }
            alertBanner.text = "NEW SIGNAL:  $summary"
            alertBanner.visibility = VISIBLE
        } else {
            alertBanner.visibility = GONE
        }
        updateReadout()
    }

    private fun updateReadout() {
        val m = markerMhz
        if (m != null) {
            val ch = nearestChannel(channels, m)
            val chStr = if (ch != null && abs(ch.mhz - m) <= 4.0) " \u00b7 ${ch.name}" else ""
            val live = canvasView.dbAt(m)
            val pk = canvasView.peakAt(m)
            val liveStr = if (live != null) " \u00b7 %.1f dB".format(java.util.Locale.US, live) else ""
            val pkStr = if (peakOn && pk != null) " (pk %.1f)".format(java.util.Locale.US, pk) else ""
            readoutLabel.text = "%.1f MHz%s%s%s".format(java.util.Locale.US, m, chStr, liveStr, pkStr)
            readoutLabel.setTextColor(K.TEXT)
            val tuneTarget = if (ch != null && abs(ch.mhz - m) <= 3.0) "${ch.name} (${ch.mhz})" else "${m.roundToInt()} MHz"
            tuneBtn.text = "Tune $tuneTarget"
            markerActions.visibility = VISIBLE
        } else if (canvasView.hasData) {
            val pkCount = canvasView.peaks.size
            val imdCount = canvasView.imdList.size
            val imdStr = if (imdCount > 0) " \u00b7 $imdCount IMD" else ""
            readoutLabel.text = "%.0f\u2013%.0f MHz \u00b7 floor %.1f dB \u00b7 %d peak%s%s".format(
                java.util.Locale.US, canvasView.startMhz, canvasView.endMhz, canvasView.floorDb,
                pkCount, if (pkCount == 1) "" else "s", imdStr
            )
            readoutLabel.setTextColor(K.TEXT2)
            markerActions.visibility = GONE
        } else {
            readoutLabel.text = "Sweeping 5.8 GHz\u2026"
            readoutLabel.setTextColor(K.TEXT3)
            markerActions.visibility = GONE
        }
    }
}

/** High-speed custom View drawing the live spectrum trace, peak badges, IMD, Wi-Fi overlay, baseline diff, channel bars, and scrolling waterfall. */
private class SpectrumCanvasView(
    ctx: Context,
    private val allChannels: List<Channel>,
    private val onMarker: (Double) -> Unit,
) : View(ctx) {

    var startMhz = 5640.0; private set
    var endMhz = 5960.0; private set
    var floorDb = -80f; private set
    var peakDb = -30f; private set
    var hasData = false; private set

    var peaks: List<RfPeak> = emptyList(); private set
    var imdList: List<ImdProduct> = emptyList(); private set
    var bandAnalysis: BandAnalysis = BandAnalysis(emptyList(), null); private set
    var baselineAlerts: List<BaselineAlert> = emptyList(); private set

    private var bins = FloatArray(0)
    private var peakBins = FloatArray(0)
    private var baselineBins: FloatArray? = null
    private var binCount = 0

    private var barsMode = false
    private var wifiEnabled = false
    private var imdEnabled = true
    private var cleanestEnabled = false
    private var peakEnabled = true
    private var showOverlay = true
    private var bandChannels: List<Channel> = emptyList()
    private var markerMhz: Double? = null

    private var smoothMinDb = Float.NaN
    private var smoothMaxDb = Float.NaN

    // Waterfall bitmap & pixel buffer
    private var wfBitmap: Bitmap? = null
    private var wfPixels = IntArray(0)
    private var wfW = 0
    private var wfH = 0
    private val wfSrcRect = Rect()
    private val wfDstRect = RectF()

    private val padL = ctx.dp(42f)
    private val padR = ctx.dp(12f)
    private val padT = ctx.dp(22f)
    private val padAxis = ctx.dp(20f)

    private val bgPaint = Paint().apply { color = 0xFF080B0E.toInt() }
    private val gridPaint = Paint().apply { color = 0x14FFFFFF; strokeWidth = ctx.dp(1f) }
    private val textPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = 0xFF7B8996.toInt()
        textSize = ctx.dp(10f)
        typeface = Fonts.mono(ctx, 500)
    }
    private val chLinePaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = 0x385CC8FF
        strokeWidth = ctx.dp(1f)
        pathEffect = DashPathEffect(floatArrayOf(ctx.dp(3f), ctx.dp(3f)), 0f)
    }
    private val bestLinePaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = 0x705CE89E
        strokeWidth = ctx.dp(1.2f)
        pathEffect = DashPathEffect(floatArrayOf(ctx.dp(3f), ctx.dp(3f)), 0f)
    }
    private val bestBandFill = Paint().apply { color = 0x165CE89E }
    private val chTextPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = K.ACCENT
        textSize = ctx.dp(10f)
        typeface = Fonts.mono(ctx, 600)
        textAlign = Paint.Align.CENTER
    }
    private val wifiFillPaint = Paint().apply { color = 0x1AB9A6FF }
    private val wifiStrokePaint = Paint().apply { color = 0x30B9A6FF; style = Paint.Style.STROKE; strokeWidth = ctx.dp(1f) }
    private val wifiTextPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = 0xA8B9A6FF.toInt()
        textSize = ctx.dp(9f)
        typeface = Fonts.mono(ctx, 500)
        textAlign = Paint.Align.CENTER
    }
    private val imdFillPaint = Paint().apply { color = 0x24FF6B57 }
    private val imdLinePaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = 0x90FF6B57.toInt()
        strokeWidth = ctx.dp(1f)
        pathEffect = DashPathEffect(floatArrayOf(ctx.dp(2f), ctx.dp(3f)), 0f)
    }
    private val imdTextPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = K.CRITICAL
        textSize = ctx.dp(9f)
        typeface = Fonts.mono(ctx, 600)
        textAlign = Paint.Align.CENTER
    }
    private val basePaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = 0x72B3BEC8
        style = Paint.Style.STROKE
        strokeWidth = ctx.dp(1.2f)
        pathEffect = DashPathEffect(floatArrayOf(ctx.dp(4f), ctx.dp(4f)), 0f)
    }
    private val tracePaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = K.ACCENT
        style = Paint.Style.STROKE
        strokeWidth = ctx.dp(1.7f)
    }
    private val fillPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.FILL }
    private val peakPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = 0xB8FFB547.toInt()
        style = Paint.Style.STROKE
        strokeWidth = ctx.dp(1.2f)
    }
    private val badgeBgPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.FILL }
    private val badgeBorderPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.STROKE; strokeWidth = ctx.dp(1f) }
    private val badgeTextPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        textSize = ctx.dp(9.5f)
        typeface = Fonts.mono(ctx, 600)
        textAlign = Paint.Align.CENTER
    }
    private val markerPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = K.CAUTION; strokeWidth = ctx.dp(1.4f) }
    private val markerDotPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = K.TEXT; style = Paint.Style.FILL }
    private val dividerPaint = Paint().apply { color = K.ROW_LINE; strokeWidth = ctx.dp(1f) }
    private val barCardPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = K.RAISED }
    private val barTrackPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = 0xFF0C1116.toInt() }
    private val barFillPaint = Paint(Paint.ANTI_ALIAS_FLAG)
    private val barTitlePaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = K.TEXT; textSize = ctx.dp(13f); typeface = Fonts.mono(ctx, 600); textAlign = Paint.Align.CENTER
    }
    private val barSubPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = K.TEXT3; textSize = ctx.dp(10f); typeface = Fonts.mono(ctx, 500); textAlign = Paint.Align.CENTER
    }

    private val tracePath = Path()
    private val fillPath = Path()
    private val peakPath = Path()
    private val basePath = Path()
    private val tmpRect = RectF()
    private var lastFillTop = -1f
    private var lastFillBot = -1f

    private val wfLut = IntArray(256).apply {
        val stops = arrayOf(
            intArrayOf(0, 6, 10, 16),
            intArrayOf(48, 12, 32, 68),
            intArrayOf(110, 20, 118, 178),
            intArrayOf(170, 92, 200, 255),
            intArrayOf(220, 255, 181, 71),
            intArrayOf(255, 255, 92, 72),
        )
        for (i in 0 until 256) {
            var s = 0
            while (s < stops.size - 2 && i > stops[s + 1][0]) s++
            val a = stops[s]; val b = stops[s + 1]
            val t = if (b[0] > a[0]) (i - a[0]).toFloat() / (b[0] - a[0]) else 0f
            this[i] = Color.rgb(
                (a[1] + (b[1] - a[1]) * t).roundToInt(),
                (a[2] + (b[2] - a[2]) * t).roundToInt(),
                (a[3] + (b[3] - a[3]) * t).roundToInt(),
            )
        }
    }

    fun setBarsMode(on: Boolean) { barsMode = on; invalidate() }
    fun setWifiEnabled(on: Boolean) { wifiEnabled = on; invalidate() }
    fun setImdEnabled(on: Boolean) { imdEnabled = on; recomputeAnalysis(); invalidate() }
    fun setCleanestEnabled(on: Boolean) { cleanestEnabled = on; invalidate() }
    fun setPeakEnabled(on: Boolean) { peakEnabled = on; invalidate() }
    fun setMarker(mhz: Double?) { markerMhz = mhz; invalidate() }

    fun setBandConfig(chs: List<Channel>, overlay: Boolean) {
        bandChannels = chs
        showOverlay = overlay
        recomputeAnalysis()
        invalidate()
    }

    fun toggleBaseline(): Boolean {
        if (baselineBins != null) {
            baselineBins = null
            baselineAlerts = emptyList()
            invalidate()
            return false
        }
        if (binCount > 1) {
            baselineBins = bins.copyOf(binCount)
            recomputeAnalysis()
            invalidate()
            return true
        }
        return false
    }

    fun clearPeak() {
        if (binCount > 0) System.arraycopy(bins, 0, peakBins, 0, binCount)
        recomputeAnalysis()
        invalidate()
    }

    fun reset(sMhz: Double, eMhz: Double) {
        startMhz = sMhz
        endMhz = eMhz
        binCount = 0
        hasData = false
        baselineBins = null
        peaks = emptyList()
        imdList = emptyList()
        bandAnalysis = BandAnalysis(emptyList(), null)
        baselineAlerts = emptyList()
        smoothMinDb = Float.NaN
        smoothMaxDb = Float.NaN
        wfPixels.fill(0xFF060A10.toInt())
        wfBitmap?.setPixels(wfPixels, 0, wfW, 0, 0, wfW, wfH)
        invalidate()
    }

    fun updateFrame(sMhz: Double, eMhz: Double, floor: Float, peak: Float, src: FloatArray, count: Int) {
        startMhz = sMhz
        endMhz = eMhz
        floorDb = floor
        peakDb = peak
        hasData = true
        if (bins.size < count) {
            bins = FloatArray(count)
            peakBins = FloatArray(count)
            binCount = 0
        }
        System.arraycopy(src, 0, bins, 0, count)
        if (binCount != count) {
            System.arraycopy(src, 0, peakBins, 0, count)
            binCount = count
        } else {
            for (i in 0 until count) {
                if (bins[i] > peakBins[i]) peakBins[i] = bins[i]
            }
        }
        recomputeAnalysis()
        if (!barsMode) pushWaterfallRow()
        invalidate()
    }

    private fun recomputeAnalysis() {
        if (binCount < 3) return
        peaks = detectRfPeaks(bins, binCount, startMhz, endMhz, floorDb, allChannels)
        imdList = if (imdEnabled) computeImdProducts(peaks, startMhz, endMhz, allChannels) else emptyList()
        bandAnalysis = analyzeBandChannels(bins, peakBins, binCount, startMhz, endMhz, floorDb, bandChannels, imdList)
        baselineAlerts = detectBaselineAlerts(bins, baselineBins, binCount, startMhz, endMhz, allChannels, 10f)
    }

    fun dbAt(mhz: Double): Float? {
        if (binCount < 2 || mhz < startMhz || mhz > endMhz) return null
        val t = (mhz - startMhz) / max(1.0, endMhz - startMhz)
        val idx = (t * (binCount - 1)).roundToInt().coerceIn(0, binCount - 1)
        return bins[idx]
    }

    fun peakAt(mhz: Double): Float? {
        if (binCount < 2 || mhz < startMhz || mhz > endMhz) return null
        val t = (mhz - startMhz) / max(1.0, endMhz - startMhz)
        val idx = (t * (binCount - 1)).roundToInt().coerceIn(0, binCount - 1)
        return peakBins[idx]
    }

    private fun ensureWaterfall(cols: Int, rows: Int) {
        val cw = cols.coerceIn(64, 512)
        val ch = rows.coerceIn(32, 180)
        if (wfW == cw && wfH == ch && wfBitmap != null) return
        wfBitmap?.recycle()
        wfW = cw
        wfH = ch
        wfPixels = IntArray(cw * ch) { 0xFF060A10.toInt() }
        wfBitmap = Bitmap.createBitmap(cw, ch, Bitmap.Config.ARGB_8888).apply {
            setPixels(wfPixels, 0, cw, 0, 0, cw, ch)
        }
        wfSrcRect.set(0, 0, cw, ch)
    }

    private fun pushWaterfallRow() {
        if (binCount < 2 || width <= 0 || height <= 0) return
        val plotW = max(64, (width - padL - padR).toInt() / 2)
        val wfHeight = max(32, (height * 0.34f).toInt() / 2)
        ensureWaterfall(plotW, wfHeight)
        val bmp = wfBitmap ?: return
        System.arraycopy(wfPixels, 0, wfPixels, wfW, wfW * (wfH - 1))
        val minDb = floorDb - 2f
        val spanDb = 48f
        for (x in 0 until wfW) {
            val idx = ((x.toFloat() / wfW) * binCount).toInt().coerceIn(0, binCount - 1)
            val norm = ((bins[idx] - minDb) / spanDb).coerceIn(0f, 1f)
            wfPixels[x] = wfLut[(norm * 255f).toInt().coerceIn(0, 255)]
        }
        bmp.setPixels(wfPixels, 0, wfW, 0, 0, wfW, wfH)
    }

    override fun onDraw(c: Canvas) {
        val w = width.toFloat()
        val h = height.toFloat()
        if (w <= 0f || h <= 0f) return
        c.drawRect(0f, 0f, w, h, bgPaint)
        if (barsMode) {
            drawBars(c, w, h)
        } else {
            drawSpectrumAndWaterfall(c, w, h)
        }
    }

    private fun drawBars(c: Canvas, w: Float, h: Float) {
        val bars = bandAnalysis.bars
        if (bars.isEmpty()) {
            barSubPaint.textAlign = Paint.Align.CENTER
            c.drawText("No channels of this band inside current frequency range", w / 2f, h / 2f, barSubPaint)
            return
        }
        val pad = context.dp(12f)
        val gap = context.dp(8f)
        val colW = (w - pad * 2 - gap * (bars.size - 1)) / bars.size
        val cardTop = pad
        val cardBot = h - pad
        val rad = context.dp(10f)

        for (i in bars.indices) {
            val b = bars[i]
            val x0 = pad + i * (colW + gap)
            val x1 = x0 + colW
            val cx = (x0 + x1) / 2f
            val isBest = cleanestEnabled && bandAnalysis.best?.name == b.name && b.health == ChannelHealth.CLEAN
            val isSel = markerMhz != null && abs(markerMhz!! - b.mhz) <= 3.0

            tmpRect.set(x0, cardTop, x1, cardBot)
            c.drawRoundRect(tmpRect, rad, rad, barCardPaint)
            badgeBorderPaint.color = when {
                isSel -> K.CAUTION
                isBest -> 0x905CE89E.toInt()
                else -> K.ROW_LINE
            }
            c.drawRoundRect(tmpRect, rad, rad, badgeBorderPaint)

            // Top status badge
            val tagTxt = when {
                isBest -> "BEST"
                b.health == ChannelHealth.IMD -> "IMD"
                b.health == ChannelHealth.BUSY -> "BUSY"
                else -> "+${max(0, b.snrDb.roundToInt())}"
            }
            badgeTextPaint.color = when {
                isBest -> 0xFF5CE89E.toInt()
                b.health == ChannelHealth.IMD -> K.CRITICAL
                b.health == ChannelHealth.BUSY -> K.CAUTION
                else -> K.TEXT3
            }
            c.drawText(tagTxt, cx, cardTop + context.dp(18f), badgeTextPaint)

            // Vertical bar track
            val trackTop = cardTop + context.dp(26f)
            val trackBot = cardBot - context.dp(38f)
            val trackH = max(10f, trackBot - trackTop)
            val barInset = max(context.dp(8f), colW * 0.2f)
            tmpRect.set(x0 + barInset, trackTop, x1 - barInset, trackBot)
            c.drawRoundRect(tmpRect, context.dp(6f), context.dp(6f), barTrackPaint)

            val norm = (b.snrDb / 45f).coerceIn(0.04f, 1f)
            val fillTop = trackBot - trackH * norm
            barFillPaint.color = when (b.health) {
                ChannelHealth.CLEAN -> 0xFF42C982.toInt()
                ChannelHealth.FAIR -> K.ACCENT
                ChannelHealth.BUSY -> K.CAUTION
                ChannelHealth.IMD -> K.CRITICAL
            }
            tmpRect.set(x0 + barInset, fillTop, x1 - barInset, trackBot)
            c.drawRoundRect(tmpRect, context.dp(5f), context.dp(5f), barFillPaint)

            // Peak hold tick
            if (peakEnabled) {
                val pkNorm = ((b.peakHoldDb - floorDb) / 45f).coerceIn(0.04f, 1f)
                val pkY = trackBot - trackH * pkNorm
                c.drawLine(x0 + barInset, pkY, x1 - barInset, pkY, markerPaint)
            }

            // Channel name & MHz
            c.drawText(b.name, cx, cardBot - context.dp(20f), barTitlePaint)
            c.drawText("${b.mhz}", cx, cardBot - context.dp(7f), barSubPaint)
        }
    }

    private fun drawSpectrumAndWaterfall(c: Canvas, w: Float, h: Float) {
        val pw = max(10f, w - padL - padR)
        val specBottom = h * 0.65f - padAxis
        val ph = max(20f, specBottom - padT)
        val wfTop = h * 0.65f + 2f

        val spanMhz = max(1.0, endMhz - startMhz)
        val targetMin = floor((floorDb - 6f) / 10f) * 10f
        val targetMax = ceil(max(floorDb + 54f, peakDb + 12f) / 10f) * 10f
        if (smoothMinDb.isNaN()) {
            smoothMinDb = targetMin
            smoothMaxDb = targetMax
        } else {
            smoothMinDb += (targetMin - smoothMinDb) * 0.15f
            smoothMaxDb += (targetMax - smoothMaxDb) * 0.15f
        }
        val minDb = smoothMinDb
        val maxDb = max(minDb + 20f, smoothMaxDb)

        fun xOfMhz(mhz: Double) = (padL + ((mhz - startMhz) / spanMhz) * pw).toFloat()
        fun yOfDb(db: Float) = padT + (1f - ((db - minDb) / (maxDb - minDb)).coerceIn(0f, 1f)) * ph

        // 5 GHz Wi-Fi overlay blocks
        if (wifiEnabled) {
            c.save()
            c.clipRect(padL, padT, padL + pw, specBottom)
            for (wf in WIFI_5GHZ_CHANNELS) {
                val x0 = xOfMhz(wf.mhz - wf.bw / 2.0)
                val x1 = xOfMhz(wf.mhz + wf.bw / 2.0)
                if (x1 < padL || x0 > padL + pw) continue
                c.drawRect(x0, padT, x1, specBottom, wifiFillPaint)
                c.drawRect(x0, padT, x1, specBottom, wifiStrokePaint)
                c.drawText("W${wf.ch}", (x0 + x1) / 2f, specBottom - context.dp(4f), wifiTextPaint)
            }
            c.restore()
        }

        // Horizontal dB grid
        textPaint.textAlign = Paint.Align.RIGHT
        val firstDb = ceil(minDb / 10f).toInt() * 10
        var db = firstDb
        while (db <= maxDb) {
            val y = yOfDb(db.toFloat())
            c.drawLine(padL, y, w - padR, y, gridPaint)
            c.drawText("$db", padL - context.dp(5f), y + textPaint.textSize * 0.35f, textPaint)
            db += 10
        }

        // Vertical frequency grid
        val freqStep = if (spanMhz <= 60) 5.0 else if (spanMhz <= 360) 50.0 else 100.0
        val firstFreq = ceil(startMhz / freqStep) * freqStep
        textPaint.textAlign = Paint.Align.CENTER
        var f = firstFreq
        while (f <= endMhz) {
            val x = xOfMhz(f)
            c.drawLine(x, padT, x, specBottom, gridPaint)
            c.drawText("${f.roundToInt()}", x, specBottom + context.dp(13f), textPaint)
            f += freqStep
        }

        // FPV channel overlay markers + green highlight for cleanest channel when enabled
        if (showOverlay) {
            val bestName = if (cleanestEnabled && bandAnalysis.best?.health == ChannelHealth.CLEAN) bandAnalysis.best?.name else null
            for (ch in bandChannels) {
                if (ch.mhz < startMhz || ch.mhz > endMhz) continue
                val x = xOfMhz(ch.mhz.toDouble())
                val isBest = ch.name == bestName
                if (isBest) {
                    c.drawRect(xOfMhz(ch.mhz - 8.0).coerceAtLeast(padL), padT, xOfMhz(ch.mhz + 8.0).coerceAtMost(padL + pw), specBottom, bestBandFill)
                }
                c.drawLine(x, padT, x, specBottom, if (isBest) bestLinePaint else chLinePaint)
                chTextPaint.color = if (isBest) 0xFF5CE89E.toInt() else K.ACCENT
                c.drawText(ch.name, x, padT - context.dp(4f), chTextPaint)
            }
        }

        // Clipped spectrum plot area
        c.save()
        c.clipRect(padL, padT, padL + pw, specBottom)

        // IMD danger zones
        if (imdEnabled) {
            for (imd in imdList) {
                val x0 = xOfMhz(imd.mhz - 5.0)
                val x1 = xOfMhz(imd.mhz + 5.0)
                val xc = xOfMhz(imd.mhz)
                c.drawRect(x0, padT, x1, specBottom, imdFillPaint)
                c.drawLine(xc, padT, xc, specBottom, imdLinePaint)
                val lbl = if (imd.channel.isNotEmpty()) "IMD ${imd.channel}" else "IMD"
                c.drawText(lbl, xc, padT + context.dp(11f), imdTextPaint)
            }
        }

        if (binCount > 1) {
            // Baseline ghost trace
            baselineBins?.let { base ->
                if (base.size >= binCount) {
                    basePath.reset()
                    for (i in 0 until binCount) {
                        val x = padL + (i.toFloat() / (binCount - 1)) * pw
                        val y = yOfDb(base[i])
                        if (i == 0) basePath.moveTo(x, y) else basePath.lineTo(x, y)
                    }
                    c.drawPath(basePath, basePaint)
                }
            }

            if (peakEnabled) {
                peakPath.reset()
                for (i in 0 until binCount) {
                    val x = padL + (i.toFloat() / (binCount - 1)) * pw
                    val y = yOfDb(peakBins[i])
                    if (i == 0) peakPath.moveTo(x, y) else peakPath.lineTo(x, y)
                }
                c.drawPath(peakPath, peakPaint)
            }

            if (lastFillTop != padT || lastFillBot != specBottom) {
                fillPaint.shader = LinearGradient(0f, padT, 0f, specBottom, 0x555CC8FF, 0x055CC8FF, Shader.TileMode.CLAMP)
                lastFillTop = padT
                lastFillBot = specBottom
            }
            tracePath.reset()
            fillPath.reset()
            fillPath.moveTo(padL, specBottom)
            for (i in 0 until binCount) {
                val x = padL + (i.toFloat() / (binCount - 1)) * pw
                val y = yOfDb(bins[i])
                if (i == 0) tracePath.moveTo(x, y) else tracePath.lineTo(x, y)
                fillPath.lineTo(x, y)
            }
            fillPath.lineTo(padL + pw, specBottom)
            fillPath.close()
            c.drawPath(fillPath, fillPaint)
            c.drawPath(tracePath, tracePaint)

            // Auto peak badges
            val bh = context.dp(15f)
            for (p in peaks) {
                val px = xOfMhz(p.mhz)
                val py = yOfDb(p.db)
                val wide = p.widthMhz > 22.0
                val lbl = "${p.channel.ifEmpty { "${p.mhz.roundToInt()}" }} +${p.snrDb.roundToInt()}"
                val tw = badgeTextPaint.measureText(lbl) + context.dp(8f)
                val bx = (px - tw / 2f).coerceIn(padL + 2f, padL + pw - tw - 2f)
                val by = (py - bh - context.dp(5f)).coerceAtLeast(padT + 2f)
                tmpRect.set(bx, by, bx + tw, by + bh)
                badgeBgPaint.color = if (wide) 0x38FFB547 else 0xDC0F1316.toInt()
                badgeBorderPaint.color = if (wide) K.CAUTION else 0xA65CC8FF.toInt()
                badgeTextPaint.color = if (wide) K.CAUTION else K.TEXT
                c.drawRoundRect(tmpRect, context.dp(4f), context.dp(4f), badgeBgPaint)
                c.drawRoundRect(tmpRect, context.dp(4f), context.dp(4f), badgeBorderPaint)
                c.drawText(lbl, bx + tw / 2f, by + bh * 0.72f, badgeTextPaint)
                badgeBgPaint.color = if (wide) K.CAUTION else K.ACCENT
                c.drawCircle(px, py, context.dp(2.8f), badgeBgPaint)
            }
        }

        markerMhz?.let { m ->
            if (m in startMhz..endMhz) {
                val mx = xOfMhz(m)
                c.drawLine(mx, padT, mx, specBottom, markerPaint)
                dbAt(m)?.let { d -> c.drawCircle(mx, yOfDb(d), context.dp(3.5f), markerDotPaint) }
            }
        }
        c.restore()

        // Waterfall
        c.drawLine(0f, wfTop - 1f, w, wfTop - 1f, dividerPaint)
        wfBitmap?.let { bmp ->
            wfDstRect.set(padL, wfTop, padL + pw, h)
            c.drawBitmap(bmp, wfSrcRect, wfDstRect, null)
        }
        markerMhz?.let { m ->
            if (m in startMhz..endMhz) {
                val mx = xOfMhz(m)
                c.drawLine(mx, wfTop, mx, h, markerPaint)
            }
        }
    }

    @SuppressLint("ClickableViewAccessibility")
    override fun onTouchEvent(e: MotionEvent): Boolean {
        if (e.actionMasked == MotionEvent.ACTION_DOWN || e.actionMasked == MotionEvent.ACTION_MOVE) {
            if (barsMode) {
                val bars = bandAnalysis.bars
                if (bars.isNotEmpty()) {
                    val pad = context.dp(12f)
                    val idx = (((e.x - pad) / max(1f, width - pad * 2)) * bars.size).toInt().coerceIn(0, bars.size - 1)
                    val mhz = bars[idx].mhz.toDouble()
                    markerMhz = mhz
                    onMarker(mhz)
                    invalidate()
                }
                return true
            }
            val pw = max(10f, width - padL - padR)
            val x = (e.x - padL).coerceIn(0f, pw)
            val mhz = startMhz + (x / pw) * (endMhz - startMhz)
            markerMhz = mhz
            onMarker(mhz)
            invalidate()
            return true
        }
        return super.onTouchEvent(e)
    }
}
