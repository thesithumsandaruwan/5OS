package dev.fiveos.app.ui

import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import android.widget.Toast
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.Card
import androidx.compose.material3.CardDefaults
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import dev.fiveos.app.core.DeviceProfile
import dev.fiveos.app.core.RuntimeSelfTestResult

@Composable
fun DiagnosticsScreen(
    profile: DeviceProfile,
    selfTest: RuntimeSelfTestResult?,
    runningTest: Boolean,
    nativeLoadError: String? = null,
    lastCrash: String? = null,
    onRunSelfTest: () -> Unit,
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
            Text("Live Hardware & Runtime Probe", color = TextPrimary, fontSize = 22.sp, fontWeight = FontWeight.Bold)
            Text(
                "Executes libfiveos_rt.so natively without root to verify W^X, seccomp-bpf, Binder Arena RTT, and GPU paths.",
                color = TextSecondary,
                fontSize = 12.sp,
            )
        }

        item {
            Card(
                shape = RoundedCornerShape(16.dp),
                colors = CardDefaults.cardColors(containerColor = SurfaceCard),
                modifier = Modifier.fillMaxWidth(),
            ) {
                Column(modifier = Modifier.padding(16.dp)) {
                    Text("Engine A Live Native Self-Test", color = AccentCyan, fontWeight = FontWeight.Bold, fontSize = 15.sp)
                    Spacer(Modifier.height(6.dp))
                    if (selfTest == null) {
                        Text(
                            "Tap below to launch freestanding ARM64 libfiveos_rt.so --selftest on your device.",
                            color = TextSecondary,
                            fontSize = 12.sp,
                        )
                    } else {
                        MetricRow("Status", if (selfTest.ok) "PASSED (Zero-Root W^X OK)" else "FAILED", if (selfTest.ok) AccentEmerald else AccentRose)
                        MetricRow("Seccomp-BPF Filter (112 insns)", if (selfTest.seccompOk) "Installed (SECCOMP_RET_TRAP)" else "Refused", if (selfTest.seccompOk) AccentEmerald else AccentRose)
                        MetricRow("Binder Arena 64B RTT", "${selfTest.binderRttNs / 1000.0} us (${selfTest.binderRttNs} ns)", AccentCyan)
                        MetricRow("Isolated Property Lookup", "${selfTest.propLookupNs} ns", AccentCyan)
                        MetricRow("Fast-Path Virtual getuid()", "${selfTest.fastUidNs} ns", AccentEmerald)
                        MetricRow("Kernel Page Size", "${selfTest.pageSize} bytes", TextPrimary)
                        MetricRow("Fixed rt_entry_trampoline", selfTest.rtEntryHex, AccentViolet)
                        Spacer(Modifier.height(6.dp))
                        Text(selfTest.rawOutput, color = TextSecondary, fontSize = 10.sp, fontFamily = FontFamily.Monospace)
                    }
                    Spacer(Modifier.height(12.dp))
                    Row(horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                        Button(
                            onClick = onRunSelfTest,
                            enabled = !runningTest,
                            modifier = Modifier.weight(1f),
                            colors = ButtonDefaults.buttonColors(containerColor = AccentCyan),
                        ) {
                            Text(if (runningTest) "Benchmarking..." else "Run Live Self-Test", color = Color(0xFF03101B), fontWeight = FontWeight.Bold)
                        }
                        OutlinedButton(onClick = {
                            val report = buildReport(profile, selfTest, nativeLoadError, lastCrash)
                            val cm = ctx.getSystemService(Context.CLIPBOARD_SERVICE) as ClipboardManager
                            cm.setPrimaryClip(ClipData.newPlainText("5OS Probe", report))
                            Toast.makeText(ctx, "Diagnostic report copied", Toast.LENGTH_SHORT).show()
                        }) {
                            Text("Copy Report", color = TextPrimary)
                        }
                    }
                }
            }
        }

        item {
            Card(
                shape = RoundedCornerShape(16.dp),
                colors = CardDefaults.cardColors(containerColor = SurfaceCard),
                modifier = Modifier.fillMaxWidth(),
            ) {
                Column(modifier = Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
                    Text("Detailed Hardware Telemetry", color = TextPrimary, fontWeight = FontWeight.Bold, fontSize = 15.sp)
                    MetricRow(
                        "Native Bridge (.so)",
                        if (nativeLoadError == null) "Loaded OK (static libc++)" else "FAILED: $nativeLoadError",
                        if (nativeLoadError == null) AccentEmerald else AccentRose,
                    )
                    MetricRow("Device", "${profile.manufacturer} ${profile.model} (${profile.deviceCodename})")
                    MetricRow("Host OS", "Android ${profile.androidVersion} (SDK ${profile.sdkInt}) ${profile.hyperOsVersion}")
                    MetricRow("SoC / Platform", "${profile.socModel.ifEmpty { profile.boardPlatform }} (${profile.cpuCount} cores)")
                    MetricRow("Kernel", "${profile.kernelRelease} (${profile.pageSize}B pages)")
                    MetricRow("ARM64 Features", "LSE=${profile.hasLse} · PAC=${profile.hasPac}")
                    MetricRow("HyperOS All-Core Unlock", if (profile.affinityUnlocked) "Unlocked (all ${profile.cpuCount} cores)" else "Restricted", if (profile.affinityUnlocked) AccentEmerald else AccentAmber)
                    MetricRow("GPU Renderer", profile.gpuRenderer)
                    MetricRow("Mali Job Manager Mode", if (profile.isMaliJobManager) "Yes (DPU 75% scale recommended)" else "No / CSF / Non-Mali")
                    MetricRow("Tier 1 sp-hal Direct GPU", if (profile.sphalDirectReady) "Accessible (/vendor/lib64)" else "Fallback Tier 2/3", if (profile.sphalDirectReady) AccentEmerald else AccentAmber)
                    MetricRow("GPU Device Node", "mali0=${profile.devMaliAccessible} · kgsl=${profile.devKgslAccessible}")
                    MetricRow("Zero-Copy AHardwareBuffer", if (profile.hasAHardwareBuffer) "Supported" else "No", if (profile.hasAHardwareBuffer) AccentEmerald else AccentRose)
                    MetricRow("Cached memfd Arena", if (profile.hasMemfd) "Supported (MediaTek safe)" else "No", if (profile.hasMemfd) AccentEmerald else AccentRose)
                    MetricRow("Engine B AVF Custom VMs", if (profile.avfVmSupported) "Supported by kernel" else "Disabled by OEM TF-A (Engine A/C1 active)", if (profile.avfVmSupported) AccentEmerald else AccentAmber)
                    MetricRow("Engine B AF_VSOCK GPU", if (profile.hasVsock) "Kernel AF_VSOCK ready" else "Unavailable")
                }
            }
        }

        item { Spacer(Modifier.height(24.dp)) }
    }
}

@Composable
private fun MetricRow(label: String, value: String, valueColor: Color = TextPrimary) {
    Row(modifier = Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
        Text(label, color = TextSecondary, fontSize = 12.sp, modifier = Modifier.weight(0.45f))
        Text(
            value,
            color = valueColor,
            fontSize = 12.sp,
            fontWeight = FontWeight.SemiBold,
            fontFamily = FontFamily.Monospace,
            modifier = Modifier.weight(0.55f),
        )
    }
}

private fun buildReport(
    p: DeviceProfile,
    st: RuntimeSelfTestResult?,
    nativeLoadError: String?,
    lastCrash: String?,
): String = buildString {
    appendLine("=== 5OS Hardware & Runtime Report ===")
    appendLine("NativeBridge: ${nativeLoadError ?: "OK"}")
    appendLine("Device: ${p.manufacturer} ${p.model} (${p.deviceCodename})")
    appendLine("Android: ${p.androidVersion} (SDK ${p.sdkInt}) ${p.hyperOsVersion}")
    appendLine("SoC: ${p.socModel} / ${p.boardPlatform} · ${p.cpuCount} cores · ${"%.1f".format(p.totalRamGb)} GB RAM")
    appendLine("Kernel: ${p.kernelRelease} (pageSize=${p.pageSize})")
    appendLine("GPU: ${p.gpuVendor} / ${p.gpuRenderer} (isMali=${p.isMali}, JM=${p.isMaliJobManager}, sphal=${p.sphalDirectReady})")
    appendLine("Zero-Copy: AHB=${p.hasAHardwareBuffer}, memfd=${p.hasMemfd}, affinity=${p.affinityUnlocked}")
    appendLine("AVF: vm=${p.avfVmSupported}, pvm=${p.avfProtectedVmSupported}, vsock=${p.hasVsock}, perms=${p.avfPermissionGranted}/${p.avfCustomVmPermissionGranted}")
    if (st != null) appendLine("SelfTest: ${st.rawOutput}")
    if (lastCrash != null) {
        appendLine("--- Last Crash ---")
        appendLine(lastCrash)
    }
}
