package com.tabdisplay.viewer

import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.InetSocketAddress
import java.net.SocketTimeoutException
import java.security.MessageDigest
import java.security.cert.X509Certificate
import java.util.concurrent.atomic.AtomicBoolean
import javax.net.ssl.SSLContext
import javax.net.ssl.SSLSocket
import javax.net.ssl.X509TrustManager
import kotlin.concurrent.thread

object LanDiscovery {
    const val DISCOVERY_PORT = 28261

    fun startListening(
        running: AtomicBoolean,
        onHostSeen: (DiscoveredHost) -> Unit
    ): Thread {
        return thread(name = "DeskWingLanDiscovery", isDaemon = true) {
            var sock: DatagramSocket? = null
            try {
                sock = DatagramSocket(null).apply {
                    reuseAddress = true
                    broadcast = true
                    soTimeout = 1000
                    bind(InetSocketAddress(DISCOVERY_PORT))
                }
                val buf = ByteArray(1024)
                while (running.get()) {
                    try {
                        val pkt = DatagramPacket(buf, buf.size)
                        sock.receive(pkt)
                        val msg = String(pkt.data, 0, pkt.length, Charsets.UTF_8).trim()
                        val parts = msg.split("|")
                        if (parts.size >= 4 && parts[0] == "DESKWING1") {
                            val name = parts[1].ifBlank { "Windows PC" }
                            val port = parts[2].toIntOrNull() ?: 28260
                            val fpPrefix = parts[3].lowercase()
                            val ip = pkt.address?.hostAddress ?: continue
                            onHostSeen(
                                DiscoveredHost(
                                    id = "lan-$ip:$port",
                                    name = "$name (LAN TLS)",
                                    ip = ip,
                                    port = port,
                                    transportLabel = "LAN Wi-Fi mTLS",
                                    isTls = true,
                                    fingerprintPrefix = fpPrefix
                                )
                            )
                        }
                    } catch (_: SocketTimeoutException) {
                    }
                }
            } catch (_: Throwable) {
            } finally {
                try { sock?.close() } catch (_: Throwable) {}
            }
        }
    }

    fun connectPinnedTls(
        ip: String,
        port: Int,
        expectedFingerprintPrefix: String,
        timeoutMs: Int = 4000
    ): Pair<SSLSocket, String> {
        var capturedFp = ""
        val trustManager = object : X509TrustManager {
            override fun checkClientTrusted(chain: Array<out X509Certificate>?, authType: String?) {}
            override fun checkServerTrusted(chain: Array<out X509Certificate>?, authType: String?) {
                val leaf = chain?.firstOrNull()
                    ?: throw javax.net.ssl.SSLPeerUnverifiedException("Empty server certificate chain")
                val digest = MessageDigest.getInstance("SHA-256").digest(leaf.encoded)
                val fpHex = digest.joinToString("") { "%02x".format(it) }
                capturedFp = fpHex
                val cleanPrefix = expectedFingerprintPrefix.trim().lowercase()
                if (cleanPrefix.isNotEmpty() && !fpHex.startsWith(cleanPrefix)) {
                    throw javax.net.ssl.SSLPeerUnverifiedException(
                        "Host certificate fingerprint mismatch (${fpHex.take(12)} vs $cleanPrefix)"
                    )
                }
            }
            override fun getAcceptedIssuers(): Array<X509Certificate> = emptyArray()
        }

        val ctx = SSLContext.getInstance("TLS")
        ctx.init(null, arrayOf(trustManager), java.security.SecureRandom())
        val sock = ctx.socketFactory.createSocket() as SSLSocket
        sock.tcpNoDelay = true
        sock.connect(InetSocketAddress(ip, port), timeoutMs)
        sock.startHandshake()
        return sock to capturedFp
    }
}
