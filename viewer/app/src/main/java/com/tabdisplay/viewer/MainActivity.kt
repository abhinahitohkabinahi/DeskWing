package com.tabdisplay.viewer

import android.annotation.SuppressLint
import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import android.os.Build
import android.os.Bundle
import android.provider.Settings
import android.util.Log
import android.view.KeyEvent as AndroidKeyEvent
import android.view.MotionEvent
import android.view.Surface
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.WindowManager
import androidx.activity.ComponentActivity
import androidx.activity.OnBackPressedCallback
import androidx.activity.compose.setContent
import androidx.compose.animation.AnimatedVisibility
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.viewinterop.AndroidView
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat
import java.io.DataInputStream
import java.io.EOFException
import java.io.OutputStream
import java.net.ConnectException
import java.net.InetSocketAddress
import java.net.Socket
import java.net.SocketTimeoutException
import java.net.UnknownHostException
import java.security.SecureRandom
import java.util.concurrent.ArrayBlockingQueue
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicInteger
import java.util.concurrent.atomic.AtomicLong
import javax.net.ssl.SSLException
import kotlin.concurrent.thread
import kotlin.math.abs
import kotlin.math.roundToInt

// Ink & Pearl Studio Tokens
private val InkCanvas = Color(0xFF0B0F17)
private val InkSurface = Color(0xFF141A24)
private val InkSurfaceAlt = Color(0xFF1B2332)
private val InkBorder = Color(0xFF273244)
private val PearlText = Color(0xFFF5F7FB)
private val PearlSecondary = Color(0xFF9AA8BE)
private val CobaltAction = Color(0xFF3467E0)
private val CobaltDeep = Color(0xFF1D4AB8)
private val StatusGreen = Color(0xFF22C55E)
private val StatusAmber = Color(0xFFF59E0B)
private val StatusRed = Color(0xFFEF4444)

data class DiscoveredHost(
    val id: String,
    val name: String,
    val ip: String,
    val port: Int,
    val transportLabel: String,
    val isTls: Boolean,
    val fingerprintPrefix: String = ""
)

data class ViewerIdentity(
    val deviceId: String,
    val deviceName: String,
    val requestNonce: String
)

class MainActivity : ComponentActivity() {

    private val decoder = AvcDecoder()
    private val audioPlayer = AudioPlayer()
    private val streaming = AtomicBoolean(false)
    private val discoveryRunning = AtomicBoolean(false)
    private val sessionGen = AtomicLong(0)
    private val seq = AtomicInteger(1)
    private val hostSessionId = AtomicLong(0)
    private val firstFrameAcked = AtomicBoolean(false)
    private val modeReady = AtomicBoolean(false)
    private val screenBlanked = AtomicBoolean(false)
    private val sessionControlAuthorized = AtomicBoolean(false)
    private val writerQueue = ArrayBlockingQueue<ByteArray>(96)
    private val pendingMoveLock = Any()
    private var pendingMovePacket: ByteArray? = null
    private val surfaceLock = Any()
    private val ptsToFrameSeq = ConcurrentHashMap<Long, Int>()

    private var socket: Socket? = null
    private var outputStream: OutputStream? = null
    private var activeSurface: SurfaceHolder? = null
    @Volatile private var videoW = 2560
    @Volatile private var videoH = 1600
    @Volatile private var targetHz = 60
    @Volatile private var modeGen = 1
    @Volatile private var lastHeartbeatSentUs = 0L
    @Volatile private var lastHeartbeatRttMs = -1L
    private var streamVideoW by mutableIntStateOf(2560)
    private var streamVideoH by mutableIntStateOf(1600)
    private var activeSurfaceKey by mutableIntStateOf(1)

    private var uiState by mutableStateOf("Idle") // Idle, Connecting, WaitingForApproval, Streaming, Blanked
    private var statusMessage by mutableStateOf("Select USB ADB or LAN Wi-Fi to extend or share your Windows desktop.")
    private var statusIsError by mutableStateOf(false)
    private var statsText by mutableStateOf("Waiting for video")
    private var hwCodecName by mutableStateOf("Hardware AVC")
    private var toolbarExpanded by mutableStateOf(false)
    private var showGestureGuide by mutableStateOf(false)
    private var showKeyboardBar by mutableStateOf(false)
    private var showAddLanDialog by mutableStateOf(false)
    private var touchMode by mutableStateOf(Protocol.TouchMode.VIEW_ONLY)
    private var scaleMode by mutableStateOf(Protocol.VideoScaleMode.FIT)
    private var audioMuted by mutableStateOf(false)
    private var autoReconnect by mutableStateOf(false)
    private var keyboardBuffer by mutableStateOf("")
    private var verificationBanner by mutableStateOf("")

    private val discoveredHosts = mutableStateListOf(
        DiscoveredHost("usb-tunnel", "Windows PC (USB ADB)", "127.0.0.1", 28260, "USB Tunnel", false)
    )
    private var selectedHostId by mutableStateOf("usb-tunnel")

    private var lastTouchX = 0f
    private var lastTouchY = 0f
    private var downTimeMs = 0L
    private var trackpadMoved = false
    private var twoFingerDownCount = 0
    private var twoFingerStartMs = 0L
    private var trackpadCursorX by mutableIntStateOf(32768)
    private var trackpadCursorY by mutableIntStateOf(32768)
    private var lastConnectedHost: DiscoveredHost? = null

    private val prefs by lazy { getSharedPreferences("deskwing_viewer_prefs", Context.MODE_PRIVATE) }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        WindowCompat.setDecorFitsSystemWindows(window, false)
        loadPreferences()

        onBackPressedDispatcher.addCallback(this, object : OnBackPressedCallback(true) {
            override fun handleOnBackPressed() {
                when {
                    showKeyboardBar -> showKeyboardBar = false
                    toolbarExpanded -> toolbarExpanded = false
                    showGestureGuide -> showGestureGuide = false
                    showAddLanDialog -> showAddLanDialog = false
                    streaming.get() -> {
                        autoReconnect = false
                        disconnect("Disconnected", isError = false)
                    }
                    else -> finish()
                }
            }
        })

        val metrics = resources.displayMetrics
        hwCodecName = decoder.queryHardwareSupport(metrics.widthPixels, metrics.heightPixels, 60)
        startLanDiscovery()

        setContent {
            val inStreamView = uiState == "Streaming" || uiState == "Blanked"
            LaunchedEffect(inStreamView) {
                setImmersiveSystemBars(inStreamView)
            }

            MaterialTheme(
                colorScheme = darkColorScheme(
                    primary = CobaltAction,
                    onPrimary = Color.White,
                    surface = InkSurface,
                    background = InkCanvas
                )
            ) {
                val rootMod = if (inStreamView) {
                    Modifier.fillMaxSize().background(Color.Black)
                } else {
                    Modifier.fillMaxSize().background(InkCanvas).windowInsetsPadding(WindowInsets.safeDrawing)
                }

                Box(modifier = rootMod) {
                    if (uiState == "Connecting" || uiState == "WaitingForApproval" || uiState == "Streaming" || uiState == "Blanked") {
                        key(activeSurfaceKey) {
                            BoxWithConstraints(
                                modifier = Modifier.fillMaxSize(),
                                contentAlignment = Alignment.Center
                            ) {
                                val vw = streamVideoW.toFloat().coerceAtLeast(1f)
                                val vh = streamVideoH.toFloat().coerceAtLeast(1f)
                                val containerAspect = if (maxHeight > 0.dp) maxWidth / maxHeight else 1f
                                val videoAspect = vw / vh
                                val fillFitByWidth = if (scaleMode == Protocol.VideoScaleMode.FILL) {
                                    videoAspect < containerAspect
                                } else {
                                    videoAspect >= containerAspect
                                }
                                val surfaceModifier = if (fillFitByWidth) {
                                    Modifier.fillMaxWidth().aspectRatio(videoAspect)
                                } else {
                                    Modifier.fillMaxHeight().aspectRatio(videoAspect)
                                }
                                StreamSurfaceView(modifier = surfaceModifier)

                                if (uiState == "Streaming" &&
                                    touchMode == Protocol.TouchMode.TRACKPAD &&
                                    sessionControlAuthorized.get()
                                ) {
                                    Box(modifier = surfaceModifier) {
                                        BoxWithConstraints(modifier = Modifier.fillMaxSize()) {
                                            val px = (trackpadCursorX / 65535f) * constraints.maxWidth
                                            val py = (trackpadCursorY / 65535f) * constraints.maxHeight
                                            Box(
                                                modifier = Modifier
                                                    .offset { IntOffset(px.roundToInt() - 8, py.roundToInt() - 8) }
                                                    .size(16.dp)
                                                    .clip(CircleShape)
                                                    .background(CobaltAction.copy(alpha = 0.75f))
                                                    .border(2.dp, Color.White, CircleShape)
                                            )
                                        }
                                    }
                                }
                            }
                        }
                    }

                    if (uiState == "Blanked") {
                        Box(
                            modifier = Modifier.fillMaxSize().background(Color.Black),
                            contentAlignment = Alignment.Center
                        ) {
                            Column(
                                horizontalAlignment = Alignment.CenterHorizontally,
                                verticalArrangement = Arrangement.spacedBy(12.dp)
                            ) {
                                Text("Host screen is blanked or locked", color = PearlText, fontSize = 16.sp)
                                Button(
                                    onClick = { disconnect("Disconnected", isError = false) },
                                    colors = ButtonDefaults.buttonColors(containerColor = StatusRed)
                                ) {
                                    Text("Disconnect", color = Color.White)
                                }
                            }
                        }
                    } else if (uiState == "Streaming") {
                        StreamingPillToolbar(
                            expanded = toolbarExpanded,
                            statsText = statsText,
                            touchMode = touchMode,
                            scaleMode = scaleMode,
                            audioMuted = audioMuted,
                            controlAllowed = sessionControlAuthorized.get(),
                            onToggleExpand = { toolbarExpanded = !toolbarExpanded },
                            onCycleTouchMode = {
                                if (sessionControlAuthorized.get()) {
                                    val modes = Protocol.TouchMode.entries
                                    touchMode = modes[(modes.indexOf(touchMode) + 1) % modes.size]
                                    savePreferences()
                                }
                            },
                            onToggleScale = {
                                scaleMode = if (scaleMode == Protocol.VideoScaleMode.FIT) {
                                    Protocol.VideoScaleMode.FILL
                                } else {
                                    Protocol.VideoScaleMode.FIT
                                }
                                savePreferences()
                            },
                            onToggleAudio = {
                                audioMuted = !audioMuted
                                audioPlayer.setMuted(audioMuted)
                                savePreferences()
                            },
                            onToggleKeyboard = {
                                if (sessionControlAuthorized.get()) {
                                    showKeyboardBar = !showKeyboardBar
                                    toolbarExpanded = false
                                }
                            },
                            onSendClipboard = { sendLocalClipboardToHost() },
                            onShowGuide = { showGestureGuide = true; toolbarExpanded = false },
                            onResync = { enqueueIdrRequest() },
                            onDisconnect = {
                                autoReconnect = false
                                disconnect("Ready", isError = false)
                            }
                        )

                        if (showKeyboardBar && sessionControlAuthorized.get()) {
                            KeyboardShortcutBar(
                                buffer = keyboardBuffer,
                                onBufferChange = { newText ->
                                    handleSoftKeyboardDiff(keyboardBuffer, newText)
                                    keyboardBuffer = newText
                                },
                                onSendKey = { vk, mods -> sendVkTap(vk, mods) },
                                onClose = { showKeyboardBar = false }
                            )
                        }
                    } else {
                        ResponsiveConnectScreen()
                    }

                    if (showGestureGuide) {
                        GestureGuideDialog(onDismiss = { showGestureGuide = false })
                    }
                    if (showAddLanDialog) {
                        AddLanHostDialog(
                            onDismiss = { showAddLanDialog = false },
                            onAddAndConnect = { ip, port, fp ->
                                val host = DiscoveredHost(
                                    id = "lan-$ip:$port",
                                    name = "PC ($ip)",
                                    ip = ip,
                                    port = port,
                                    transportLabel = "LAN Wi-Fi TLS",
                                    isTls = true,
                                    fingerprintPrefix = fp
                                )
                                upsertDiscoveredHost(host)
                                selectedHostId = host.id
                                showAddLanDialog = false
                                connectTo(host)
                            }
                        )
                    }
                }
            }
        }

        if (intent.getBooleanExtra("autoconnect", false)) {
            connectTo(discoveredHosts.first())
        }
    }

    private fun loadPreferences() {
        val modeName = prefs.getString("touch_mode", Protocol.TouchMode.VIEW_ONLY.name)
        touchMode = Protocol.TouchMode.entries.firstOrNull { it.name == modeName } ?: Protocol.TouchMode.VIEW_ONLY
        val scaleName = prefs.getString("scale_mode", Protocol.VideoScaleMode.FIT.name)
        scaleMode = Protocol.VideoScaleMode.entries.firstOrNull { it.name == scaleName } ?: Protocol.VideoScaleMode.FIT
        audioMuted = prefs.getBoolean("audio_muted", false)
        autoReconnect = prefs.getBoolean("auto_reconnect", false)
        audioPlayer.setMuted(audioMuted)
    }

    private fun savePreferences() {
        prefs.edit()
            .putString("touch_mode", touchMode.name)
            .putString("scale_mode", scaleMode.name)
            .putBoolean("audio_muted", audioMuted)
            .putBoolean("auto_reconnect", autoReconnect)
            .apply()
    }

    private fun setImmersiveSystemBars(immersive: Boolean) {
        val controller = WindowInsetsControllerCompat(window, window.decorView)
        if (immersive) {
            controller.systemBarsBehavior = WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
            controller.hide(WindowInsetsCompat.Type.systemBars())
        } else {
            controller.show(WindowInsetsCompat.Type.systemBars())
        }
    }

    private fun startLanDiscovery() {
        if (discoveryRunning.compareAndSet(false, true)) {
            LanDiscovery.startListening(discoveryRunning) { host ->
                runOnUiThread { upsertDiscoveredHost(host) }
            }
        }
    }

    private fun upsertDiscoveredHost(host: DiscoveredHost) {
        val idx = discoveredHosts.indexOfFirst { it.id == host.id }
        if (idx >= 0) {
            discoveredHosts[idx] = host
        } else {
            discoveredHosts.add(host)
        }
    }

    @OptIn(ExperimentalLayoutApi::class)
    @Composable
    private fun ResponsiveConnectScreen() {
        val selectedHost = discoveredHosts.firstOrNull { it.id == selectedHostId } ?: discoveredHosts.first()
        BoxWithConstraints(
            modifier = Modifier
                .fillMaxSize()
                .background(InkCanvas)
                .padding(horizontal = 16.dp, vertical = 12.dp)
        ) {
            val useWideLayout = maxWidth >= 600.dp && maxHeight >= 480.dp
            if (useWideLayout) {
                Row(
                    modifier = Modifier.fillMaxSize().padding(8.dp),
                    horizontalArrangement = Arrangement.spacedBy(20.dp)
                ) {
                    Column(
                        modifier = Modifier.weight(0.42f).fillMaxHeight().verticalScroll(rememberScrollState()),
                        verticalArrangement = Arrangement.spacedBy(12.dp)
                    ) {
                        HeaderBlock()
                        DeviceListPane(selectedHost)
                    }
                    Column(
                        modifier = Modifier.weight(0.58f).fillMaxHeight().verticalScroll(rememberScrollState()),
                        verticalArrangement = Arrangement.spacedBy(16.dp)
                    ) {
                        SelectedHostCard(selectedHost, compact = false)
                    }
                }
            } else {
                Column(
                    modifier = Modifier
                        .fillMaxSize()
                        .verticalScroll(rememberScrollState())
                        .padding(bottom = 16.dp),
                    verticalArrangement = Arrangement.spacedBy(12.dp)
                ) {
                    HeaderBlock()
                    DeviceListPane(selectedHost)
                    SelectedHostCard(selectedHost, compact = true)
                }
            }
        }
    }

    @Composable
    private fun DeskWingMark(modifier: Modifier = Modifier) {
        Box(modifier = modifier.size(32.dp, 26.dp)) {
            Box(
                modifier = Modifier
                    .size(21.dp, 15.dp)
                    .align(Alignment.TopStart)
                    .clip(RoundedCornerShape(4.dp))
                    .background(InkSurfaceAlt)
                    .border(1.5.dp, PearlSecondary, RoundedCornerShape(4.dp))
            )
            Box(
                modifier = Modifier
                    .size(16.dp, 12.dp)
                    .align(Alignment.BottomEnd)
                    .clip(RoundedCornerShape(3.5.dp))
                    .background(Brush.linearGradient(listOf(CobaltAction, CobaltDeep)))
                    .border(1.dp, PearlText, RoundedCornerShape(3.5.dp))
            )
        }
    }

    @Composable
    private fun HeaderBlock() {
        Column(verticalArrangement = Arrangement.spacedBy(10.dp)) {
            Row(
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(12.dp)
            ) {
                DeskWingMark()
                Column(modifier = Modifier.weight(1f)) {
                    Text("DeskWing Viewer", fontSize = 24.sp, fontWeight = FontWeight.SemiBold, color = PearlText)
                    Text(
                        "${Build.MODEL} · ${hwCodecName}",
                        fontSize = 12.sp,
                        color = PearlSecondary
                    )
                }
                Surface(
                    shape = CircleShape,
                    color = InkSurface,
                    border = BorderStroke(1.dp, InkBorder)
                ) {
                    Row(
                        modifier = Modifier.padding(horizontal = 10.dp, vertical = 5.dp),
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.spacedBy(6.dp)
                    ) {
                        val dotColor = when {
                            statusIsError -> StatusRed
                            uiState == "WaitingForApproval" || uiState == "Connecting" -> StatusAmber
                            else -> StatusGreen
                        }
                        Box(modifier = Modifier.size(7.dp).clip(CircleShape).background(dotColor))
                        Text(
                            text = if (statusIsError) "Attention" else if (uiState == "Idle") "Ready" else uiState,
                            fontSize = 11.sp,
                            fontWeight = FontWeight.Medium,
                            color = PearlText
                        )
                    }
                }
            }
            if (statusIsError) {
                Surface(
                    shape = RoundedCornerShape(12.dp),
                    color = Color(0x22EF4444),
                    border = BorderStroke(1.dp, StatusRed)
                ) {
                    Text(
                        text = statusMessage,
                        fontSize = 13.sp,
                        color = Color(0xFFFCA5A5),
                        modifier = Modifier.fillMaxWidth().padding(horizontal = 14.dp, vertical = 10.dp)
                    )
                }
            } else {
                Text(statusMessage, fontSize = 13.sp, color = PearlSecondary)
            }
            if (verificationBanner.isNotEmpty()) {
                Surface(
                    shape = RoundedCornerShape(12.dp),
                    color = Color(0x243467E0),
                    border = BorderStroke(1.dp, CobaltAction)
                ) {
                    Text(
                        text = verificationBanner,
                        fontSize = 13.sp,
                        fontWeight = FontWeight.Medium,
                        color = PearlText,
                        modifier = Modifier.fillMaxWidth().padding(horizontal = 14.dp, vertical = 10.dp)
                    )
                }
            }
        }
    }

    @Composable
    private fun DeviceListPane(selectedHost: DiscoveredHost) {
        Surface(
            shape = RoundedCornerShape(18.dp),
            color = InkSurface,
            border = BorderStroke(1.dp, InkBorder)
        ) {
            Column(modifier = Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(10.dp)) {
                Text(
                    "AVAILABLE COMPUTERS",
                    fontSize = 11.sp,
                    fontWeight = FontWeight.SemiBold,
                    letterSpacing = 0.8.sp,
                    color = PearlSecondary
                )
                discoveredHosts.forEach { host ->
                    val active = host.id == selectedHost.id
                    Surface(
                        shape = RoundedCornerShape(14.dp),
                        color = if (active) Color(0xFF162138) else InkCanvas,
                        border = BorderStroke(if (active) 1.5.dp else 1.dp, if (active) CobaltAction else InkBorder),
                        modifier = Modifier
                            .fillMaxWidth()
                            .heightIn(min = 58.dp)
                            .clickable { selectedHostId = host.id }
                    ) {
                        Row(
                            modifier = Modifier.padding(horizontal = 14.dp, vertical = 12.dp),
                            verticalAlignment = Alignment.CenterVertically,
                            horizontalArrangement = Arrangement.spacedBy(12.dp)
                        ) {
                            Box(
                                modifier = Modifier
                                    .size(36.dp)
                                    .clip(RoundedCornerShape(10.dp))
                                    .background(if (active) Color(0x333467E0) else InkSurfaceAlt),
                                contentAlignment = Alignment.Center
                            ) {
                                Text(
                                    text = if (host.isTls) "Wi" else "USB",
                                    fontSize = 11.sp,
                                    fontWeight = FontWeight.Bold,
                                    color = if (active) Color(0xFF8CB4FF) else PearlSecondary
                                )
                            }
                            Column(modifier = Modifier.weight(1f)) {
                                Text(host.name, fontSize = 15.sp, fontWeight = FontWeight.SemiBold, color = PearlText)
                                val fpHint = if (host.fingerprintPrefix.isNotEmpty()) " · ${host.fingerprintPrefix.take(8)}" else ""
                                Text("${host.transportLabel} · ${host.ip}:${host.port}$fpHint", fontSize = 12.sp, color = PearlSecondary)
                            }
                        }
                    }
                }
                OutlinedButton(
                    onClick = { showAddLanDialog = true },
                    shape = RoundedCornerShape(12.dp),
                    border = BorderStroke(1.dp, InkBorder),
                    modifier = Modifier.fillMaxWidth().heightIn(min = 48.dp)
                ) {
                    Text("+ Add LAN PC (Wi-Fi TLS)", color = PearlText, fontSize = 13.sp)
                }
            }
        }
    }

    @OptIn(ExperimentalLayoutApi::class)
    @Composable
    private fun SelectedHostCard(host: DiscoveredHost, compact: Boolean = false) {
        val isConnecting = uiState == "Connecting" || uiState == "WaitingForApproval"
        Surface(
            shape = RoundedCornerShape(18.dp),
            color = InkSurface,
            border = BorderStroke(1.dp, InkBorder)
        ) {
            Column(
                modifier = Modifier.padding(if (compact) 16.dp else 22.dp),
                verticalArrangement = Arrangement.spacedBy(if (compact) 14.dp else 18.dp)
            ) {
                // Hero Computer Banner
                Box(
                    modifier = Modifier
                        .fillMaxWidth()
                        .clip(RoundedCornerShape(14.dp))
                        .background(Brush.linearGradient(listOf(Color(0xFF141F36), Color(0xFF101521))))
                        .border(1.dp, Color(0xFF2A3A58), RoundedCornerShape(14.dp))
                        .padding(16.dp)
                ) {
                    Row(
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.spacedBy(14.dp)
                    ) {
                        DeskWingMark()
                        Column(modifier = Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(3.dp)) {
                            Text(host.name, fontSize = 19.sp, fontWeight = FontWeight.SemiBold, color = PearlText)
                            Text("${host.transportLabel} · ${host.ip}:${host.port}", fontSize = 12.sp, color = PearlSecondary)
                        }
                    }
                }

                // 3 Rich Input Mode Cards
                Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                    Text(
                        "INPUT CONTROL",
                        fontSize = 11.sp,
                        fontWeight = FontWeight.SemiBold,
                        letterSpacing = 0.8.sp,
                        color = PearlSecondary
                    )
                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        horizontalArrangement = Arrangement.spacedBy(10.dp)
                    ) {
                        Protocol.TouchMode.entries.forEach { mode ->
                            val selected = touchMode == mode
                            val subtitle = when (mode) {
                                Protocol.TouchMode.VIEW_ONLY -> "Display only"
                                Protocol.TouchMode.DIRECT_TOUCH -> "Tap & stylus"
                                Protocol.TouchMode.TRACKPAD -> "Virtual cursor"
                            }
                            Surface(
                                shape = RoundedCornerShape(12.dp),
                                color = if (selected) Color(0xFF162138) else InkCanvas,
                                border = BorderStroke(if (selected) 1.5.dp else 1.dp, if (selected) CobaltAction else InkBorder),
                                modifier = Modifier
                                    .weight(1f)
                                    .heightIn(min = 66.dp)
                                    .clickable { touchMode = mode; savePreferences() }
                            ) {
                                Column(
                                    modifier = Modifier.padding(horizontal = 12.dp, vertical = 10.dp),
                                    verticalArrangement = Arrangement.spacedBy(3.dp)
                                ) {
                                    Text(
                                        mode.label,
                                        fontSize = 13.sp,
                                        fontWeight = FontWeight.SemiBold,
                                        color = if (selected) PearlText else PearlSecondary
                                    )
                                    Text(subtitle, fontSize = 11.sp, color = PearlSecondary)
                                }
                            }
                        }
                    }
                    Text(
                        text = when (touchMode) {
                            Protocol.TouchMode.VIEW_ONLY -> "View only: mouse and keyboard input are disabled."
                            Protocol.TouchMode.DIRECT_TOUCH -> "Direct touch (requires PC approval): tap, drag, stylus hover, long-press right-click, two-finger scroll."
                            Protocol.TouchMode.TRACKPAD -> "Trackpad (requires PC approval): relative cursor movement, tap to click, two-finger tap right-click, two-finger scroll."
                        },
                        fontSize = 12.sp,
                        color = PearlSecondary
                    )
                }

                // Stream Preferences Strip
                Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                    Text(
                        "STREAM PREFERENCES",
                        fontSize = 11.sp,
                        fontWeight = FontWeight.SemiBold,
                        letterSpacing = 0.8.sp,
                        color = PearlSecondary
                    )
                    FlowRow(
                        horizontalArrangement = Arrangement.spacedBy(10.dp),
                        verticalArrangement = Arrangement.spacedBy(8.dp)
                    ) {
                        FilterChip(
                            selected = scaleMode == Protocol.VideoScaleMode.FILL,
                            onClick = {
                                scaleMode = if (scaleMode == Protocol.VideoScaleMode.FIT) {
                                    Protocol.VideoScaleMode.FILL
                                } else {
                                    Protocol.VideoScaleMode.FIT
                                }
                                savePreferences()
                            },
                            label = { Text("Scale: ${scaleMode.label}", fontSize = 12.sp) },
                            modifier = Modifier.heightIn(min = 44.dp)
                        )
                        FilterChip(
                            selected = !audioMuted,
                            onClick = {
                                audioMuted = !audioMuted
                                audioPlayer.setMuted(audioMuted)
                                savePreferences()
                            },
                            label = { Text(if (audioMuted) "Audio: Muted" else "Audio: On", fontSize = 12.sp) },
                            modifier = Modifier.heightIn(min = 44.dp)
                        )
                        FilterChip(
                            selected = autoReconnect,
                            onClick = { autoReconnect = !autoReconnect; savePreferences() },
                            label = { Text(if (autoReconnect) "Auto-Reconnect: On" else "Auto-Reconnect: Off", fontSize = 12.sp) },
                            modifier = Modifier.heightIn(min = 44.dp)
                        )
                    }
                }

                Row(horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                    Button(
                        onClick = { connectTo(host) },
                        enabled = !isConnecting,
                        shape = RoundedCornerShape(12.dp),
                        colors = ButtonDefaults.buttonColors(
                            containerColor = CobaltAction,
                            disabledContainerColor = Color(0xFF1E2D4D)
                        ),
                        modifier = Modifier
                            .weight(1f)
                            .heightIn(min = 52.dp)
                            .semantics { contentDescription = "Connect to ${host.name}" }
                    ) {
                        if (isConnecting) {
                            CircularProgressIndicator(
                                modifier = Modifier.size(18.dp).padding(end = 4.dp),
                                strokeWidth = 2.dp,
                                color = Color.White
                            )
                            Spacer(Modifier.width(8.dp))
                        }
                        Text(
                            when (uiState) {
                                "WaitingForApproval" -> "Waiting for PC Approval..."
                                "Connecting" -> "Connecting..."
                                else -> "Connect"
                            },
                            fontSize = 16.sp,
                            fontWeight = FontWeight.SemiBold,
                            color = Color.White
                        )
                    }
                    if (isConnecting) {
                        OutlinedButton(
                            onClick = {
                                autoReconnect = false
                                disconnect("Cancelled", isError = false)
                            },
                            shape = RoundedCornerShape(12.dp),
                            border = BorderStroke(1.dp, InkBorder),
                            modifier = Modifier.heightIn(min = 52.dp)
                        ) {
                            Text("Cancel", color = PearlText)
                        }
                    }
                }
            }
        }
    }

    @OptIn(ExperimentalLayoutApi::class)
    @Composable
    private fun BoxScope.StreamingPillToolbar(
        expanded: Boolean,
        statsText: String,
        touchMode: Protocol.TouchMode,
        scaleMode: Protocol.VideoScaleMode,
        audioMuted: Boolean,
        controlAllowed: Boolean,
        onToggleExpand: () -> Unit,
        onCycleTouchMode: () -> Unit,
        onToggleScale: () -> Unit,
        onToggleAudio: () -> Unit,
        onToggleKeyboard: () -> Unit,
        onSendClipboard: () -> Unit,
        onShowGuide: () -> Unit,
        onResync: () -> Unit,
        onDisconnect: () -> Unit
    ) {
        Column(
            modifier = Modifier
                .align(Alignment.TopCenter)
                .padding(top = 10.dp),
            horizontalAlignment = Alignment.CenterHorizontally
        ) {
            Surface(
                shape = CircleShape,
                color = if (expanded) Color(0xEB141A24) else Color(0xD9121822),
                border = BorderStroke(1.dp, if (expanded) CobaltAction else Color(0xFF2A3A58)),
                modifier = Modifier
                    .heightIn(min = 36.dp)
                    .clickable { onToggleExpand() }
                    .semantics { contentDescription = "DeskWing stream controls" }
            ) {
                Row(
                    modifier = Modifier.padding(horizontal = 14.dp, vertical = 6.dp),
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(8.dp)
                ) {
                    Box(modifier = Modifier.size(8.dp).clip(CircleShape).background(StatusGreen))
                    Text(
                        text = statsText,
                        color = PearlText,
                        fontSize = 12.sp,
                        fontWeight = FontWeight.Medium,
                        style = TextStyle(fontFeatureSettings = "tnum")
                    )
                }
            }

            AnimatedVisibility(visible = expanded) {
                Surface(
                    modifier = Modifier.padding(top = 8.dp, start = 12.dp, end = 12.dp),
                    shape = RoundedCornerShape(16.dp),
                    color = Color(0xF2141A24),
                    border = BorderStroke(1.dp, Color(0xFF2A3A58))
                ) {
                    FlowRow(
                        modifier = Modifier.padding(10.dp),
                        horizontalArrangement = Arrangement.spacedBy(8.dp, Alignment.CenterHorizontally),
                        verticalArrangement = Arrangement.spacedBy(8.dp)
                    ) {
                        OutlinedButton(
                            onClick = onCycleTouchMode,
                            enabled = controlAllowed,
                            modifier = Modifier.heightIn(min = 44.dp)
                        ) {
                            Text(
                                if (controlAllowed) touchMode.label else "View only (Locked)",
                                fontSize = 12.sp,
                                color = PearlText
                            )
                        }
                        OutlinedButton(
                            onClick = onToggleKeyboard,
                            enabled = controlAllowed,
                            modifier = Modifier.heightIn(min = 44.dp)
                        ) {
                            Text("Keyboard", fontSize = 12.sp, color = PearlText)
                        }
                        OutlinedButton(onClick = onToggleScale, modifier = Modifier.heightIn(min = 44.dp)) {
                            Text("Scale: ${scaleMode.label}", fontSize = 12.sp, color = PearlText)
                        }
                        OutlinedButton(onClick = onToggleAudio, modifier = Modifier.heightIn(min = 44.dp)) {
                            Text(if (audioMuted) "Unmute" else "Mute", fontSize = 12.sp, color = PearlText)
                        }
                        OutlinedButton(
                            onClick = onSendClipboard,
                            enabled = controlAllowed,
                            modifier = Modifier.heightIn(min = 44.dp)
                        ) {
                            Text("Paste Clip", fontSize = 12.sp, color = PearlText)
                        }
                        OutlinedButton(onClick = onShowGuide, modifier = Modifier.heightIn(min = 44.dp)) {
                            Text("Gestures", fontSize = 12.sp, color = PearlText)
                        }
                        OutlinedButton(onClick = onResync, modifier = Modifier.heightIn(min = 44.dp)) {
                            Text("Resync", fontSize = 12.sp, color = PearlText)
                        }
                        Button(
                            onClick = onDisconnect,
                            colors = ButtonDefaults.buttonColors(containerColor = StatusRed),
                            modifier = Modifier.heightIn(min = 44.dp)
                        ) {
                            Text("Disconnect", fontSize = 12.sp, color = Color.White)
                        }
                    }
                }
            }
        }
    }

    @OptIn(ExperimentalLayoutApi::class)
    @Composable
    private fun BoxScope.KeyboardShortcutBar(
        buffer: String,
        onBufferChange: (String) -> Unit,
        onSendKey: (Int, Byte) -> Unit,
        onClose: () -> Unit
    ) {
        Surface(
            modifier = Modifier
                .align(Alignment.BottomCenter)
                .fillMaxWidth()
                .padding(12.dp),
            shape = RoundedCornerShape(14.dp),
            color = Color(0xF21A202B),
            border = BorderStroke(1.dp, InkBorder)
        ) {
            Column(modifier = Modifier.padding(10.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                Row(
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(8.dp)
                ) {
                    OutlinedTextField(
                        value = buffer,
                        onValueChange = onBufferChange,
                        placeholder = { Text("Type text to send to PC...", color = PearlSecondary, fontSize = 13.sp) },
                        singleLine = true,
                        modifier = Modifier.weight(1f)
                    )
                    OutlinedButton(onClick = { onSendKey(0x08, 0) }) { Text("Bksp", color = PearlText) }
                    OutlinedButton(onClick = { onSendKey(0x0D, 0) }) { Text("Enter", color = PearlText) }
                    Button(onClick = onClose, colors = ButtonDefaults.buttonColors(containerColor = InkSurfaceAlt)) {
                        Text("Close", color = PearlText)
                    }
                }
                FlowRow(
                    horizontalArrangement = Arrangement.spacedBy(8.dp),
                    verticalArrangement = Arrangement.spacedBy(6.dp)
                ) {
                    val shortcuts = listOf(
                        Triple("Esc", 0x1B, 0.toByte()),
                        Triple("Tab", 0x09, 0.toByte()),
                        Triple("Win", 0x5B, 0.toByte()),
                        Triple("Alt+Tab", 0x09, Protocol.MOD_ALT),
                        Triple("Ctrl+C", 0x43, Protocol.MOD_CTRL),
                        Triple("Ctrl+V", 0x56, Protocol.MOD_CTRL),
                        Triple("Ctrl+Z", 0x5A, Protocol.MOD_CTRL),
                        Triple("Task Mgr", 0x1B, (Protocol.MOD_CTRL.toInt() or Protocol.MOD_SHIFT.toInt()).toByte())
                    )
                    shortcuts.forEach { (label, vk, mods) ->
                        OutlinedButton(
                            onClick = { onSendKey(vk, mods) },
                            modifier = Modifier.heightIn(min = 38.dp)
                        ) {
                            Text(label, fontSize = 12.sp, color = PearlText)
                        }
                    }
                }
            }
        }
    }

    @Composable
    private fun GestureGuideDialog(onDismiss: () -> Unit) {
        AlertDialog(
            onDismissRequest = onDismiss,
            containerColor = InkSurface,
            title = { Text("Touch & Trackpad Gestures", color = PearlText) },
            text = {
                Text(
                    "Direct Touch:\n• Tap: Left click · Drag: Move/select\n• Long press (500 ms): Right click\n• Two-finger drag: Scroll\n• Stylus hover: Moves PC cursor\n\nTrackpad:\n• Single-finger drag: Relative cursor\n• Tap: Click · Two-finger tap: Right click\n• Two-finger drag: Scroll",
                    color = PearlSecondary
                )
            },
            confirmButton = {
                Button(onClick = onDismiss, colors = ButtonDefaults.buttonColors(containerColor = CobaltAction)) {
                    Text("Got it", color = Color.White)
                }
            }
        )
    }

    @Composable
    private fun AddLanHostDialog(
        onDismiss: () -> Unit,
        onAddAndConnect: (String, Int, String) -> Unit
    ) {
        var ip by remember { mutableStateOf("192.168.1.") }
        var portText by remember { mutableStateOf("28260") }
        var fpText by remember { mutableStateOf("") }
        AlertDialog(
            onDismissRequest = onDismiss,
            containerColor = InkSurface,
            title = { Text("Add LAN PC (TLS)", color = PearlText) },
            text = {
                Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                    OutlinedTextField(
                        value = ip,
                        onValueChange = { ip = it },
                        label = { Text("PC IP Address") },
                        singleLine = true
                    )
                    OutlinedTextField(
                        value = portText,
                        onValueChange = { portText = it },
                        label = { Text("Port") },
                        singleLine = true
                    )
                    OutlinedTextField(
                        value = fpText,
                        onValueChange = { fpText = it },
                        label = { Text("Fingerprint prefix (optional)") },
                        singleLine = true
                    )
                }
            },
            confirmButton = {
                Button(
                    onClick = {
                        val cleanIp = ip.trim()
                        val port = portText.trim().toIntOrNull() ?: 28260
                        if (cleanIp.isNotEmpty()) onAddAndConnect(cleanIp, port, fpText.trim())
                    },
                    colors = ButtonDefaults.buttonColors(containerColor = CobaltAction)
                ) {
                    Text("Connect", color = Color.White)
                }
            },
            dismissButton = {
                OutlinedButton(onClick = onDismiss) { Text("Cancel", color = PearlText) }
            }
        )
    }

    @SuppressLint("ClickableViewAccessibility")
    @Composable
    private fun StreamSurfaceView(modifier: Modifier) {
        AndroidView(
            modifier = modifier,
            factory = { ctx ->
                SurfaceView(ctx).apply {
                    holder.addCallback(object : SurfaceHolder.Callback {
                        override fun surfaceCreated(holder: SurfaceHolder) {
                            val myGen = sessionGen.get()
                            var shouldRequestIdr = false
                            synchronized(surfaceLock) {
                                activeSurface = holder
                                if (streaming.get() &&
                                    sessionGen.get() == myGen &&
                                    modeReady.get() &&
                                    !screenBlanked.get() &&
                                    holder.surface.isValid
                                ) {
                                    configureDecoderForSession(holder.surface, myGen, null)
                                    shouldRequestIdr = true
                                }
                            }
                            if (shouldRequestIdr && streaming.get() && sessionGen.get() == myGen) {
                                enqueueIdrRequest()
                            }
                        }

                        override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {
                            synchronized(surfaceLock) {
                                activeSurface = holder
                            }
                        }

                        override fun surfaceDestroyed(holder: SurfaceHolder) {
                            synchronized(surfaceLock) {
                                if (activeSurface === holder) {
                                    activeSurface = null
                                }
                                decoder.release(clearCsd = false)
                            }
                        }
                    })

                    setOnHoverListener { view, event ->
                        if (!sessionControlAuthorized.get() ||
                            touchMode == Protocol.TouchMode.VIEW_ONLY ||
                            !streaming.get() ||
                            uiState != "Streaming"
                        ) {
                            return@setOnHoverListener false
                        }
                        if (event.actionMasked == MotionEvent.ACTION_HOVER_MOVE) {
                            if (touchMode == Protocol.TouchMode.TRACKPAD) {
                                val dx = event.x - lastTouchX
                                val dy = event.y - lastTouchY
                                lastTouchX = event.x; lastTouchY = event.y
                                val next = Protocol.applyTrackpadDelta(
                                    trackpadCursorX, trackpadCursorY, dx, dy,
                                    view.width.toFloat(), view.height.toFloat()
                                )
                                trackpadCursorX = next.first; trackpadCursorY = next.second
                                enqueueInput(Protocol.INPUT_MOVE, trackpadCursorX, trackpadCursorY)
                            } else {
                                val norm = Protocol.normalizeTouch(
                                    event.x, event.y,
                                    view.width.toFloat(), view.height.toFloat(),
                                    videoW.toFloat(), videoH.toFloat()
                                )
                                if (norm != null) enqueueInput(Protocol.INPUT_MOVE, norm.first, norm.second)
                            }
                            return@setOnHoverListener true
                        }
                        false
                    }

                    setOnTouchListener { view, event ->
                        if (!sessionControlAuthorized.get() ||
                            touchMode == Protocol.TouchMode.VIEW_ONLY ||
                            !streaming.get() ||
                            uiState != "Streaming"
                        ) {
                            return@setOnTouchListener false
                        }

                        if (touchMode == Protocol.TouchMode.TRACKPAD) {
                            when (event.actionMasked) {
                                MotionEvent.ACTION_DOWN -> {
                                    lastTouchX = event.x; lastTouchY = event.y
                                    downTimeMs = System.currentTimeMillis()
                                    trackpadMoved = false
                                    twoFingerDownCount = 1
                                    enqueueInput(Protocol.INPUT_MOVE, trackpadCursorX, trackpadCursorY)
                                }
                                MotionEvent.ACTION_POINTER_DOWN -> {
                                    twoFingerDownCount = maxOf(twoFingerDownCount, event.pointerCount)
                                    twoFingerStartMs = System.currentTimeMillis()
                                    lastTouchY = event.y
                                }
                                MotionEvent.ACTION_MOVE -> {
                                    if (event.pointerCount >= 2) {
                                        val dy = ((event.y - lastTouchY) * 2f).toInt().coerceIn(-320, 320).toShort()
                                        lastTouchY = event.y
                                        trackpadMoved = true
                                        enqueueInput(Protocol.INPUT_SCROLL, trackpadCursorX, trackpadCursorY, 0, dy)
                                    } else {
                                        val dx = event.x - lastTouchX
                                        val dy = event.y - lastTouchY
                                        lastTouchX = event.x; lastTouchY = event.y
                                        if (abs(dx) + abs(dy) > 2f) trackpadMoved = true
                                        val next = Protocol.applyTrackpadDelta(
                                            trackpadCursorX, trackpadCursorY, dx, dy,
                                            view.width.toFloat(), view.height.toFloat()
                                        )
                                        trackpadCursorX = next.first
                                        trackpadCursorY = next.second
                                        enqueueInput(Protocol.INPUT_MOVE, trackpadCursorX, trackpadCursorY)
                                    }
                                }
                                MotionEvent.ACTION_POINTER_UP -> {
                                    if (twoFingerDownCount >= 2 && !trackpadMoved &&
                                        (System.currentTimeMillis() - twoFingerStartMs) < 350
                                    ) {
                                        enqueueInput(Protocol.INPUT_RIGHT_CLICK, trackpadCursorX, trackpadCursorY)
                                    }
                                }
                                MotionEvent.ACTION_UP -> {
                                    val heldMs = System.currentTimeMillis() - downTimeMs
                                    if (!trackpadMoved && twoFingerDownCount < 2) {
                                        if (heldMs > 500) {
                                            enqueueInput(Protocol.INPUT_RIGHT_CLICK, trackpadCursorX, trackpadCursorY)
                                        } else {
                                            enqueueInput(Protocol.INPUT_DOWN, trackpadCursorX, trackpadCursorY)
                                            enqueueInput(Protocol.INPUT_UP, trackpadCursorX, trackpadCursorY)
                                        }
                                    }
                                    twoFingerDownCount = 0
                                }
                                MotionEvent.ACTION_CANCEL -> {
                                    twoFingerDownCount = 0
                                    enqueueInput(Protocol.INPUT_CANCEL_ALL, 0, 0)
                                }
                            }
                            return@setOnTouchListener true
                        }

                        // DIRECT_TOUCH mode
                        if (event.pointerCount >= 2 && event.actionMasked == MotionEvent.ACTION_MOVE) {
                            val dy = ((event.y - lastTouchY) * 2f).toInt().coerceIn(-320, 320).toShort()
                            lastTouchY = event.y
                            val norm = Protocol.normalizeTouch(
                                event.x, event.y, view.width.toFloat(), view.height.toFloat(),
                                videoW.toFloat(), videoH.toFloat()
                            )
                            if (norm != null) enqueueInput(Protocol.INPUT_SCROLL, norm.first, norm.second, 0, dy)
                            return@setOnTouchListener true
                        }

                        val norm = Protocol.normalizeTouch(
                            event.x, event.y,
                            view.width.toFloat(), view.height.toFloat(),
                            videoW.toFloat(), videoH.toFloat()
                        )
                        if (norm == null) {
                            if (event.actionMasked == MotionEvent.ACTION_UP || event.actionMasked == MotionEvent.ACTION_CANCEL) {
                                enqueueInput(Protocol.INPUT_CANCEL_ALL, 0, 0)
                            }
                            return@setOnTouchListener true
                        }

                        when (event.actionMasked) {
                            MotionEvent.ACTION_DOWN -> {
                                lastTouchX = event.x; lastTouchY = event.y
                                downTimeMs = System.currentTimeMillis()
                                enqueueInput(Protocol.INPUT_DOWN, norm.first, norm.second)
                            }
                            MotionEvent.ACTION_MOVE -> {
                                lastTouchX = event.x; lastTouchY = event.y
                                enqueueInput(Protocol.INPUT_MOVE, norm.first, norm.second)
                            }
                            MotionEvent.ACTION_UP -> {
                                val heldMs = System.currentTimeMillis() - downTimeMs
                                val moved = abs(event.x - lastTouchX) + abs(event.y - lastTouchY)
                                enqueueInput(Protocol.INPUT_UP, norm.first, norm.second)
                                if (heldMs > 500 && moved < 20f) {
                                    enqueueInput(Protocol.INPUT_RIGHT_CLICK, norm.first, norm.second)
                                }
                            }
                            MotionEvent.ACTION_CANCEL -> {
                                enqueueInput(Protocol.INPUT_CANCEL_ALL, 0, 0)
                            }
                        }
                        true
                    }
                }
            }
        )
    }

    private fun handleSoftKeyboardDiff(oldText: String, newText: String) {
        if (!streaming.get() || !sessionControlAuthorized.get()) return
        if (newText.length < oldText.length) {
            repeat(oldText.length - newText.length) {
                sendVkTap(0x08, 0)
            }
        } else if (newText.length > oldText.length) {
            val added = newText.substring(oldText.length)
            added.codePoints().forEach { cp ->
                if (cp == '\n'.code) {
                    sendVkTap(0x0D, 0)
                } else {
                    val payload = Protocol.encodeKeyEvent(Protocol.KEY_UNICODE, 0, 0, cp)
                    writerQueue.offer(
                        Protocol.buildPacket(Protocol.MSG_KEY_EVENT, seq.getAndIncrement(), modeGen, System.nanoTime() / 1000, payload)
                    )
                }
            }
        }
    }

    private fun sendVkTap(vk: Int, modifiers: Byte) {
        if (!streaming.get() || !sessionControlAuthorized.get()) return
        val down = Protocol.encodeKeyEvent(Protocol.KEY_DOWN, modifiers, vk, 0)
        val up = Protocol.encodeKeyEvent(Protocol.KEY_UP, modifiers, vk, 0)
        writerQueue.offer(Protocol.buildPacket(Protocol.MSG_KEY_EVENT, seq.getAndIncrement(), modeGen, System.nanoTime() / 1000, down))
        writerQueue.offer(Protocol.buildPacket(Protocol.MSG_KEY_EVENT, seq.getAndIncrement(), modeGen, System.nanoTime() / 1000, up))
    }

    private fun sendLocalClipboardToHost() {
        if (!streaming.get() || !sessionControlAuthorized.get()) return
        val cm = getSystemService(Context.CLIPBOARD_SERVICE) as? ClipboardManager ?: return
        val text = cm.primaryClip?.getItemAt(0)?.coerceToText(this)?.toString() ?: return
        val bytes = text.toByteArray(Charsets.UTF_8)
        val safeBytes = if (bytes.size > Protocol.MAX_CONTROL_PAYLOAD) bytes.copyOf(Protocol.MAX_CONTROL_PAYLOAD) else bytes
        writerQueue.offer(
            Protocol.buildPacket(Protocol.MSG_CLIPBOARD_SYNC, seq.getAndIncrement(), modeGen, System.nanoTime() / 1000, safeBytes)
        )
    }

    private fun applyHostClipboard(text: String) {
        runOnUiThread {
            try {
                val cm = getSystemService(Context.CLIPBOARD_SERVICE) as? ClipboardManager ?: return@runOnUiThread
                cm.setPrimaryClip(ClipData.newPlainText("DeskWing", text))
            } catch (_: Throwable) {}
        }
    }

    private fun createEphemeralIdentity(): ViewerIdentity {
        val rng = SecureRandom()
        val idBytes = ByteArray(8); rng.nextBytes(idBytes)
        val devId = idBytes.joinToString("") { "%02x".format(it) }
        val nonceBytes = ByteArray(16); rng.nextBytes(nonceBytes)
        val requestNonce = nonceBytes.joinToString("") { "%02x".format(it) }

        val devNameRaw = try {
            Settings.Global.getString(contentResolver, Settings.Global.DEVICE_NAME)
        } catch (_: Throwable) {
            null
        }
        val devName = (devNameRaw?.takeIf { it.isNotBlank() }
            ?: "${Build.MANUFACTURER} ${Build.MODEL}".trim())
            .replace("|", "_")
            .replace("\n", "")
            .replace("\r", "")

        return ViewerIdentity(devId, devName, requestNonce)
    }

    private fun configureDecoderForSession(surface: Surface, myGen: Long, csd: ByteArray?) {
        if (!streaming.get() || sessionGen.get() != myGen || !modeReady.get() || !surface.isValid) {
            return
        }
        decoder.configure(surface, videoW, videoH, csd) { ptsUs ->
            if (!streaming.get() || sessionGen.get() != myGen || !modeReady.get()) {
                return@configure
            }
            val frameSeq = ptsToFrameSeq.remove(ptsUs) ?: return@configure
            val firstAck = !firstFrameAcked.getAndSet(true)
            if (firstAck) {
                uiState = "Streaming"
                enqueueFeedback(frameSeq)
            } else if (frameSeq % 60 == 0) {
                enqueueFeedback(frameSeq)
            }
        }
    }

    private fun setKeepAwake(awake: Boolean) {
        runOnUiThread {
            if (awake) window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
            else window.clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        }
    }

    private fun formatFriendlyError(t: Throwable): String = when (t) {
        is ConnectException -> "Host is not listening yet. Start sharing in DeskWing on your PC and check the USB cable or Wi-Fi."
        is SocketTimeoutException -> "Connection timed out. Verify your PC is reachable and DeskWing is listening."
        is UnknownHostException -> "Invalid host IP address."
        is SSLException -> "TLS verification failed (${t.message ?: "certificate mismatch"})."
        is EOFException -> "Connection lost (cable unplugged or host closed)."
        else -> "Stream error (${t.javaClass.simpleName}: ${t.message ?: "check connection"})."
    }

    private fun connectTo(host: DiscoveredHost) {
        if (streaming.get()) {
            disconnect("Reconnecting...", isError = false)
        }
        if (!streaming.compareAndSet(false, true)) return
        lastConnectedHost = host
        val myGen = sessionGen.incrementAndGet()
        setKeepAwake(true)
        activeSurfaceKey++
        uiState = "Connecting"
        statusIsError = false
        verificationBanner = ""
        statusMessage = "Connecting to ${host.name}..."
        writerQueue.clear()
        synchronized(pendingMoveLock) { pendingMovePacket = null }
        ptsToFrameSeq.clear()
        firstFrameAcked.set(false)
        modeReady.set(false)
        screenBlanked.set(false)
        hostSessionId.set(0L)
        sessionControlAuthorized.set(false)
        lastHeartbeatRttMs = -1L

        thread(name = "DeskWingNet-$myGen") {
            var endReason = "Ready"
            var endIsError = false
            var canAutoRetry = false
            try {
                val identity = createEphemeralIdentity()
                val sock: Socket = if (host.isTls) {
                    val (tlsSock, fp) = LanDiscovery.connectPinnedTls(host.ip, host.port, host.fingerprintPrefix)
                    runOnUiThread {
                        if (sessionGen.get() == myGen) {
                            verificationBanner = "TLS · Host FP: ${fp.take(12)}..."
                        }
                    }
                    tlsSock
                } else {
                    Socket().apply {
                        tcpNoDelay = true
                        connect(InetSocketAddress(host.ip, host.port), 3000)
                    }
                }

                socket = sock
                val out = sock.getOutputStream()
                outputStream = out
                val input = DataInputStream(sock.getInputStream())

                thread(name = "DeskWingWriter-$myGen") {
                    try {
                        var lastPingMs = System.currentTimeMillis()
                        while (streaming.get() && sessionGen.get() == myGen) {
                            val pkt = writerQueue.poll(16, java.util.concurrent.TimeUnit.MILLISECONDS)
                            if (pkt != null) {
                                out.write(pkt)
                                out.flush()
                            } else {
                                val movePkt = synchronized(pendingMoveLock) {
                                    val p = pendingMovePacket
                                    pendingMovePacket = null
                                    p
                                }
                                if (movePkt != null) {
                                    out.write(movePkt)
                                    out.flush()
                                }
                            }
                            val nowMs = System.currentTimeMillis()
                            if (nowMs - lastPingMs >= 2000) {
                                lastPingMs = nowMs
                                val sentUs = System.nanoTime() / 1000
                                lastHeartbeatSentUs = sentUs
                                val hb = Protocol.buildPacket(Protocol.MSG_HEARTBEAT, seq.getAndIncrement(), modeGen, sentUs)
                                out.write(hb)
                                out.flush()
                            }
                        }
                    } catch (_: Throwable) {
                    }
                }

                var lastRendered = decoder.renderedFrameCount.get()
                var windowStartNs = System.nanoTime()

                while (streaming.get() && sessionGen.get() == myGen) {
                    val pkt = Protocol.readPacket(input)
                    if (pkt == null) {
                        Log.i("DeskWing", "Clean stream EOF at packet boundary")
                        endReason = "Ready"
                        break
                    }
                    val (hdr, payload) = pkt
                    when (hdr.type) {
                        Protocol.MSG_CLOSE -> {
                            Log.i("DeskWing", "Host closed session cleanly")
                            endReason = "Ready"
                            break
                        }
                        Protocol.MSG_HEARTBEAT -> {
                            if (hdr.timestampUs > 0 && hdr.timestampUs == lastHeartbeatSentUs) {
                                val rttUs = (System.nanoTime() / 1000) - hdr.timestampUs
                                if (rttUs >= 0) lastHeartbeatRttMs = (rttUs / 1000L).coerceAtLeast(1L)
                            }
                        }
                        Protocol.MSG_AUTH_CHALLENGE -> {
                            val challenge = String(payload, Charsets.UTF_8)
                            val reqCtrl = if (touchMode != Protocol.TouchMode.VIEW_ONLY) "1" else "0"
                            val pairMsg = "$challenge|${identity.deviceId}|${identity.deviceName}|${identity.requestNonce}|$reqCtrl"
                            val pairPkt = Protocol.buildPacket(
                                Protocol.MSG_PAIR_REQUEST, seq.getAndIncrement(), modeGen,
                                System.nanoTime() / 1000, pairMsg.toByteArray(Charsets.UTF_8)
                            )
                            writerQueue.offer(pairPkt)
                            runOnUiThread {
                                if (sessionGen.get() != myGen) return@runOnUiThread
                                uiState = "WaitingForApproval"
                                statusIsError = false
                                statusMessage = "Approve ${identity.deviceName} on your PC to start streaming."
                            }
                        }
                        Protocol.MSG_PAIR_RESPONSE -> {
                            val resp = String(payload, Charsets.UTF_8)
                            val parts = resp.split("|")
                            if (parts.isNotEmpty() && parts[0] == "OK") {
                                val code = parts.getOrNull(1) ?: ""
                                val hostFp = parts.getOrNull(2) ?: ""
                                val sid = parts.getOrNull(3)?.toLongOrNull() ?: 0L
                                val pcGrantedControl = parts.getOrNull(4) == "1"
                                if (sid != 0L) hostSessionId.set(sid)
                                if (hostFp.isNotEmpty() && hostFp != "demo") {
                                    val allowCtrl = pcGrantedControl && (touchMode != Protocol.TouchMode.VIEW_ONLY)
                                    sessionControlAuthorized.set(allowCtrl)
                                    if (!pcGrantedControl) {
                                        runOnUiThread {
                                            if (sessionGen.get() != myGen) return@runOnUiThread
                                            touchMode = Protocol.TouchMode.VIEW_ONLY
                                        }
                                    }
                                } else {
                                    sessionControlAuthorized.set(false)
                                    runOnUiThread {
                                        if (sessionGen.get() != myGen) return@runOnUiThread
                                        touchMode = Protocol.TouchMode.VIEW_ONLY
                                    }
                                }
                                runOnUiThread {
                                    if (sessionGen.get() != myGen) return@runOnUiThread
                                    uiState = "Connecting"
                                    statusIsError = false
                                    if (code.isNotEmpty() && code != "DEMO") {
                                        verificationBanner = "Verified Code: $code"
                                    }
                                    statusMessage = "Approved. Waiting for display..."
                                }
                            } else {
                                val reason = parts.getOrNull(1) ?: "DENIED"
                                endIsError = true
                                endReason = when (reason) {
                                    "TIMEOUT" -> "PC approval timed out. Tap Connect to try again."
                                    "PAIRING_REQUIRED", "REVOKED_OR_INVALID" -> "Fresh PC approval is required. Tap Connect to try again."
                                    else -> "Connection denied on PC ($reason)."
                                }
                                break
                            }
                        }
                        Protocol.MSG_MODE_SET -> {
                            val mode = Protocol.decodeModeSet(payload) ?: continue
                            videoW = mode.width
                            videoH = mode.height
                            targetHz = mode.refreshHz
                            modeGen = hdr.modeGen
                            if (hostSessionId.get() == 0L && hdr.timestampUs != 0L) {
                                hostSessionId.set(hdr.timestampUs)
                            }
                            ptsToFrameSeq.clear()
                            firstFrameAcked.set(false)
                            val wasBlanked = screenBlanked.getAndSet(false)
                            modeReady.set(true)
                            runOnUiThread {
                                if (sessionGen.get() != myGen) return@runOnUiThread
                                if (wasBlanked) activeSurfaceKey++
                                streamVideoW = mode.width
                                streamVideoH = mode.height
                                statsText = "0.0 fps / ${mode.refreshHz} Hz · ${mode.width}×${mode.height}"
                            }
                            synchronized(surfaceLock) {
                                if (streaming.get() && sessionGen.get() == myGen && !wasBlanked) {
                                    activeSurface?.surface?.let { s ->
                                        if (s.isValid) configureDecoderForSession(s, myGen, null)
                                    }
                                }
                            }
                        }
                        Protocol.MSG_AVC_CONFIG -> {
                            decoder.updateCsd(payload)
                            val wasBlanked = screenBlanked.getAndSet(false)
                            if (wasBlanked) {
                                runOnUiThread {
                                    if (sessionGen.get() == myGen) activeSurfaceKey++
                                }
                            } else {
                                synchronized(surfaceLock) {
                                    if (streaming.get() && sessionGen.get() == myGen && modeReady.get()) {
                                        activeSurface?.surface?.let { s ->
                                            if (s.isValid) configureDecoderForSession(s, myGen, payload)
                                        }
                                    }
                                }
                            }
                        }
                        Protocol.MSG_AUDIO_CONFIG -> {
                            val ac = Protocol.decodeAudioConfig(payload) ?: continue
                            audioPlayer.configure(ac.sampleRate, ac.channels, ac.bitsPerSample)
                        }
                        Protocol.MSG_AUDIO_FRAME -> {
                            audioPlayer.writePcm(payload)
                        }
                        Protocol.MSG_CLIPBOARD_SYNC -> {
                            val text = String(payload, Charsets.UTF_8)
                            if (text.isNotEmpty()) applyHostClipboard(text)
                        }
                        Protocol.MSG_SCREEN_BLANK -> {
                            screenBlanked.set(true)
                            synchronized(surfaceLock) {
                                decoder.release(clearCsd = false)
                            }
                            runOnUiThread {
                                if (sessionGen.get() != myGen) return@runOnUiThread
                                uiState = "Blanked"
                                statusMessage = "Host screen blanked or locked."
                            }
                        }
                        Protocol.MSG_VIDEO_FRAME -> {
                            if (payload.size <= 1) continue
                            val isIdr = (payload[0].toInt() and 0x01) != 0
                            val au = payload.copyOfRange(1, payload.size)
                            if (ptsToFrameSeq.size > 300) {
                                ptsToFrameSeq.clear()
                            }
                            ptsToFrameSeq[hdr.timestampUs] = hdr.sequence
                            decoder.decodeFrame(au, isIdr, hdr.timestampUs)
                            val nowNs = System.nanoTime()
                            if (nowNs - windowStartNs >= 1_000_000_000L) {
                                val curRendered = decoder.renderedFrameCount.get()
                                val fps = (curRendered - lastRendered) * 1_000_000_000.0 / (nowNs - windowStartNs)
                                lastRendered = curRendered
                                val rttPart = if (lastHeartbeatRttMs >= 0) " · ${lastHeartbeatRttMs} ms" else ""
                                val fpsStr = String.format("%.1f fps / %d Hz%s · %dx%d", fps, targetHz, rttPart, videoW, videoH)
                                Log.i("DeskWing", "Rendered: $fpsStr")
                                runOnUiThread {
                                    if (sessionGen.get() != myGen) return@runOnUiThread
                                    statsText = fpsStr
                                }
                                windowStartNs = nowNs
                            }
                        }
                    }
                }
            } catch (t: Throwable) {
                if (streaming.get() && sessionGen.get() == myGen) {
                    Log.e("DeskWing", "Stream error", t)
                    endReason = formatFriendlyError(t)
                    endIsError = true
                    canAutoRetry = t is EOFException || t is ConnectException || t is SocketTimeoutException
                }
            } finally {
                if (sessionGen.get() == myGen) {
                    disconnect(endReason, isError = endIsError)
                    if (canAutoRetry && autoReconnect) {
                        val retryHost = lastConnectedHost
                        if (retryHost != null) {
                            Thread.sleep(2000)
                            if (autoReconnect && !streaming.get()) {
                                runOnUiThread { connectTo(retryHost) }
                            }
                        }
                    }
                }
            }
        }
    }

    private fun enqueueIdrRequest() {
        if (!streaming.get()) return
        val pkt = Protocol.buildPacket(Protocol.MSG_IDR_REQUEST, seq.getAndIncrement(), modeGen, System.nanoTime() / 1000)
        writerQueue.offer(pkt)
    }

    private fun enqueueFeedback(frameSeq: Int) {
        if (!streaming.get() || frameSeq <= 0) return
        val fbPayload = Protocol.encodeFeedback(frameSeq, modeGen, hostSessionId.get())
        val pkt = Protocol.buildPacket(Protocol.MSG_FEEDBACK, seq.getAndIncrement(), modeGen, System.nanoTime() / 1000, fbPayload)
        writerQueue.offer(pkt)
    }

    private fun enqueueInput(action: Byte, normX: Int, normY: Int, scrollX: Short = 0, scrollY: Short = 0) {
        if (!streaming.get() || !sessionControlAuthorized.get()) return
        val payload = Protocol.encodeInputEvent(action, 0, normX, normY, scrollX, scrollY)
        val pkt = Protocol.buildPacket(Protocol.MSG_INPUT_EVENT, seq.getAndIncrement(), modeGen, System.nanoTime() / 1000, payload)
        if (action == Protocol.INPUT_MOVE) {
            synchronized(pendingMoveLock) { pendingMovePacket = pkt }
        } else {
            writerQueue.offer(pkt)
        }
    }

    private fun disconnect(reason: String, isError: Boolean = false) {
        if (!streaming.compareAndSet(true, false)) {
            synchronized(pendingMoveLock) { pendingMovePacket = null }
            writerQueue.clear()
            runOnUiThread {
                uiState = "Idle"
                statusIsError = isError
                statusMessage = reason
            }
            return
        }
        sessionGen.incrementAndGet()
        setKeepAwake(false)
        sessionControlAuthorized.set(false)
        modeReady.set(false)
        screenBlanked.set(false)
        firstFrameAcked.set(false)
        hostSessionId.set(0L)
        synchronized(pendingMoveLock) { pendingMovePacket = null }
        writerQueue.clear()
        ptsToFrameSeq.clear()
        lastTouchX = 0f
        lastTouchY = 0f
        downTimeMs = 0L
        trackpadMoved = false
        twoFingerDownCount = 0
        try { socket?.close() } catch (_: Throwable) {}
        socket = null
        outputStream = null
        audioPlayer.release()
        synchronized(surfaceLock) {
            decoder.release(clearCsd = true)
        }
        runOnUiThread {
            uiState = "Idle"
            toolbarExpanded = false
            showKeyboardBar = false
            verificationBanner = ""
            statusIsError = isError
            statusMessage = reason
            statsText = "0.0 fps / ${targetHz} Hz · ${videoW}×${videoH}"
        }
    }

    override fun onDestroy() {
        discoveryRunning.set(false)
        autoReconnect = false
        disconnect("Closed", isError = false)
        super.onDestroy()
    }
}
