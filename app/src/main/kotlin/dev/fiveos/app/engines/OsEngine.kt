package dev.fiveos.app.engines

import android.content.Context
import dev.fiveos.app.core.DeviceProfile
import dev.fiveos.app.core.EngineKind
import dev.fiveos.app.core.OsContainer
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow

data class EngineSessionState(
    val running: Boolean = false,
    val demoMode: Boolean = false,
    val activeContainerId: String? = null,
    val activeContainerName: String = "",
    val engineKind: EngineKind? = null,
    val statusLine: String = "Idle",
    val logs: List<String> = emptyList(),
)

interface OsEngine {
    val kind: EngineKind
    fun start(context: Context, container: OsContainer, profile: DeviceProfile, onLog: (String) -> Unit): Result<Unit>
    fun stop()
}

object EngineOrchestrator {
    private val _state = MutableStateFlow(EngineSessionState())
    val state: StateFlow<EngineSessionState> = _state.asStateFlow()

    private val engines: Map<EngineKind, OsEngine> = mapOf(
        EngineKind.USERSPACE_ANDROID to UserspaceAndroidEngine(),
        EngineKind.AVF_PKVM to AvfHypervisorEngine(),
        EngineKind.HENGE_JIT to HengeFallbackEngine(),
        EngineKind.DSU_BAREMETAL to DsuBareMetalEngine(),
    )

    private var activeEngine: OsEngine? = null

    fun appendLog(line: String) {
        val cur = _state.value
        val updated = (cur.logs + line).takeLast(120)
        _state.value = cur.copy(logs = updated, statusLine = line)
    }

    fun startDemoZeroCopy(context: Context, profile: DeviceProfile): Result<Unit> {
        stopActive()
        if (!dev.fiveos.app.core.NativeBridge.isNativeLoaded) {
            return Result.failure(
                IllegalStateException("Native bridge not loaded: ${dev.fiveos.app.core.NativeBridge.nativeLoadError ?: "unknown"}"),
            )
        }
        val demoSocket = java.io.File(context.cacheDir, "demo_display.sock")
        val ok = dev.fiveos.app.core.NativeBridge.safeStartDisplayBridge(
            demoSocket.absolutePath,
            profile.recommendedRenderScale,
            profile.panelRefreshHz,
        )
        if (!ok) return Result.failure(IllegalStateException("Failed to start zero-copy display bridge"))
        dev.fiveos.app.core.NativeBridge.safeSetDemoMode(true)
        _state.value = EngineSessionState(
            running = true,
            demoMode = true,
            activeContainerId = "__demo__",
            activeContainerName = "120Hz Zero-Copy AHardwareBuffer Test",
            engineKind = EngineKind.USERSPACE_ANDROID,
            statusLine = "Streaming live AHardwareBuffer -> ASurfaceControl (${profile.recommendedRenderScale}% DPU-scaled)",
            logs = listOf(
                "[Engine A] Zero-copy display bridge started (${profile.panelWidth}x${profile.panelHeight}@${profile.panelRefreshHz}Hz)",
                "[Engine A] Mali/DPU scale=${profile.recommendedRenderScale}% · MediaTek cached-RAM mode=${profile.isMediaTek}",
            ),
        )
        return Result.success(Unit)
    }

    fun startContainer(context: Context, container: OsContainer, profile: DeviceProfile): Result<Unit> {
        stopActive()
        val targetKind = when {
            container.engine == EngineKind.AVF_PKVM && !profile.avfVmSupported -> EngineKind.HENGE_JIT
            else -> container.engine
        }
        val engine = engines[targetKind]
            ?: return Result.failure(IllegalStateException("Engine $targetKind not registered"))

        _state.value = EngineSessionState(
            running = true,
            demoMode = false,
            activeContainerId = container.id,
            activeContainerName = container.name,
            engineKind = targetKind,
            statusLine = "Starting ${container.name} on ${targetKind.shortName}...",
            logs = listOf("[Orchestrator] Selected ${targetKind.shortName}: ${targetKind.title}"),
        )

        val result = engine.start(context, container, profile) { line -> appendLog(line) }
        if (result.isSuccess) {
            activeEngine = engine
        } else {
            appendLog("[ERROR] ${result.exceptionOrNull()?.message ?: "Launch failed"}")
            _state.value = _state.value.copy(running = false)
        }
        return result
    }

    fun stopActive() {
        dev.fiveos.app.core.NativeBridge.safeSetDemoMode(false)
        activeEngine?.stop()
        activeEngine = null
        dev.fiveos.app.core.NativeBridge.safeStopDisplayBridge()
        dev.fiveos.app.core.NativeBridge.safeStopAudioBridge()
        dev.fiveos.app.core.NativeBridge.safeStopVsockGpuHost()
        _state.value = _state.value.copy(
            running = false,
            demoMode = false,
            activeContainerId = null,
            statusLine = "Stopped cleanly (host OS untouched)",
        )
    }
}
