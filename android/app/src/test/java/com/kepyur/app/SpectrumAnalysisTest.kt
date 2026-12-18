package com.kepyur.app

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import kotlin.math.exp
import kotlin.math.max

class SpectrumAnalysisTest {
    private val raceband = listOf(
        Channel("R1", 5658), Channel("R2", 5695), Channel("R3", 5732), Channel("R4", 5769),
        Channel("R5", 5806), Channel("R6", 5843), Channel("R7", 5880), Channel("R8", 5917),
    )

    private fun makeSweep(startMhz: Double, endMhz: Double, n: Int, floorDb: Float, humps: List<Pair<Double, Float>>): FloatArray {
        val bins = FloatArray(n) { floorDb }
        val span = endMhz - startMhz
        for (i in 0 until n) {
            val f = startMhz + (i.toDouble() / (n - 1)) * span
            for ((mhz, snr) in humps) {
                val d = (f - mhz) / 3.5
                bins[i] = max(bins[i], floorDb + (snr * exp(-0.5 * d * d)).toFloat())
            }
        }
        return bins
    }

    @Test
    fun detectsPeaksAndImdAndCleanestChannel() {
        val bins = makeSweep(5640.0, 5960.0, 641, -80f, listOf(5658.0 to 28f, 5732.0 to 24f))
        val peaks = detectRfPeaks(bins, bins.size, 5640.0, 5960.0, -80f, raceband)
        assertEquals(2, peaks.size)
        assertEquals("R1", peaks[0].channel)
        assertEquals("R3", peaks[1].channel)

        val imd = computeImdProducts(peaks, 5640.0, 5960.0, raceband)
        assertEquals(1, imd.size)
        assertEquals("R5", imd[0].channel)

        val analysis = analyzeBandChannels(bins, bins, bins.size, 5640.0, 5960.0, -80f, raceband, imd)
        assertEquals(8, analysis.bars.size)
        assertEquals(ChannelHealth.BUSY, analysis.bars.first { it.name == "R1" }.health)
        assertEquals(ChannelHealth.IMD, analysis.bars.first { it.name == "R5" }.health)
        assertEquals(ChannelHealth.CLEAN, analysis.best?.health)
    }

    @Test
    fun detectsNewSignalAboveBaseline() {
        val base = makeSweep(5640.0, 5960.0, 641, -80f, listOf(5658.0 to 25f))
        val now = makeSweep(5640.0, 5960.0, 641, -80f, listOf(5658.0 to 25f, 5843.0 to 22f))
        val alerts = detectBaselineAlerts(now, base, now.size, 5640.0, 5960.0, raceband, 10f)
        assertEquals(1, alerts.size)
        assertEquals("R6", alerts[0].channel)
        assertTrue(alerts[0].deltaDb > 20f)
    }
}
