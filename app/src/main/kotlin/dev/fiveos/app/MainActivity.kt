package dev.fiveos.app

import android.content.Intent
import android.os.Bundle
import android.widget.Toast
import androidx.activity.ComponentActivity
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.compose.setContent
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.padding
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Build
import androidx.compose.material.icons.filled.Home
import androidx.compose.material.icons.filled.Info
import androidx.compose.material3.Icon
import androidx.compose.material3.NavigationBar
import androidx.compose.material3.NavigationBarItem
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import dev.fiveos.app.core.ContainerStore
import dev.fiveos.app.core.DeviceProfile
import dev.fiveos.app.core.ImageImporter
import dev.fiveos.app.core.NativeBridge
import dev.fiveos.app.core.OsContainer
import dev.fiveos.app.core.RuntimeSelfTestResult
import dev.fiveos.app.engines.EngineOrchestrator
import dev.fiveos.app.service.GuestSessionService
import dev.fiveos.app.ui.BgObsidian
import dev.fiveos.app.ui.DashboardScreen
import dev.fiveos.app.ui.DiagnosticsScreen
import dev.fiveos.app.ui.GuestDisplayActivity
import dev.fiveos.app.ui.FiveOsTheme
import dev.fiveos.app.ui.SetupScreen
import dev.fiveos.app.ui.SurfaceCard
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

class MainActivity : ComponentActivity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContent {
            FiveOsTheme {
                FiveOsRootShell()
            }
        }
    }
}

@Composable
private fun FiveOsRootShell() {
    val ctx = LocalContext.current
    val scope = rememberCoroutineScope()

    val profile = remember { DeviceProfile.probe(ctx) }
    val store = remember { ContainerStore(ctx) }

    var containers by remember { mutableStateOf(store.loadAll(profile)) }
    val session by EngineOrchestrator.state.collectAsState()

    var selectedTab by remember { mutableIntStateOf(0) }
    var pendingImportTarget by remember { mutableStateOf<OsContainer?>(null) }
    var importBusyId by remember { mutableStateOf<String?>(null) }
    var importStatus by remember { mutableStateOf<String?>(null) }

    var selfTest by remember { mutableStateOf<RuntimeSelfTestResult?>(null) }
    var runningTest by remember { mutableStateOf(false) }
    var lastCrash by remember { mutableStateOf(FiveOsApp.readLastCrash(ctx)) }

    var renderScale by remember { mutableIntStateOf(profile.recommendedRenderScale) }
    var reduceBlur by remember { mutableStateOf(profile.isMaliJobManager) }
    var targetHz by remember { mutableIntStateOf(profile.panelRefreshHz) }

    val imagePicker = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        val target = pendingImportTarget
        pendingImportTarget = null
        if (uri == null || target == null) return@rememberLauncherForActivityResult

        importBusyId = target.id
        importStatus = "Opening selected image..."
        scope.launch {
            val tuned = target.copy(
                renderScalePercent = renderScale,
                reduceHeavyBlur = reduceBlur,
                targetHz = targetHz,
            )
            val outcome = ImageImporter.importFromUri(ctx, tuned, uri) { msg ->
                importStatus = msg
            }
            importBusyId = null
            importStatus = null
            if (outcome.ok) {
                val updated = tuned.copy(
                    imageImported = true,
                    bionicPatched = outcome.bionicPatched,
                    diskSizeMb = outcome.sizeMb,
                    summary = outcome.message,
                )
                containers = store.upsert(updated, profile)
                Toast.makeText(ctx, "Imported ${updated.name}!", Toast.LENGTH_LONG).show()
            } else {
                Toast.makeText(ctx, "Import failed: ${outcome.message}", Toast.LENGTH_LONG).show()
            }
        }
    }

    Scaffold(
        containerColor = BgObsidian,
        bottomBar = {
            NavigationBar(containerColor = SurfaceCard) {
                NavigationBarItem(
                    selected = selectedTab == 0,
                    onClick = { selectedTab = 0 },
                    icon = { Icon(Icons.Default.Home, contentDescription = "Systems") },
                    label = { Text("Systems") },
                )
                NavigationBarItem(
                    selected = selectedTab == 1,
                    onClick = { selectedTab = 1 },
                    icon = { Icon(Icons.Default.Info, contentDescription = "Probe") },
                    label = { Text("Live Probe") },
                )
                NavigationBarItem(
                    selected = selectedTab == 2,
                    onClick = { selectedTab = 2 },
                    icon = { Icon(Icons.Default.Build, contentDescription = "Setup") },
                    label = { Text("Tune & Setup") },
                )
            }
        },
    ) { padding ->
        Box(modifier = Modifier.fillMaxSize().padding(padding)) {
            when (selectedTab) {
                0 -> DashboardScreen(
                    profile = profile,
                    containers = containers,
                    session = session,
                    importBusyId = importBusyId,
                    importStatus = importStatus,
                    nativeLoadError = NativeBridge.nativeLoadError,
                    lastCrash = lastCrash,
                    onDismissCrash = {
                        FiveOsApp.clearLastCrash(ctx)
                        lastCrash = null
                    },
                    onStartDemo = {
                        val res = EngineOrchestrator.startDemoZeroCopy(ctx, profile)
                        if (res.isSuccess) {
                            GuestSessionService.start(ctx, "120Hz Zero-Copy Pipeline Test")
                            ctx.startActivity(Intent(ctx, GuestDisplayActivity::class.java))
                        } else {
                            Toast.makeText(ctx, res.exceptionOrNull()?.message ?: "Demo failed", Toast.LENGTH_LONG).show()
                        }
                    },
                    onImportImage = { c ->
                        pendingImportTarget = c
                        imagePicker.launch(arrayOf("*/*"))
                    },
                    onBootContainer = { c ->
                        val tuned = c.copy(
                            renderScalePercent = renderScale,
                            reduceHeavyBlur = reduceBlur,
                            targetHz = targetHz,
                        )
                        val res = EngineOrchestrator.startContainer(ctx, tuned, profile)
                        if (res.isSuccess) {
                            GuestSessionService.start(ctx, tuned.name)
                            ctx.startActivity(Intent(ctx, GuestDisplayActivity::class.java))
                        } else {
                            Toast.makeText(ctx, res.exceptionOrNull()?.message ?: "Launch failed", Toast.LENGTH_LONG).show()
                        }
                    },
                    onResumeActive = {
                        ctx.startActivity(Intent(ctx, GuestDisplayActivity::class.java))
                    },
                    onStopActive = {
                        GuestSessionService.stop(ctx)
                        EngineOrchestrator.stopActive()
                    },
                )

                1 -> DiagnosticsScreen(
                    profile = profile,
                    selfTest = selfTest,
                    runningTest = runningTest,
                    nativeLoadError = NativeBridge.nativeLoadError,
                    lastCrash = lastCrash,
                    onRunSelfTest = {
                        runningTest = true
                        scope.launch {
                            val res = withContext(Dispatchers.IO) { NativeBridge.runRuntimeSelfTest(ctx) }
                            selfTest = res
                            runningTest = false
                        }
                    },
                )

                2 -> SetupScreen(
                    profile = profile,
                    renderScale = renderScale,
                    reduceBlur = reduceBlur,
                    targetHz = targetHz,
                    onChangeRenderScale = { pct ->
                        renderScale = pct
                        containers = containers.map { it.copy(renderScalePercent = pct) }
                        store.saveAll(containers)
                    },
                    onToggleBlur = { blur ->
                        reduceBlur = blur
                        containers = containers.map { it.copy(reduceHeavyBlur = blur) }
                        store.saveAll(containers)
                    },
                    onChangeHz = { hz ->
                        targetHz = hz
                        containers = containers.map { it.copy(targetHz = hz) }
                        store.saveAll(containers)
                    },
                )
            }
        }
    }
}
