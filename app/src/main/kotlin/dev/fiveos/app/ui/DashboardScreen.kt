package dev.fiveos.app.ui

import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import android.widget.Toast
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
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.Card
import androidx.compose.material3.CardDefaults
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import dev.fiveos.app.core.DeviceProfile
import dev.fiveos.app.core.EngineKind
import dev.fiveos.app.core.OsContainer
import dev.fiveos.app.engines.EngineSessionState

@Composable
fun DashboardScreen(
    profile: DeviceProfile,
    containers: List<OsContainer>,
    session: EngineSessionState,
    importBusyId: String?,
    importStatus: String?,
    nativeLoadError: String?,
    lastCrash: String?,
    onDismissCrash: () -> Unit,
    onStartDemo: () -> Unit,
    onImportImage: (OsContainer) -> Unit,
    onBootContainer: (OsContainer) -> Unit,
    onResumeActive: () -> Unit,
    onStopActive: () -> Unit,
) {
    val ctx = LocalContext.current

    LazyColumn(
        modifier = Modifier
            .fillMaxSize()
            .background(BgObsidian)
            .padding(horizontal = 16.dp),
        verticalArrangement = Arrangement.spacedBy(12.dp),
    ) {
        item {
            Spacer(Modifier.height(8.dp))
            Text(
                text = "5OS",
                color = TextPrimary,
                fontSize = 26.sp,
                fontWeight = FontWeight.ExtraBold,
            )
            Text(
                text = "Zero-Root · Locked Bootloader · Any ARM64 Android 12–17",
                color = AccentCyan,
                fontSize = 12.sp,
                fontWeight = FontWeight.Medium,
            )
        }

        if (nativeLoadError != null || lastCrash != null) {
            item {
                val diagText = buildString {
                    if (nativeLoadError != null) appendLine("Native bridge error: $nativeLoadError")
                    if (lastCrash != null) appendLine(lastCrash)
                }.trim()
                Card(
                    shape = RoundedCornerShape(16.dp),
                    colors = CardDefaults.cardColors(containerColor = Color(0xFF3F121D)),
                    modifier = Modifier.fillMaxWidth(),
                ) {
                    Column(modifier = Modifier.padding(14.dp)) {
                        Text(
                            text = if (nativeLoadError != null) "Native Bridge Warning" else "Previous Crash Captured",
                            color = AccentRose,
                            fontWeight = FontWeight.Bold,
                            fontSize = 14.sp,
                        )
                        Spacer(Modifier.height(4.dp))
                        Text(
                            text = diagText.take(450),
                            color = TextPrimary,
                            fontSize = 10.sp,
                            fontFamily = FontFamily.Monospace,
                        )
                        Spacer(Modifier.height(8.dp))
                        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                            OutlinedButton(onClick = {
                                val cm = ctx.getSystemService(Context.CLIPBOARD_SERVICE) as? ClipboardManager
                                cm?.setPrimaryClip(ClipData.newPlainText("5OS Diagnostic", diagText))
                                Toast.makeText(ctx, "Diagnostic log copied", Toast.LENGTH_SHORT).show()
                            }) {
                                Text("Copy Log", color = TextPrimary, fontSize = 12.sp)
                            }
                            if (lastCrash != null) {
                                OutlinedButton(onClick = onDismissCrash) {
                                    Text("Dismiss", color = TextSecondary, fontSize = 12.sp)
                                }
                            }
                        }
                    }
                }
            }
        }

        // Host Hardware & Auto-Tuning Banner (highlights Redmi Note 15 Pro 4G / Helio G200 / Mali-G57!)
        item {
            Card(
                shape = RoundedCornerShape(18.dp),
                colors = CardDefaults.cardColors(containerColor = SurfaceCard),
                modifier = Modifier.fillMaxWidth(),
            ) {
                Column(modifier = Modifier.padding(16.dp)) {
                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        horizontalArrangement = Arrangement.SpaceBetween,
                        verticalAlignment = Alignment.CenterVertically,
                    ) {
                        Column(modifier = Modifier.weight(1f)) {
                            Text(
                                text = "${profile.manufacturer.uppercase()} ${profile.model}",
                                color = TextPrimary,
                                fontWeight = FontWeight.Bold,
                                fontSize = 16.sp,
                            )
                            Text(
                                text = buildString {
                                    append("Android ${profile.androidVersion} (API ${profile.sdkInt})")
                                    if (profile.hyperOsVersion.isNotEmpty()) append(" · ${profile.hyperOsVersion}")
                                    append(" · ${profile.cpuCount} cores · ${"%.1f".format(profile.totalRamGb)} GB")
                                },
                                color = TextSecondary,
                                fontSize = 12.sp,
                            )
                        }
                        BadgePill(
                            text = "${profile.panelRefreshHz} Hz",
                            bg = Color(0xFF064E3B),
                            fg = AccentEmerald,
                        )
                    }
                    Spacer(Modifier.height(8.dp))
                    Text(
                        text = "${profile.gpuRenderer} · Kernel ${profile.kernelRelease.take(26)} (${profile.pageSize / 1024}K pages)",
                        color = TextSecondary,
                        fontSize = 11.sp,
                        fontFamily = FontFamily.Monospace,
                    )
                    Spacer(Modifier.height(8.dp))
                    Box(
                        modifier = Modifier
                            .fillMaxWidth()
                            .background(Color(0xFF172554), RoundedCornerShape(10.dp))
                            .padding(horizontal = 10.dp, vertical = 7.dp),
                    ) {
                        Text(
                            text = profile.tuningTag,
                            color = AccentCyan,
                            fontSize = 11.sp,
                            fontWeight = FontWeight.SemiBold,
                        )
                    }
                    Spacer(Modifier.height(10.dp))
                    Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                        BadgePill(
                            text = if (profile.engineAReady) "Engine A: READY" else "Engine A: Check",
                            bg = if (profile.engineAReady) Color(0xFF064E3B) else Color(0xFF451A03),
                            fg = if (profile.engineAReady) AccentEmerald else AccentAmber,
                        )
                        BadgePill(
                            text = when {
                                profile.engineBReady -> "Engine B AVF: READY"
                                profile.avfNeedsGrantOnly -> "Engine B AVF: Grant ADB"
                                else -> "Engine C1 Henge: Fallback"
                            },
                            bg = if (profile.engineBReady) Color(0xFF064E3B) else Color(0xFF1E293B),
                            fg = if (profile.engineBReady) AccentEmerald else TextSecondary,
                        )
                    }
                }
            }
        }

        // Active Running Session Card OR Instant Zero-Copy 120Hz Test Card
        item {
            if (session.running) {
                Card(
                    shape = RoundedCornerShape(16.dp),
                    colors = CardDefaults.cardColors(containerColor = Color(0xFF0B2922)),
                    modifier = Modifier.fillMaxWidth(),
                ) {
                    Column(modifier = Modifier.padding(14.dp)) {
                        Text(
                            text = "Running: ${session.activeContainerName}",
                            color = AccentEmerald,
                            fontWeight = FontWeight.Bold,
                            fontSize = 15.sp,
                        )
                        Text(session.statusLine, color = TextSecondary, fontSize = 12.sp)
                        Spacer(Modifier.height(10.dp))
                        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                            Button(
                                onClick = onResumeActive,
                                modifier = Modifier.weight(1f),
                                colors = ButtonDefaults.buttonColors(containerColor = AccentEmerald),
                            ) {
                                Text("Switch to Guest (<16ms)", color = Color(0xFF03101B), fontWeight = FontWeight.Bold)
                            }
                            OutlinedButton(onClick = onStopActive) {
                                Text("Stop", color = AccentRose)
                            }
                        }
                    }
                }
            } else {
                Card(
                    shape = RoundedCornerShape(16.dp),
                    colors = CardDefaults.cardColors(containerColor = SurfaceSubtle),
                    modifier = Modifier.fillMaxWidth(),
                ) {
                    Row(
                        modifier = Modifier
                            .fillMaxWidth()
                            .padding(14.dp),
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.SpaceBetween,
                    ) {
                        Column(modifier = Modifier.weight(1f)) {
                            Text(
                                text = "Test Zero-Copy ${profile.panelRefreshHz}Hz Pipeline",
                                color = TextPrimary,
                                fontWeight = FontWeight.Bold,
                                fontSize = 14.sp,
                            )
                            Text(
                                text = "Validates AHardwareBuffer + ASurfaceControl DPU scaling (${profile.recommendedRenderScale}%) immediately",
                                color = TextSecondary,
                                fontSize = 11.sp,
                            )
                        }
                        Button(
                            onClick = onStartDemo,
                            colors = ButtonDefaults.buttonColors(containerColor = AccentCyan),
                        ) {
                            Text("Launch", color = Color(0xFF03101B), fontWeight = FontWeight.Bold)
                        }
                    }
                }
            }
        }

        if (importBusyId != null && importStatus != null) {
            item {
                Card(
                    shape = RoundedCornerShape(14.dp),
                    colors = CardDefaults.cardColors(containerColor = Color(0xFF1E1B4B)),
                    modifier = Modifier.fillMaxWidth(),
                ) {
                    Column(modifier = Modifier.padding(14.dp)) {
                        Text("Preparing OS Container (No Root)...", color = AccentViolet, fontWeight = FontWeight.Bold)
                        Spacer(Modifier.height(4.dp))
                        Text(importStatus, color = TextPrimary, fontSize = 12.sp)
                        Spacer(Modifier.height(8.dp))
                        LinearProgressIndicator(modifier = Modifier.fillMaxWidth(), color = AccentCyan)
                    }
                }
            }
        }

        item {
            Text(
                text = "Unified Multi-OS Workspaces",
                color = TextPrimary,
                fontSize = 16.sp,
                fontWeight = FontWeight.Bold,
                modifier = Modifier.padding(top = 4.dp),
            )
        }

        items(containers, key = { it.id }) { item ->
            ContainerCard(
                container = item,
                busy = importBusyId != null,
                onImport = { onImportImage(item) },
                onBoot = { onBootContainer(item) },
            )
        }

        item { Spacer(Modifier.height(24.dp)) }
    }
}

@Composable
private fun ContainerCard(
    container: OsContainer,
    busy: Boolean,
    onImport: () -> Unit,
    onBoot: () -> Unit,
) {
    Card(
        shape = RoundedCornerShape(16.dp),
        colors = CardDefaults.cardColors(containerColor = SurfaceCard),
        modifier = Modifier.fillMaxWidth(),
    ) {
        Column(modifier = Modifier.padding(15.dp)) {
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.SpaceBetween,
                verticalAlignment = Alignment.CenterVertically,
            ) {
                Column(modifier = Modifier.weight(1f)) {
                    Text(container.name, color = TextPrimary, fontWeight = FontWeight.Bold, fontSize = 15.sp)
                    Text(
                        text = "${container.engine.shortName} · ${container.renderScalePercent}% scale · ${container.targetHz}Hz" +
                            if (container.reduceHeavyBlur) " · Blur-Lite" else "",
                        color = Color(container.family.accentHex),
                        fontSize = 11.sp,
                        fontWeight = FontWeight.SemiBold,
                    )
                }
                BadgePill(
                    text = if (container.imageImported) "${container.diskSizeMb} MB" else "Empty",
                    bg = if (container.imageImported) Color(0xFF064E3B) else SurfaceSubtle,
                    fg = if (container.imageImported) AccentEmerald else TextSecondary,
                )
            }
            Spacer(Modifier.height(6.dp))
            Text(container.summary, color = TextSecondary, fontSize = 12.sp)
            if (container.bionicPatched) {
                Spacer(Modifier.height(4.dp))
                Text(
                    text = "2 ns Bionic fast-path stubs active",
                    color = AccentEmerald,
                    fontSize = 11.sp,
                    fontWeight = FontWeight.Medium,
                )
            }
            Spacer(Modifier.height(12.dp))
            Row(horizontalArrangement = Arrangement.spacedBy(10.dp), modifier = Modifier.fillMaxWidth()) {
                OutlinedButton(
                    onClick = onImport,
                    enabled = !busy,
                    modifier = Modifier.weight(1f),
                ) {
                    Text(if (container.imageImported) "Replace Image" else "Import Image", color = AccentCyan)
                }
                Button(
                    onClick = onBoot,
                    enabled = !busy && (container.imageImported || container.engine == EngineKind.USERSPACE_ANDROID),
                    modifier = Modifier.weight(1f),
                    colors = ButtonDefaults.buttonColors(
                        containerColor = if (container.imageImported) AccentEmerald else SurfaceSubtle,
                    ),
                ) {
                    Text(
                        text = if (container.imageImported) "Boot OS" else "Dry-Boot Init",
                        color = if (container.imageImported) Color(0xFF03101B) else TextPrimary,
                        fontWeight = FontWeight.Bold,
                    )
                }
            }
        }
    }
}

@Composable
fun BadgePill(text: String, bg: Color, fg: Color) {
    Box(
        modifier = Modifier
            .background(bg, RoundedCornerShape(999.dp))
            .padding(horizontal = 10.dp, vertical = 4.dp),
    ) {
        Text(text = text, color = fg, fontSize = 11.sp, fontWeight = FontWeight.Bold)
    }
}
