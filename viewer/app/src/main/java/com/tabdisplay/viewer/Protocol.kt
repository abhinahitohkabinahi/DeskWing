package com.tabdisplay.viewer

import java.io.DataInputStream
import java.io.OutputStream
import java.nio.ByteBuffer
import java.nio.ByteOrder
import kotlin.math.min
import kotlin.math.roundToInt

object Protocol {
    const val MAGIC: Short = 0x5444 // "TD"
    const val VERSION: Byte = 1
    const val HEADER_SIZE = 24
    const val MAX_CONTROL_PAYLOAD = 4096
    const val MAX_AUDIO_PAYLOAD = 65536
    const val MAX_VIDEO_PAYLOAD = 16 * 1024 * 1024

    const val MSG_HELLO: Byte = 0x01
    const val MSG_PAIR_REQUEST: Byte = 0x02
    const val MSG_PAIR_RESPONSE: Byte = 0x03
    const val MSG_MODE_SET: Byte = 0x04
    const val MSG_AVC_CONFIG: Byte = 0x05
    const val MSG_VIDEO_FRAME: Byte = 0x06
    const val MSG_IDR_REQUEST: Byte = 0x07
    const val MSG_HEARTBEAT: Byte = 0x08
    const val MSG_INPUT_EVENT: Byte = 0x09
    const val MSG_FEEDBACK: Byte = 0x0A
    const val MSG_CLOSE: Byte = 0x0B
    const val MSG_SCREEN_BLANK: Byte = 0x0C
    const val MSG_AUTH_CHALLENGE: Byte = 0x0D
    const val MSG_AUTH_PROOF: Byte = 0x0E
    const val MSG_KEY_EVENT: Byte = 0x0F
    const val MSG_CLIPBOARD_SYNC: Byte = 0x10
    const val MSG_AUDIO_CONFIG: Byte = 0x11
    const val MSG_AUDIO_FRAME: Byte = 0x12

    const val INPUT_MOVE: Byte = 0
    const val INPUT_DOWN: Byte = 1
    const val INPUT_UP: Byte = 2
    const val INPUT_RIGHT_CLICK: Byte = 3
    const val INPUT_SCROLL: Byte = 4
    const val INPUT_CANCEL_ALL: Byte = 5

    const val KEY_UP: Byte = 0
    const val KEY_DOWN: Byte = 1
    const val KEY_UNICODE: Byte = 2

    const val MOD_CTRL: Byte = 1
    const val MOD_SHIFT: Byte = 2
    const val MOD_ALT: Byte = 4
    const val MOD_WIN: Byte = 8

    enum class TouchMode(val label: String) {
        VIEW_ONLY("View only"),
        DIRECT_TOUCH("Direct touch"),
        TRACKPAD("Trackpad")
    }

    data class Header(
        val type: Byte,
        val payloadLen: Int,
        val sequence: Int,
        val modeGen: Int,
        val timestampUs: Long
    )

    data class ModeSet(
        val width: Int,
        val height: Int,
        val refreshHz: Int,
        val codec: Int
    )

    data class AudioConfig(
        val sampleRate: Int,
        val channels: Int,
        val bitsPerSample: Int
    )

    enum class VideoScaleMode(val label: String) {
        FIT("Fit"),
        FILL("Fill")
    }

    fun readPacket(input: DataInputStream): Pair<Header, ByteArray>? {
        val hdrBytes = ByteArray(HEADER_SIZE)
        val firstByte = input.read()
        if (firstByte < 0) return null // Clean stream EOF at packet boundary
        hdrBytes[0] = firstByte.toByte()
        input.readFully(hdrBytes, 1, HEADER_SIZE - 1)
        val bb = ByteBuffer.wrap(hdrBytes).order(ByteOrder.BIG_ENDIAN)
        val magic = bb.short
        val version = bb.get()
        val type = bb.get()
        val payloadLen = bb.int
        val sequence = bb.int
        val modeGen = bb.int
        val timestampUs = bb.long

        if (magic != MAGIC || version != VERSION || payloadLen < 0) return null
        val maxAllowed = when (type) {
            MSG_VIDEO_FRAME, MSG_AVC_CONFIG -> MAX_VIDEO_PAYLOAD
            MSG_AUDIO_FRAME -> MAX_AUDIO_PAYLOAD
            else -> MAX_CONTROL_PAYLOAD
        }
        if (payloadLen > maxAllowed) return null

        val payload = ByteArray(payloadLen)
        if (payloadLen > 0) {
            input.readFully(payload)
        }
        return Header(type, payloadLen, sequence, modeGen, timestampUs) to payload
    }

    fun buildPacket(type: Byte, seq: Int, modeGen: Int, timestampUs: Long, payload: ByteArray = ByteArray(0)): ByteArray {
        val bb = ByteBuffer.allocate(HEADER_SIZE + payload.size).order(ByteOrder.BIG_ENDIAN)
        bb.putShort(MAGIC)
        bb.put(VERSION)
        bb.put(type)
        bb.putInt(payload.size)
        bb.putInt(seq)
        bb.putInt(modeGen)
        bb.putLong(timestampUs)
        if (payload.isNotEmpty()) bb.put(payload)
        return bb.array()
    }

    fun writePacket(out: OutputStream, type: Byte, seq: Int, modeGen: Int, timestampUs: Long, payload: ByteArray = ByteArray(0)) {
        out.write(buildPacket(type, seq, modeGen, timestampUs, payload))
        out.flush()
    }

    fun decodeModeSet(payload: ByteArray): ModeSet? {
        if (payload.size != 8) return null
        val bb = ByteBuffer.wrap(payload).order(ByteOrder.BIG_ENDIAN)
        val w = bb.short.toInt() and 0xFFFF
        val h = bb.short.toInt() and 0xFFFF
        val hz = bb.short.toInt() and 0xFFFF
        val codec = bb.short.toInt() and 0xFFFF
        if (w == 0 || h == 0 || hz == 0) return null
        return ModeSet(w, h, hz, codec)
    }

    fun encodeInputEvent(action: Byte, pointerId: Byte, normX: Int, normY: Int, scrollX: Short = 0, scrollY: Short = 0): ByteArray {
        val bb = ByteBuffer.allocate(10).order(ByteOrder.BIG_ENDIAN)
        bb.put(action)
        bb.put(pointerId)
        bb.putShort(normX.coerceIn(0, 65535).toShort())
        bb.putShort(normY.coerceIn(0, 65535).toShort())
        bb.putShort(scrollX)
        bb.putShort(scrollY)
        return bb.array()
    }

    fun encodeFeedback(frameSeq: Int, modeGen: Int, sessionId: Long): ByteArray {
        val bb = ByteBuffer.allocate(16).order(ByteOrder.BIG_ENDIAN)
        bb.putInt(frameSeq)
        bb.putInt(modeGen)
        bb.putLong(sessionId)
        return bb.array()
    }

    fun encodeKeyEvent(action: Byte, modifiers: Byte, vkCode: Int, unicodeChar: Int = 0): ByteArray {
        val bb = ByteBuffer.allocate(8).order(ByteOrder.BIG_ENDIAN)
        bb.put(action)
        bb.put(modifiers)
        bb.putShort(vkCode.coerceIn(0, 65535).toShort())
        bb.putInt(unicodeChar)
        return bb.array()
    }

    fun decodeAudioConfig(payload: ByteArray): AudioConfig? {
        if (payload.size != 8) return null
        val bb = ByteBuffer.wrap(payload).order(ByteOrder.BIG_ENDIAN)
        val rate = bb.int
        val ch = bb.short.toInt() and 0xFFFF
        val bits = bb.short.toInt() and 0xFFFF
        if (rate <= 0 || ch <= 0 || bits <= 0) return null
        return AudioConfig(rate, ch, bits)
    }

    fun applyTrackpadDelta(
        cursorX: Int,
        cursorY: Int,
        dxPx: Float,
        dyPx: Float,
        surfaceW: Float,
        surfaceH: Float,
        sensitivity: Float = 1.6f
    ): Pair<Int, Int> {
        if (surfaceW <= 0f || surfaceH <= 0f) return cursorX to cursorY
        val deltaNormX = (dxPx * sensitivity / surfaceW) * 65535f
        val deltaNormY = (dyPx * sensitivity / surfaceH) * 65535f
        val nx = (cursorX + deltaNormX.roundToInt()).coerceIn(0, 65535)
        val ny = (cursorY + deltaNormY.roundToInt()).coerceIn(0, 65535)
        return nx to ny
    }

    fun normalizeTouch(
        touchX: Float, touchY: Float,
        surfaceW: Float, surfaceH: Float,
        videoW: Float, videoH: Float
    ): Pair<Int, Int>? {
        if (surfaceW <= 0f || surfaceH <= 0f || videoW <= 0f || videoH <= 0f) return null
        val scale = min(surfaceW / videoW, surfaceH / videoH)
        val rectW = videoW * scale
        val rectH = videoH * scale
        val rectX = (surfaceW - rectW) * 0.5f
        val rectY = (surfaceH - rectH) * 0.5f
        if (touchX < rectX || touchX > rectX + rectW || touchY < rectY || touchY > rectY + rectH) {
            return null
        }
        val u = (touchX - rectX) / rectW
        val v = (touchY - rectY) / rectH
        return (u * 65535f).roundToInt().coerceIn(0, 65535) to
            (v * 65535f).roundToInt().coerceIn(0, 65535)
    }
}
