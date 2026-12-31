package dev.fiveos.app.core

import android.content.Context
import android.view.Surface
import java.io.File

data class DisplayFrameStats(
    val framesPresented: Int,
    val fps: Float,
    val avgPresentUs: Int,
    val activeLayers: Int,
    val renderWidth: Int,
    val renderHeight: Int,
    val panelHz: Int,
)

data class RuntimeSelfTestResult(
    val ok: Boolean,
    val rawOutput: String,
    val pageSize: Int = 4096,
    val seccompOk: Boolean = false,
    val binderRttNs: Long = 0L,
    val propLookupNs: Long = 0L,
    val fastUidNs: Long = 0L,
    val rtEntryHex: String = "",
)

object NativeBridge {
    @Volatile
    var isNativeLoaded: Boolean = false
        private set

    @Volatile
    var nativeLoadError: String? = null
        private set

    init {
        try {
            System.loadLibrary("fiveos_bridge")
            isNativeLoaded = true
        } catch (t: Throwable) {
            isNativeLoaded = false
            nativeLoadError = "${t.javaClass.simpleName}: ${t.message}"
        }
    }

    fun safeProbeHardware(): String {
        if (!isNativeLoaded) return "{}"
        return runCatching { nativeProbeHardware() }.getOrDefault("{}")
    }

    fun safeStartDisplayBridge(socketPath: String, scalePercent: Int, refreshHz: Int): Boolean {
        if (!isNativeLoaded) return false
        return runCatching { nativeStartDisplayBridge(socketPath, scalePercent, refreshHz) }.getOrDefault(false)
    }

    fun safeAttachSurface(surface: Surface?, panelW: Int, panelH: Int) {
        if (!isNativeLoaded) return
        runCatching { nativeAttachSurface(surface, panelW, panelH) }
    }

    fun safeDetachSurface() {
        if (!isNativeLoaded) return
        runCatching { nativeDetachSurface() }
    }

    fun safeOnVsync(vsyncNs: Long, hz: Int) {
        if (!isNativeLoaded) return
        runCatching { nativeOnVsync(vsyncNs, hz) }
    }

    fun safeSendTouch(action: Int, pointerId: Int, nx: Float, ny: Float, timeNs: Long) {
        if (!isNativeLoaded) return
        runCatching { nativeSendTouch(action, pointerId, nx, ny, timeNs) }
    }

    fun safeSetDemoMode(enable: Boolean) {
        if (!isNativeLoaded) return
        runCatching { nativeSetDemoMode(enable) }
    }

    fun safeStopDisplayBridge() {
        if (!isNativeLoaded) return
        runCatching { nativeStopDisplayBridge() }
    }

    fun safeStartAudioBridge(socketPath: String): Boolean {
        if (!isNativeLoaded) return false
        return runCatching { nativeStartAudioBridge(socketPath) }.getOrDefault(false)
    }

    fun safeStopAudioBridge() {
        if (!isNativeLoaded) return
        runCatching { nativeStopAudioBridge() }
    }

    fun safeUnpackSystemImage(imagePath: String, dstRootfsDir: String): String {
        if (!isNativeLoaded) return "ERR:Native bridge library failed to load: ${nativeLoadError ?: "unknown"}"
        return runCatching { nativeUnpackSystemImage(imagePath, dstRootfsDir) }
            .getOrElse { "ERR:${it.javaClass.simpleName}: ${it.message}" }
    }

    fun safeStartVsockGpuHost(port: Int): Boolean {
        if (!isNativeLoaded) return false
        return runCatching { nativeStartVsockGpuHost(port) }.getOrDefault(false)
    }

    fun safeStopVsockGpuHost() {
        if (!isNativeLoaded) return
        runCatching { nativeStopVsockGpuHost() }
    }

    external fun nativeProbeHardware(): String
    external fun nativeStartDisplayBridge(socketPath: String, scalePercent: Int, refreshHz: Int): Boolean
    external fun nativeAttachSurface(surface: Surface?, panelW: Int, panelH: Int)
    external fun nativeDetachSurface()
    external fun nativeOnVsync(vsyncNs: Long, hz: Int)
    external fun nativeSendTouch(action: Int, pointerId: Int, nx: Float, ny: Float, timeNs: Long)
    external fun nativeSetDemoMode(enable: Boolean)
    external fun nativeGetDisplayStats(): IntArray
    external fun nativeStopDisplayBridge()
    external fun nativeStartAudioBridge(socketPath: String): Boolean
    external fun nativeStopAudioBridge()
    external fun nativeUnpackSystemImage(imagePath: String, dstRootfsDir: String): String
    external fun nativeStartVsockGpuHost(port: Int): Boolean
    external fun nativeStopVsockGpuHost()

    fun getDisplayStats(): DisplayFrameStats {
        if (!isNativeLoaded) return DisplayFrameStats(0, 0f, 0, 0, 0, 0, 60)
        val raw = runCatching { nativeGetDisplayStats() }.getOrNull()
        if (raw == null || raw.size < 7) {
            return DisplayFrameStats(0, 0f, 0, 0, 0, 0, 60)
        }
        return DisplayFrameStats(
            framesPresented = raw[0],
            fps = raw[1] / 10f,
            avgPresentUs = raw[2],
            activeLayers = raw[3],
            renderWidth = raw[4],
            renderHeight = raw[5],
            panelHz = raw[6],
        )
    }

    fun runtimeBinaryPath(context: Context): File =
        File(context.applicationInfo.nativeLibraryDir, "libfiveos_rt.so")

    fun haldBinaryPath(context: Context): File =
        File(context.applicationInfo.nativeLibraryDir, "libfiveos_hald.so")

    /**
     * Executes `libfiveos_rt.so --selftest <arena>` directly from nativeLibraryDir (apk_data_file),
     * proving rootless W^X execution, seccomp-bpf SECCOMP_RET_TRAP, cached Binder Arena RTT,
     * isolated property lookups, and 2ns dispatch live on the host phone!
     */
    fun runRuntimeSelfTest(context: Context): RuntimeSelfTestResult {
        val rtBin = runtimeBinaryPath(context)
        if (!rtBin.exists() || !rtBin.canExecute()) {
            return RuntimeSelfTestResult(
                ok = false,
                rawOutput = "libfiveos_rt.so missing or non-executable at ${rtBin.absolutePath}",
            )
        }
        val testArena = File(context.cacheDir, "selftest_arena.shm")
        testArena.delete()
        return try {
            val pb = ProcessBuilder(rtBin.absolutePath, "--selftest", testArena.absolutePath)
                .redirectErrorStream(true)
            val proc = pb.start()
            val output = proc.inputStream.bufferedReader().readText().trim()
            val code = proc.waitFor()
            testArena.delete()

            val kv = output.split(" ").mapNotNull { tok ->
                val eq = tok.indexOf('=')
                if (eq > 0) tok.substring(0, eq) to tok.substring(eq + 1) else null
            }.toMap()

            RuntimeSelfTestResult(
                ok = code == 0 && output.startsWith("SELFTEST_OK"),
                rawOutput = output,
                pageSize = kv["page_size"]?.toIntOrNull() ?: 4096,
                seccompOk = kv["seccomp"] == "0",
                binderRttNs = kv["binder_rtt_ns"]?.toLongOrNull() ?: 0L,
                propLookupNs = kv["prop_ns"]?.toLongOrNull() ?: 0L,
                fastUidNs = kv["fast_uid_ns"]?.toLongOrNull() ?: 0L,
                rtEntryHex = kv["rt_entry"] ?: "",
            )
        } catch (t: Throwable) {
            RuntimeSelfTestResult(ok = false, rawOutput = "Exception: ${t.javaClass.simpleName}: ${t.message}")
        }
    }

    /**
     * Runs our offline ARM64 Bionic syscall patcher on guest `libc.so` or `linker64`
     * to replace intercepted `svc #0` wrappers with 2ns direct `.stubs` branches.
     */
    fun patchBionicElf(context: Context, elfFile: File): Pair<Boolean, String> {
        val rtBin = runtimeBinaryPath(context)
        if (!elfFile.exists()) return false to "Missing ${elfFile.name}"
        val backup = File(elfFile.parentFile, "${elfFile.name}.orig")
        if (!backup.exists()) elfFile.copyTo(backup, overwrite = true)
        val tmpOut = File(elfFile.parentFile, "${elfFile.name}.patched")
        val stubsOut = File(elfFile.parentFile, "${elfFile.name}.stubs")
        return try {
            val proc = ProcessBuilder(
                rtBin.absolutePath,
                "--patch-bionic",
                backup.absolutePath,
                tmpOut.absolutePath,
                stubsOut.absolutePath,
            ).redirectErrorStream(true).start()
            val out = proc.inputStream.bufferedReader().readText().trim()
            val code = proc.waitFor()
            if (code == 0 && tmpOut.exists()) {
                tmpOut.copyTo(elfFile, overwrite = true)
                tmpOut.delete()
                true to out
            } else {
                tmpOut.delete()
                false to out
            }
        } catch (t: Throwable) {
            false to "Patch error: ${t.message}"
        }
    }
}
