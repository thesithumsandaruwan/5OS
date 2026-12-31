package dev.fiveos.app.ui

import android.os.Bundle
import android.view.Choreographer
import android.view.MotionEvent
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.View
import android.view.WindowInsets
import android.view.WindowInsetsController
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.statusBarsPadding
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.viewinterop.AndroidView
import dev.fiveos.app.core.DisplayFrameStats
import dev.fiveos.app.core.NativeBridge
import dev.fiveos.app.engines.EngineOrchestrator
import dev.fiveos.app.service.GuestSessionService
import kotlinx.coroutines.delay

/**
 * Fullscreen zero-copy guest OS display activity.
 * Connects a hardware SurfaceView directly to our native ASurfaceControl compositor,
 * locks presentation to Choreographer 120Hz VSYNC, forwards multi-touch events,
 * and suspends VSYNC immediately onPause() for 0% background GPU burn!
 */
class GuestDisplayActivity : ComponentActivity(), Choreographer.FrameCallback {
    private var vsyncActive = false
    private var refreshHz = 120

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        refreshHz = runCatching {
            @Suppress("DEPRECATION")
            display?.refreshRate?.toInt() ?: 120
        }.getOrDefault(120).coerceIn(60, 144)

        setContent {
            FiveOsTheme {
                GuestDisplayScreen(
                    onAttachSurface = { sv -> attachSurfaceView(sv) },
                    onReturnToHost = { finish() },
                    onStopGuest = {
                        GuestSessionService.stop(this)
                        EngineOrchestrator.stopActive()
                        finish()
                    },
                )
            }
        }
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus) hideSystemBars()
    }

    override fun onResume() {
        super.onResume()
        hideSystemBars()
        vsyncActive = true
        Choreographer.getInstance().postFrameCallback(this)
    }

    override fun onPause() {
        vsyncActive = false
        Choreographer.getInstance().removeFrameCallback(this)
        super.onPause()
    }

    override fun doFrame(frameTimeNanos: Long) {
        if (!vsyncActive) return
        NativeBridge.safeOnVsync(frameTimeNanos, refreshHz)
        Choreographer.getInstance().postFrameCallback(this)
    }

    private fun hideSystemBars() {
        runCatching {
            window.insetsController?.let { ctrl ->
                ctrl.hide(WindowInsets.Type.statusBars() or WindowInsets.Type.navigationBars())
                ctrl.systemBarsBehavior = WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
            }
        }
    }

    private fun attachSurfaceView(sv: SurfaceView) {
        sv.holder.addCallback(object : SurfaceHolder.Callback {
            override fun surfaceCreated(holder: SurfaceHolder) {
                val f = holder.surfaceFrame
                NativeBridge.safeAttachSurface(holder.surface, f.width(), f.height())
            }

            override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {
                NativeBridge.safeAttachSurface(holder.surface, width, height)
            }

            override fun surfaceDestroyed(holder: SurfaceHolder) {
                NativeBridge.safeDetachSurface()
            }
        })
        sv.setOnTouchListener { view: View, ev: MotionEvent ->
            val w = view.width.coerceAtLeast(1).toFloat()
            val h = view.height.coerceAtLeast(1).toFloat()
            val idx = ev.actionIndex
            val pid = ev.getPointerId(idx)
            NativeBridge.safeSendTouch(
                ev.actionMasked,
                pid,
                ev.getX(idx) / w,
                ev.getY(idx) / h,
                ev.eventTime * 1_000_000L,
            )
            true
        }
    }
}

@Composable
private fun GuestDisplayScreen(
    onAttachSurface: (SurfaceView) -> Unit,
    onReturnToHost: () -> Unit,
    onStopGuest: () -> Unit,
) {
    val session by EngineOrchestrator.state.collectAsState()
    var stats by remember { mutableStateOf(DisplayFrameStats(0, 0f, 0, 0, 0, 0, 120)) }
    var menuOpen by remember { mutableStateOf(false) }

    LaunchedEffect(Unit) {
        while (true) {
            stats = NativeBridge.getDisplayStats()
            delay(250)
        }
    }

    Box(modifier = Modifier.fillMaxSize().background(Color.Black)) {
        AndroidView(
            factory = { ctx ->
                SurfaceView(ctx).also { onAttachSurface(it) }
            },
            modifier = Modifier.fillMaxSize(),
        )

        // Compact floating telemetry & quick-return HUD pill
        Row(
            modifier = Modifier
                .align(Alignment.TopCenter)
                .statusBarsPadding()
                .padding(top = 12.dp, start = 12.dp, end = 12.dp)
                .background(Color(0xCC090D16), RoundedCornerShape(999.dp))
                .padding(horizontal = 14.dp, vertical = 6.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(10.dp),
        ) {
            Text(
                text = "${session.engineKind?.shortName ?: "OS"} · ${"%.1f".format(stats.fps)} FPS",
                color = AccentEmerald,
                fontSize = 12.sp,
                fontWeight = FontWeight.Bold,
                fontFamily = FontFamily.Monospace,
            )
            Text(
                text = "${stats.renderWidth}x${stats.renderHeight} · ${stats.avgPresentUs}us",
                color = TextSecondary,
                fontSize = 11.sp,
                fontFamily = FontFamily.Monospace,
            )
            OutlinedButton(
                onClick = { menuOpen = !menuOpen },
                shape = RoundedCornerShape(999.dp),
                modifier = Modifier.height(28.dp),
                contentPadding = androidx.compose.foundation.layout.PaddingValues(horizontal = 10.dp, vertical = 0.dp),
            ) {
                Text(if (menuOpen) "Hide" else "Menu", fontSize = 11.sp, color = AccentCyan)
            }
        }

        // Quick-Action Overlay Panel (instant switch back to Host HyperOS or stop guest)
        if (menuOpen) {
            Surface(
                modifier = Modifier
                    .align(Alignment.BottomCenter)
                    .fillMaxWidth()
                    .padding(16.dp),
                shape = RoundedCornerShape(20.dp),
                color = Color(0xEE111827),
            ) {
                Column(modifier = Modifier.padding(16.dp)) {
                    Text(
                        text = session.activeContainerName.ifEmpty { "Active Guest OS" },
                        color = TextPrimary,
                        fontWeight = FontWeight.Bold,
                        fontSize = 16.sp,
                    )
                    Text(
                        text = session.statusLine,
                        color = TextSecondary,
                        fontSize = 12.sp,
                    )
                    Spacer(Modifier.height(10.dp))
                    // Show latest 4 runtime log lines
                    session.logs.takeLast(4).forEach { line ->
                        Text(
                            text = line,
                            color = AccentCyan,
                            fontSize = 11.sp,
                            fontFamily = FontFamily.Monospace,
                            maxLines = 1,
                        )
                    }
                    Spacer(Modifier.height(14.dp))
                    Row(horizontalArrangement = Arrangement.spacedBy(10.dp), modifier = Modifier.fillMaxWidth()) {
                        Button(
                            onClick = onReturnToHost,
                            modifier = Modifier.weight(1f),
                            colors = ButtonDefaults.buttonColors(containerColor = AccentCyan),
                        ) {
                            Text("Back to Host OS", color = Color(0xFF03101B), fontWeight = FontWeight.Bold)
                        }
                        Button(
                            onClick = onStopGuest,
                            modifier = Modifier.weight(1f),
                            colors = ButtonDefaults.buttonColors(containerColor = AccentRose),
                        ) {
                            Text("Shut Down Guest", color = Color.White, fontWeight = FontWeight.Bold)
                        }
                    }
                }
            }
        }
    }
}
