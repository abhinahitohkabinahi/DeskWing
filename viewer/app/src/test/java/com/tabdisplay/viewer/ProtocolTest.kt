package com.tabdisplay.viewer

import org.junit.Assert.*
import org.junit.Test
import java.io.ByteArrayInputStream
import java.io.DataInputStream

class ProtocolTest {
    @Test
    fun headerRoundTripAndBoundsCheck() {
        val payload = byteArrayOf(1, 2, 3, 4)
        val pkt = Protocol.buildPacket(Protocol.MSG_INPUT_EVENT, 7, 2, 123456789L, payload)
        val parsed = Protocol.readPacket(DataInputStream(ByteArrayInputStream(pkt)))
        assertNotNull(parsed)
        assertEquals(Protocol.MSG_INPUT_EVENT, parsed!!.first.type)
        assertEquals(7, parsed.first.sequence)
        assertEquals(2, parsed.first.modeGen)
        assertEquals(123456789L, parsed.first.timestampUs)
        assertArrayEquals(payload, parsed.second)
    }

    @Test
    fun rejectsBlackBarTouchesAndNormalizesCenter() {
        // 16:10 video (2560x1600) in 1920x1080 surface -> pillarboxed at x=[96..1824]
        assertNull(Protocol.normalizeTouch(50f, 540f, 1920f, 1080f, 2560f, 1600f))
        assertNull(Protocol.normalizeTouch(1850f, 540f, 1920f, 1080f, 2560f, 1600f))

        val center = Protocol.normalizeTouch(960f, 540f, 1920f, 1080f, 2560f, 1600f)
        assertNotNull(center)
        assertTrue(kotlin.math.abs(center!!.first - 32768) <= 1)
        assertTrue(kotlin.math.abs(center.second - 32768) <= 1)
    }

    @Test
    fun rejectsOversizedControlPayload() {
        val bad = Protocol.buildPacket(Protocol.MSG_HEARTBEAT, 1, 1, 0L, ByteArray(0))
        // Patch payloadLen = 5000 (> MAX_CONTROL_PAYLOAD=4096)
        bad[4] = 0x00; bad[5] = 0x00; bad[6] = 0x13; bad[7] = 0x88.toByte()
        assertNull(Protocol.readPacket(DataInputStream(ByteArrayInputStream(bad))))
    }

    @Test
    fun handlesGracefulCloseAndCleanEof() {
        val closePkt = Protocol.buildPacket(Protocol.MSG_CLOSE, 9, 1, 500L, ByteArray(0))
        val stream = DataInputStream(ByteArrayInputStream(closePkt))
        val parsed = Protocol.readPacket(stream)
        assertNotNull(parsed)
        assertEquals(Protocol.MSG_CLOSE, parsed!!.first.type)
        // Next read at packet boundary returns null (clean EOF, no EOFException)
        assertNull(Protocol.readPacket(stream))
    }

    @Test(expected = java.io.EOFException::class)
    fun throwsEofOnTruncatedPayload() {
        val pkt = Protocol.buildPacket(Protocol.MSG_INPUT_EVENT, 1, 1, 0L, byteArrayOf(1, 2, 3, 4))
        val truncated = pkt.copyOf(pkt.size - 2)
        Protocol.readPacket(DataInputStream(ByteArrayInputStream(truncated)))
    }

    @Test
    fun encodesFeedbackAndAuthPacketsDeterministically() {
        val fb = Protocol.encodeFeedback(frameSeq = 42, modeGen = 3, sessionId = 987654321L)
        assertEquals(16, fb.size)
        val pkt = Protocol.buildPacket(Protocol.MSG_FEEDBACK, 10, 3, 1000L, fb)
        val parsed = Protocol.readPacket(DataInputStream(ByteArrayInputStream(pkt)))
        assertNotNull(parsed)
        assertEquals(Protocol.MSG_FEEDBACK, parsed!!.first.type)
        assertArrayEquals(fb, parsed.second)

        val pairBytes = "chal123|dev1|Tab|keyhex|0".toByteArray(Charsets.UTF_8)
        val pairPkt = Protocol.buildPacket(Protocol.MSG_PAIR_REQUEST, 1, 1, 0L, pairBytes)
        val pairParsed = Protocol.readPacket(DataInputStream(ByteArrayInputStream(pairPkt)))
        assertEquals(Protocol.MSG_PAIR_REQUEST, pairParsed!!.first.type)
        assertEquals("chal123|dev1|Tab|keyhex|0", String(pairParsed.second, Charsets.UTF_8))
    }

    @Test
    fun supportsImmediateReconnectAfterGracefulClose() {
        val stream1 = DataInputStream(
            ByteArrayInputStream(
                Protocol.buildPacket(Protocol.MSG_MODE_SET, 1, 1, 55L, byteArrayOf(0x0A, 0x00, 0x06, 0x40, 0x00, 0x3C, 0x00, 0x01)) +
                    Protocol.buildPacket(Protocol.MSG_CLOSE, 2, 1, 56L)
            )
        )
        assertEquals(Protocol.MSG_MODE_SET, Protocol.readPacket(stream1)!!.first.type)
        assertEquals(Protocol.MSG_CLOSE, Protocol.readPacket(stream1)!!.first.type)
        assertNull(Protocol.readPacket(stream1))

        val stream2 = DataInputStream(
            ByteArrayInputStream(Protocol.buildPacket(Protocol.MSG_AUTH_CHALLENGE, 1, 1, 0L, "fresh".toByteArray()))
        )
        val p2 = Protocol.readPacket(stream2)
        assertNotNull(p2)
        assertEquals(Protocol.MSG_AUTH_CHALLENGE, p2!!.first.type)
        assertEquals("fresh", String(p2.second, Charsets.UTF_8))
    }

    @Test
    fun encodesKeyEventAndAudioConfigAndTrackpadDelta() {
        val kp = Protocol.encodeKeyEvent(Protocol.KEY_UNICODE, Protocol.MOD_CTRL, 0, 'A'.code)
        assertEquals(8, kp.size)
        val kpPkt = Protocol.buildPacket(Protocol.MSG_KEY_EVENT, 3, 1, 99L, kp)
        val kpParsed = Protocol.readPacket(DataInputStream(ByteArrayInputStream(kpPkt)))
        assertNotNull(kpParsed)
        assertEquals(Protocol.MSG_KEY_EVENT, kpParsed!!.first.type)
        assertArrayEquals(kp, kpParsed.second)

        val acBytes = byteArrayOf(0x00, 0x00, 0xBB.toByte(), 0x80.toByte(), 0x00, 0x02, 0x00, 0x10)
        val ac = Protocol.decodeAudioConfig(acBytes)
        assertNotNull(ac)
        assertEquals(48000, ac!!.sampleRate)
        assertEquals(2, ac.channels)
        assertEquals(16, ac.bitsPerSample)

        val moved = Protocol.applyTrackpadDelta(32768, 32768, 100f, -50f, 2000f, 1000f, 1.0f)
        assertTrue(moved.first > 32768)
        assertTrue(moved.second < 32768)
        val clamped = Protocol.applyTrackpadDelta(65500, 10, 5000f, -5000f, 1000f, 1000f, 1.0f)
        assertEquals(65535, clamped.first)
        assertEquals(0, clamped.second)
    }
}
