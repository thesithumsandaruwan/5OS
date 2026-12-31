package dev.fiveos.app.ui

import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import android.content.Intent
import android.net.Uri
import android.provider.Settings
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
import androidx.compose.material3.FilterChip
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Switch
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

@Composable
fun SetupScreen(
    profile: DeviceProfile,
    renderScale: Int,
    reduceBlur: Boolean,
    targetHz: Int,
    onChangeRenderScale: (Int) -> Unit,
    onToggleBlur: (Boolean) -> Unit,
    onChangeHz: (Int) -> Unit,
) {
    val ctx = LocalContext.current
    val pkg = ctx.packageName

    val avfCmd = """
        adb shell pm grant $pkg android.permission.MANAGE_VIRTUAL_MACHINE
        adb shell pm grant $pkg android.permission.USE_CUSTOM_VIRTUAL_MACHINE
        adb shell "settings put global hidden_api_blacklist_exemptions 'Landroid/system/virtualmachine/VirtualMachine'"
    """.trimIndent()

    LazyColumn(
        modifier = Modifier
            .fillMaxSize()
            .background(BgObsidian)
            .padding(horizontal = 16.dp),
        verticalArrangement = Arrangement.spacedBy(12.dp),
    ) {
        item {
            Spacer(Modifier.height(8.dp))
            Text("Performance & Zero-Root Setup", color = TextPrimary, fontSize = 22.sp, fontWeight = FontWeight.Bold)
            Text(
                "Tuned for HyperOS Android 16/17 (MediaTek Helio G200 / Mali-G57 MC2) and all ARM64 Android devices.",
                color = TextSecondary,
                fontSize = 12.sp,
            )
        }

        // Mali-G57 MC2 & DPU Hardware Scaling Performance Tuner
        item {
            Card(
                shape = RoundedCornerShape(16.dp),
                colors = CardDefaults.cardColors(containerColor = SurfaceCard),
                modifier = Modifier.fillMaxWidth(),
            ) {
                Column(modifier = Modifier.padding(16.dp)) {
                    Text("GPU & Hardware DPU Scaling", color = AccentCyan, fontWeight = FontWeight.Bold, fontSize = 15.sp)
                    Spacer(Modifier.height(4.dp))
                    Text(
                        "Guest renders at the scaled resolution while your phone's Hardware Composer scales cleanly to ${profile.panelWidth}x${profile.panelHeight} at zero GPU cost. 75% is the sweet spot for Mali-G57 MC2 @ 120Hz.",
                        color = TextSecondary,
                        fontSize = 12.sp,
                    )
                    Spacer(Modifier.height(10.dp))
                    Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                        listOf(65 to "65% Turbo", 75 to "75% Smooth", 100 to "100% Native").forEach { (pct, label) ->
                            FilterChip(
                                selected = renderScale == pct,
                                onClick = { onChangeRenderScale(pct) },
                                label = { Text(label, fontSize = 12.sp) },
                            )
                        }
                    }
                    Spacer(Modifier.height(10.dp))
                    Text("Target Refresh Rate", color = TextPrimary, fontWeight = FontWeight.SemiBold, fontSize = 13.sp)
                    Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                        listOf(60, 90, 120).filter { it <= profile.panelRefreshHz + 1 }.forEach { hz ->
                            FilterChip(
                                selected = targetHz == hz,
                                onClick = { onChangeHz(hz) },
                                label = { Text("$hz Hz", fontSize = 12.sp) },
                            )
                        }
                    }
                    Spacer(Modifier.height(8.dp))
                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        horizontalArrangement = Arrangement.SpaceBetween,
                        verticalAlignment = Alignment.CenterVertically,
                    ) {
                        Column(modifier = Modifier.weight(1f)) {
                            Text("Reduce Heavy Gaussian Blurs", color = TextPrimary, fontWeight = FontWeight.SemiBold, fontSize = 13.sp)
                            Text("Recommended on 2-core Mali-G57 MC2 for locked 120Hz UI", color = TextSecondary, fontSize = 11.sp)
                        }
                        Switch(checked = reduceBlur, onCheckedChange = onToggleBlur)
                    }
                }
            }
        }

        // Step 1: Zero-PC HyperOS / Android 16-17 Child Process Limit Toggle
        item {
            Card(
                shape = RoundedCornerShape(16.dp),
                colors = CardDefaults.cardColors(containerColor = SurfaceCard),
                modifier = Modifier.fillMaxWidth(),
            ) {
                Column(modifier = Modifier.padding(16.dp)) {
                    Text("Step 1 · Lift 32-Process Limit (No PC, No Root)", color = AccentEmerald, fontWeight = FontWeight.Bold, fontSize = 15.sp)
                    Spacer(Modifier.height(4.dp))
                    Text(
                        "Android 14–17 (including HyperOS 3/4) includes a built-in toggle so full guest OSes with 60+ processes are never killed:\n" +
                            "Developer options → Enable 'Disable child process restrictions'.\n" +
                            "Also set Battery Saver for 5OS to 'No restrictions'.",
                        color = TextSecondary,
                        fontSize = 12.sp,
                    )
                    Spacer(Modifier.height(10.dp))
                    Row(horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                        Button(
                            onClick = {
                                runCatching {
                                    ctx.startActivity(Intent(Settings.ACTION_APPLICATION_DEVELOPMENT_SETTINGS))
                                }.onFailure {
                                    ctx.startActivity(Intent(Settings.ACTION_SETTINGS))
                                }
                            },
                            modifier = Modifier.weight(1f),
                            colors = ButtonDefaults.buttonColors(containerColor = AccentEmerald),
                        ) {
                            Text("Developer Options", color = Color(0xFF03101B), fontWeight = FontWeight.Bold)
                        }
                        OutlinedButton(
                            onClick = {
                                val intent = Intent(
                                    Settings.ACTION_APPLICATION_DETAILS_SETTINGS,
                                    Uri.fromParts("package", pkg, null),
                                )
                                ctx.startActivity(intent)
                            },
                            modifier = Modifier.weight(1f),
                        ) {
                            Text("App Battery", color = AccentCyan)
                        }
                    }
                }
            }
        }

        // Step 2: Optional One-Time Engine B (AVF/pKVM) Grant
        item {
            Card(
                shape = RoundedCornerShape(16.dp),
                colors = CardDefaults.cardColors(containerColor = SurfaceCard),
                modifier = Modifier.fillMaxWidth(),
            ) {
                Column(modifier = Modifier.padding(16.dp)) {
                    Text("Step 2 · Optional Engine B (AVF / pKVM) Grant", color = AccentViolet, fontWeight = FontWeight.Bold, fontSize = 15.sp)
                    Spacer(Modifier.height(4.dp))
                    Text(
                        if (profile.avfVmSupported) {
                            "Your kernel advertises AVF custom VMs! Run these 3 commands once via Wireless ADB / Shizuku (zero root, survives reboots) to boot Linux, Windows 11 ARM64, or Cuttlefish Android at EL2 speed:"
                        } else {
                            "Your current firmware did not report ro.boot.hypervisor.vm.supported=1 (common on MediaTek Helio 4G). Engine A (Android OEM OSes) and Engine C1 (Henge JIT for Linux/Windows) work without AVF! On AVF-capable devices, run:"
                        },
                        color = TextSecondary,
                        fontSize = 12.sp,
                    )
                    Spacer(Modifier.height(8.dp))
                    Text(
                        text = avfCmd,
                        color = AccentCyan,
                        fontSize = 10.sp,
                        fontFamily = FontFamily.Monospace,
                        modifier = Modifier
                            .fillMaxWidth()
                            .background(Color(0xFF060911), RoundedCornerShape(10.dp))
                            .padding(10.dp),
                    )
                    Spacer(Modifier.height(8.dp))
                    OutlinedButton(
                        onClick = {
                            val cm = ctx.getSystemService(Context.CLIPBOARD_SERVICE) as ClipboardManager
                            cm.setPrimaryClip(ClipData.newPlainText("5OS AVF Grant", avfCmd))
                            Toast.makeText(ctx, "AVF ADB commands copied", Toast.LENGTH_SHORT).show()
                        },
                        modifier = Modifier.fillMaxWidth(),
                    ) {
                        Text("Copy One-Time AVF Commands", color = AccentViolet)
                    }
                }
            }
        }

        item { Spacer(Modifier.height(24.dp)) }
    }
}
