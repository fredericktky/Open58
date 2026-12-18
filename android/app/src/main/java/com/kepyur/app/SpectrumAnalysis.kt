package com.kepyur.app

import kotlin.math.abs
import kotlin.math.ceil
import kotlin.math.floor
import kotlin.math.max
import kotlin.math.min
import kotlin.math.roundToInt

data class WifiChannel5G(val ch: Int, val mhz: Int, val bw: Int = 20, val unii3: Boolean = false)

val WIFI_5GHZ_CHANNELS = listOf(
    WifiChannel5G(100, 5500),
    WifiChannel5G(104, 5520),
    WifiChannel5G(108, 5540),
    WifiChannel5G(112, 5560),
    WifiChannel5G(116, 5580),
    WifiChannel5G(120, 5600),
    WifiChannel5G(124, 5620),
    WifiChannel5G(128, 5640),
    WifiChannel5G(132, 5660),
    WifiChannel5G(136, 5680),
    WifiChannel5G(140, 5700),
    WifiChannel5G(144, 5720),
    WifiChannel5G(149, 5745, 20, true),
    WifiChannel5G(153, 5765, 20, true),
    WifiChannel5G(157, 5785, 20, true),
    WifiChannel5G(161, 5805, 20, true),
    WifiChannel5G(165, 5825, 20, true),
)

data class RfPeak(val mhz: Double, val db: Float, val snrDb: Float, val widthMhz: Double, val channel: String)
data class ImdProduct(val mhz: Double, val channel: String, val sources: String)

enum class ChannelHealth { CLEAN, FAIR, BUSY, IMD }

data class ChannelBar(
    val name: String,
    val mhz: Int,
    val avgDb: Float,
    val maxDb: Float,
    val peakHoldDb: Float,
    val snrDb: Float,
    val imd: ImdProduct?,
    val score: Double,
    val health: ChannelHealth,
)

data class BandAnalysis(val bars: List<ChannelBar>, val best: ChannelBar?)
data class BaselineAlert(val mhz: Double, val deltaDb: Float, val db: Float, val channel: String)

private fun smooth3(arr: FloatArray, count: Int): FloatArray {
    if (count < 3) return arr.copyOf(count)
    val out = FloatArray(count)
    out[0] = arr[0]
    out[count - 1] = arr[count - 1]
    for (i in 1 until count - 1) {
        out[i] = (arr[i - 1] + arr[i] + arr[i + 1]) / 3f
    }
    return out
}

fun detectRfPeaks(
    bins: FloatArray,
    count: Int,
    startMhz: Double,
    endMhz: Double,
    floorDb: Float,
    channels: List<Channel>,
    thresholdDb: Float = 9f,
    minSepMhz: Double = 12.0,
    maxPeaks: Int = 8,
): List<RfPeak> {
    if (count < 3 || endMhz <= startMhz) return emptyList()
    val stepMhz = (endMhz - startMhz) / (count - 1)
    val s = smooth3(bins, count)
    val minVal = floorDb + thresholdDb
    val raw = ArrayList<RfPeak>()
    for (i in 1 until count - 1) {
        if (s[i] >= minVal && s[i] >= s[i - 1] && s[i] >= s[i + 1]) {
            val half = s[i] - 6f
            var l = i
            while (l > 0 && s[l] > half) l--
            var r = i
            while (r < count - 1 && s[r] > half) r++
            val mhz = startMhz + i * stepMhz
            raw.add(RfPeak(mhz, bins[i], s[i] - floorDb, max(stepMhz, (r - l) * stepMhz), ""))
        }
    }
    raw.sortByDescending { it.snrDb }
    val kept = ArrayList<RfPeak>()
    for (p in raw) {
        if (kept.any { abs(it.mhz - p.mhz) < minSepMhz }) continue
        val ch = nearestChannel(channels, p.mhz)
        val chName = if (ch != null && abs(ch.mhz - p.mhz) <= 5.0) ch.name else ""
        kept.add(p.copy(channel = chName))
        if (kept.size >= maxPeaks) break
    }
    return kept
}

fun computeImdProducts(
    peaks: List<RfPeak>,
    startMhz: Double,
    endMhz: Double,
    channels: List<Channel>,
): List<ImdProduct> {
    val strong = peaks.filter { it.snrDb >= 10f }.take(6)
    if (strong.size < 2) return emptyList()
    fun labelOf(p: RfPeak) = p.channel.ifEmpty { "${p.mhz.roundToInt()}" }
    val out = ArrayList<ImdProduct>()
    for (i in strong.indices) {
        for (j in i + 1 until strong.size) {
            val a = strong[i]; val b = strong[j]
            val pair = "${labelOf(a)}+${labelOf(b)}"
            for (f in doubleArrayOf(2.0 * a.mhz - b.mhz, 2.0 * b.mhz - a.mhz)) {
                if (f < startMhz || f > endMhz) continue
                if (abs(f - a.mhz) < 6.0 || abs(f - b.mhz) < 6.0) continue
                val idx = out.indexOfFirst { abs(it.mhz - f) <= 4.0 }
                if (idx >= 0) {
                    val cur = out[idx]
                    if (!cur.sources.contains(pair)) out[idx] = cur.copy(sources = "${cur.sources}, $pair")
                } else {
                    val ch = nearestChannel(channels, f)
                    val chName = if (ch != null && abs(ch.mhz - f) <= 6.0) ch.name else ""
                    out.add(ImdProduct(f, chName, pair))
                }
            }
        }
    }
    out.sortBy { it.mhz }
    return out
}

fun analyzeBandChannels(
    bins: FloatArray,
    peakBins: FloatArray?,
    count: Int,
    startMhz: Double,
    endMhz: Double,
    floorDb: Float,
    bandChannels: List<Channel>,
    imdList: List<ImdProduct>,
): BandAnalysis {
    if (count < 2 || bandChannels.isEmpty() || endMhz <= startMhz) return BandAnalysis(emptyList(), null)
    val span = endMhz - startMhz
    val hasPeak = peakBins != null && peakBins.size >= count
    val halfBw = 8.0
    val bars = ArrayList<ChannelBar>()

    for (ch in bandChannels) {
        if (ch.mhz < startMhz || ch.mhz > endMhz) continue
        val i0 = max(0, floor(((ch.mhz - halfBw - startMhz) / span) * (count - 1)).toInt())
        val i1 = min(count - 1, ceil(((ch.mhz + halfBw - startMhz) / span) * (count - 1)).toInt())
        var sum = 0.0
        var cnt = 0
        var maxDb = Float.NEGATIVE_INFINITY
        var pkDb = Float.NEGATIVE_INFINITY
        for (i in i0..i1) {
            val v = bins[i]
            sum += v
            cnt++
            if (v > maxDb) maxDb = v
            if (hasPeak && peakBins!![i] > pkDb) pkDb = peakBins[i]
        }
        if (cnt == 0) continue
        val avgDb = (sum / cnt).toFloat()
        val snrDb = maxDb - floorDb
        val avgAbove = avgDb - floorDb
        val imd = imdList.firstOrNull { abs(it.mhz - ch.mhz) <= 9.0 }
        val score = avgAbove * 0.65 + snrDb * 0.35 + if (imd != null) 18.0 else 0.0
        val health = when {
            snrDb >= 10f -> ChannelHealth.BUSY
            imd != null -> ChannelHealth.IMD
            snrDb < 5f && avgAbove < 3f -> ChannelHealth.CLEAN
            else -> ChannelHealth.FAIR
        }
        bars.add(ChannelBar(ch.name, ch.mhz, avgDb, maxDb, if (hasPeak) pkDb else maxDb, snrDb, imd, score, health))
    }
    val best = bars.minByOrNull { it.score }
    return BandAnalysis(bars, best)
}

fun detectBaselineAlerts(
    bins: FloatArray,
    baselineBins: FloatArray?,
    count: Int,
    startMhz: Double,
    endMhz: Double,
    channels: List<Channel>,
    thresholdDb: Float = 10f,
): List<BaselineAlert> {
    if (baselineBins == null || baselineBins.size < count || count < 3 || endMhz <= startMhz) return emptyList()
    val stepMhz = (endMhz - startMhz) / (count - 1)
    val diff = FloatArray(count) { i -> bins[i] - baselineBins[i] }
    val s = smooth3(diff, count)
    val raw = ArrayList<BaselineAlert>()
    for (i in 1 until count - 1) {
        if (s[i] >= thresholdDb && s[i] >= s[i - 1] && s[i] >= s[i + 1]) {
            raw.add(BaselineAlert(startMhz + i * stepMhz, s[i], bins[i], ""))
        }
    }
    raw.sortByDescending { it.deltaDb }
    val kept = ArrayList<BaselineAlert>()
    for (r in raw) {
        if (kept.any { abs(it.mhz - r.mhz) < 12.0 }) continue
        val ch = nearestChannel(channels, r.mhz)
        val chName = if (ch != null && abs(ch.mhz - r.mhz) <= 5.0) ch.name else ""
        kept.add(r.copy(channel = chName))
        if (kept.size >= 3) break
    }
    return kept
}
