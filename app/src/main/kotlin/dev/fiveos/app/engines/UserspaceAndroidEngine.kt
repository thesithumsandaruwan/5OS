package dev.fiveos.app.engines

import android.content.Context
import dev.fiveos.app.core.DeviceProfile
import dev.fiveos.app.core.EngineKind
import dev.fiveos.app.core.NativeBridge
import dev.fiveos.app.core.OsContainer
import java.io.File
import kotlin.concurrent.thread

/**
 * Engine A — Paravirtualized Userspace Android-in-Android Runtime.
 * Works on ANY unrooted ARM64 Android 12-17 device with a locked bootloader
 * (including Xiaomi Redmi Note 15 Pro 4G / MediaTek Helio G200 / Mali-G57 MC2).
 */
class UserspaceAndroidEngine : OsEngine {
    override val kind: EngineKind = EngineKind.USERSPACE_ANDROID

    @Volatile
    private var guestProcess: Process? = null

    override fun start(
        context: Context,
        container: OsContainer,
        profile: DeviceProfile,
        onLog: (String) -> Unit,
    ): Result<Unit> {
        val rtBin = NativeBridge.runtimeBinaryPath(context)
        val haldBin = NativeBridge.haldBinaryPath(context)
        if (!rtBin.exists() || !haldBin.exists()) {
            return Result.failure(IllegalStateException("Native runtime binaries missing from nativeLibraryDir"))
        }

        val rootfs = container.rootfsDir(context)
        val runDir = container.runDir(context)
        rootfs.mkdirs()
        runDir.mkdirs()

        val displaySock = File(runDir, "display.sock")
        val audioSock = File(runDir, "audio.sock")

        // 1. Start host Zero-Copy AHardwareBuffer + ASurfaceControl 120Hz bridge
        if (!NativeBridge.nativeStartDisplayBridge(
                displaySock.absolutePath,
                container.renderScalePercent,
                container.targetHz,
            )
        ) {
            return Result.failure(IllegalStateException("Could not bind zero-copy display bridge"))
        }
        onLog("[Engine A] Display bridge active (${container.renderScalePercent}% DPU-scaled @ ${container.targetHz}Hz)")

        // 2. Start host Low-Latency AAudio bridge
        val audioOk = NativeBridge.nativeStartAudioBridge(audioSock.absolutePath)
        onLog("[Engine A] AAudio bridge: ${if (audioOk) "48kHz low-latency ready" else "unavailable"}")

        // 3. Stage libfiveos_hald.so inside guest /sbin/fiveos_hald so libfiveos_rt.so loads it in virtual rootfs
        val guestSbin = File(rootfs, "sbin")
        guestSbin.mkdirs()
        val guestHald = File(guestSbin, "fiveos_hald")
        haldBin.copyTo(guestHald, overwrite = true)
        guestHald.setExecutable(true, false)

        // Ensure essential mount-point stubs exist in rootfs
        listOf("data", "dev", "proc", "sys", "mnt", "storage", "apex").forEach {
            File(rootfs, it).mkdirs()
        }

        // 4. Launch freestanding ARM64 userspace kernel `libfiveos_rt.so`
        // It unlocks all 8 CPU cores on HyperOS, creates the cached-RAM Binder Arena,
        // installs the 112-insn O(log N) seccomp-bpf filter, and enters guest /sbin/fiveos_hald!
        val cmd = listOf(
            rtBin.absolutePath,
            rootfs.absolutePath,
            "/sbin/fiveos_hald",
            "fiveos_hald",
            displaySock.absolutePath,
        )
        onLog("[Engine A] Spawning libfiveos_rt.so -> /sbin/fiveos_hald (GPU Tier ${container.gpuTier}, 0 root)")

        return runCatching {
            val pb = ProcessBuilder(cmd)
                .directory(rootfs)
                .redirectErrorStream(true)
            pb.environment()["FIVEOS_GPU_TIER"] = container.gpuTier.toString()
            pb.environment()["FIVEOS_RENDER_SCALE"] = container.renderScalePercent.toString()
            pb.environment()["FIVEOS_REDUCE_BLUR"] = if (container.reduceHeavyBlur) "1" else "0"
            pb.environment()["FIVEOS_MEDIATEK"] = if (profile.isMediaTek) "1" else "0"

            val proc = pb.start()
            guestProcess = proc

            thread(name = "FiveOS-EngineA-Log", isDaemon = true) {
                runCatching {
                    proc.inputStream.bufferedReader().forEachLine { line ->
                        onLog(line)
                    }
                }
                val code = runCatching { proc.waitFor() }.getOrDefault(-1)
                onLog("[Engine A] Guest init exited (code=$code)")
            }
            Unit
        }
    }

    override fun stop() {
        guestProcess?.destroyForcibly()
        guestProcess = null
    }
}
