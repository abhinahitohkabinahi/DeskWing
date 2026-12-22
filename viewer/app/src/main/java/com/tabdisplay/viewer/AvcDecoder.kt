package com.tabdisplay.viewer

import android.media.MediaCodec
import android.media.MediaCodecList
import android.media.MediaFormat
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.util.Log
import android.view.Surface
import java.nio.ByteBuffer
import java.util.concurrent.atomic.AtomicLong

class AvcDecoder {
    private var codec: MediaCodec? = null
    private var width: Int = 2560
    private var height: Int = 1600
    private var configured = false
    private var csdBuffer: ByteArray? = null
    private var waitingForIdr = true
    private val codecGen = AtomicLong(0)

    val renderedFrameCount = AtomicLong(0)
    val droppedBeforeIdrCount = AtomicLong(0)

    @Synchronized
    fun queryHardwareSupport(w: Int, h: Int, fps: Int): String {
        val list = MediaCodecList(MediaCodecList.REGULAR_CODECS)
        for (info in list.codecInfos) {
            if (info.isEncoder) continue
            if (!info.supportedTypes.any { it.equals(MediaFormat.MIMETYPE_VIDEO_AVC, ignoreCase = true) }) continue
            val caps = info.getCapabilitiesForType(MediaFormat.MIMETYPE_VIDEO_AVC).videoCapabilities
            if (caps.areSizeAndRateSupported(w, h, fps.toDouble())) {
                return info.name
            }
        }
        return "Software/Fallback"
    }

    @Synchronized
    fun configure(surface: Surface, w: Int, h: Int, csd: ByteArray?, onFrameRendered: ((Long) -> Unit)? = null) {
        release(clearCsd = false)
        val myCodecGen = codecGen.incrementAndGet()
        width = w
        height = h
        if (csd != null && csd.isNotEmpty()) {
            csdBuffer = csd
        }

        val format = MediaFormat.createVideoFormat(MediaFormat.MIMETYPE_VIDEO_AVC, w, h).apply {
            setInteger(MediaFormat.KEY_MAX_INPUT_SIZE, w * h)
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                setInteger(MediaFormat.KEY_LOW_LATENCY, 1)
            }
            csdBuffer?.let {
                setByteBuffer("csd-0", ByteBuffer.wrap(it))
            }
        }

        val decoder = MediaCodec.createDecoderByType(MediaFormat.MIMETYPE_VIDEO_AVC)
        decoder.setOnFrameRenderedListener({ _, presentationTimeUs, _ ->
            if (codecGen.get() != myCodecGen) return@setOnFrameRenderedListener
            renderedFrameCount.incrementAndGet()
            onFrameRendered?.invoke(presentationTimeUs)
        }, Handler(Looper.getMainLooper()))
        decoder.configure(format, surface, null, 0)
        decoder.start()
        codec = decoder
        configured = true
        waitingForIdr = true
        Log.i("AvcDecoder", "Configured ${decoder.name} for ${w}x${h}")
    }

    @Synchronized
    fun updateCsd(csd: ByteArray) {
        csdBuffer = csd
    }

    @Synchronized
    fun decodeFrame(annexB: ByteArray, isIdr: Boolean, ptsUs: Long): Int {
        val dec = codec ?: return 0
        if (!configured) return 0
        if (waitingForIdr && !isIdr) {
            droppedBeforeIdrCount.incrementAndGet()
            return 0
        }
        if (isIdr) waitingForIdr = false

        val inIdx = dec.dequeueInputBuffer(5000)
        if (inIdx >= 0) {
            val inBuf = dec.getInputBuffer(inIdx) ?: return 0
            inBuf.clear()
            inBuf.put(annexB)
            dec.queueInputBuffer(inIdx, 0, annexB.size, ptsUs, 0)
        }

        val info = MediaCodec.BufferInfo()
        var releasedCount = 0
        while (true) {
            val outIdx = dec.dequeueOutputBuffer(info, 0)
            if (outIdx >= 0) {
                dec.releaseOutputBuffer(outIdx, true)
                releasedCount++
            } else {
                break
            }
        }
        return releasedCount
    }

    @Synchronized
    fun release(clearCsd: Boolean = false) {
        codecGen.incrementAndGet()
        try {
            codec?.stop()
        } catch (_: Throwable) {
        }
        try {
            codec?.release()
        } catch (_: Throwable) {
        }
        codec = null
        configured = false
        waitingForIdr = true
        if (clearCsd) {
            csdBuffer = null
        }
    }
}
