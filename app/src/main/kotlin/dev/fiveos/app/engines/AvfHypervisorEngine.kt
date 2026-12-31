package dev.fiveos.app.engines

import android.content.Context
import dev.fiveos.app.core.DeviceProfile
import dev.fiveos.app.core.EngineKind
import dev.fiveos.app.core.NativeBridge
import dev.fiveos.app.core.OsContainer
import java.io.File

/**
 * Engine B — Unprivileged Android Virtualization Framework (AVF / pKVM / Gunyah)
 *
 * Uses reflection against Android 14-17's `VirtualMachineManager` and
 * `VirtualMachineCustomImageConfig` (zero root, one-time ADB/Shizuku `pm grant`),
 * paired with our native `AF_VSOCK` GPU/Display bridge (port 5580) to bypass missing
 * OEM `crosvm` gfxstream overlays on non-Pixel devices!
 */
class AvfHypervisorEngine : OsEngine {
    override val kind: EngineKind = EngineKind.AVF_PKVM

    @Volatile
    private var activeVm: Any? = null

    override fun start(
        context: Context,
        container: OsContainer,
        profile: DeviceProfile,
        onLog: (String) -> Unit,
    ): Result<Unit> {
        if (!profile.avfVmSupported) {
            return Result.failure(
                IllegalStateException(
                    "Device firmware does not advertise ro.boot.hypervisor.vm.supported=1. " +
                        "Use Engine A (for Android OSes) or Engine C1 (Henge JIT for Linux/Windows).",
                ),
            )
        }
        if (!profile.avfPermissionGranted || !profile.avfCustomVmPermissionGranted) {
            return Result.failure(
                IllegalStateException(
                    "Missing AVF permissions. Run the one-time non-root Wireless ADB / Shizuku grant in Setup tab.",
                ),
            )
        }

        val disk = container.rawDiskFile(context)
        val kernel = File(File(context.filesDir, "containers/${container.id}"), "kernel")
        if (!disk.exists()) {
            return Result.failure(
                IllegalStateException("Import a raw ARM64 disk image or ISO for ${container.name} first."),
            )
        }

        // Start our AF_VSOCK GPU/Display host listener BEFORE launching crosvm!
        val vsockOk = NativeBridge.nativeStartVsockGpuHost(5580)
        onLog("[Engine B] AF_VSOCK GPU bridge (port 5580): ${if (vsockOk) "ACTIVE" else "fallback to serial/display"}")

        return runCatching {
            val avfPkg = "android.system.virtualmachine."
            val mgrCls = Class.forName("${avfPkg}VirtualMachineManager")
            val mgr = context.getSystemService(mgrCls)
                ?: error("VirtualMachineManager service returned null")

            val imgCls = Class.forName("${avfPkg}VirtualMachineCustomImageConfig")
            val imgBuilderCls = Class.forName("${avfPkg}VirtualMachineCustomImageConfig\$Builder")
            val diskCls = Class.forName("${avfPkg}VirtualMachineCustomImageConfig\$Disk")
            val cfgCls = Class.forName("${avfPkg}VirtualMachineConfig")
            val cfgBuilderCls = Class.forName("${avfPkg}VirtualMachineConfig\$Builder")

            val imgBuilder = imgBuilderCls.getDeclaredConstructor().newInstance()
            invokeOptional(imgBuilder, "setName", arrayOf(String::class.java), arrayOf(container.id))
            invokeOptional(imgBuilder, "setOsName", arrayOf(String::class.java), arrayOf(container.family.name))
            if (kernel.exists()) {
                invokeOptional(imgBuilder, "setKernelPath", arrayOf(String::class.java), arrayOf(kernel.absolutePath))
            } else {
                // Boot via EDK2 UEFI bootloader if supplied (Windows 11 ARM64 / Ubuntu ISO)
                val uefi = File(File(context.filesDir, "containers/${container.id}"), "u-boot-or-uefi.bin")
                if (uefi.exists()) {
                    invokeOptional(imgBuilder, "setBootloaderPath", arrayOf(String::class.java), arrayOf(uefi.absolutePath))
                } else {
                    error("Place ARM64 guest `kernel` or `u-boot-or-uefi.bin` inside ${kernel.parentFile?.absolutePath}")
                }
            }

            val rwDisk = diskCls.getMethod("RWDisk", String::class.java).invoke(null, disk.absolutePath)
            imgBuilderCls.getMethod("addDisk", diskCls).invoke(imgBuilder, rwDisk)
            invokeOptional(imgBuilder, "useNetwork", arrayOf(Boolean::class.javaPrimitiveType!!), arrayOf(true))
            invokeOptional(imgBuilder, "useTouch", arrayOf(Boolean::class.javaPrimitiveType!!), arrayOf(true))
            invokeOptional(imgBuilder, "useKeyboard", arrayOf(Boolean::class.javaPrimitiveType!!), arrayOf(true))
            invokeOptional(imgBuilder, "useMouse", arrayOf(Boolean::class.javaPrimitiveType!!), arrayOf(true))

            val customImg = imgBuilderCls.getMethod("build").invoke(imgBuilder)

            // Allocate safe RAM budget (e.g. 3 GiB on 8 GB phones, 4 GiB on 12 GB+ phones)
            val memBytes = if (profile.totalRamGb >= 11f) 4L shl 30 else 3L shl 30
            val cfgBuilder = cfgBuilderCls.getDeclaredConstructor(Context::class.java).newInstance(context)
            cfgBuilderCls.getMethod("setProtectedVm", Boolean::class.javaPrimitiveType).invoke(cfgBuilder, false)
            cfgBuilderCls.getMethod("setMemoryBytes", Long::class.javaPrimitiveType).invoke(cfgBuilder, memBytes)
            invokeOptional(cfgBuilder, "setCustomImageConfig", arrayOf(imgCls), arrayOf(customImg))
            invokeOptional(cfgBuilder, "setDebugLevel", arrayOf(Int::class.javaPrimitiveType!!), arrayOf(1))
            invokeOptional(cfgBuilder, "setVmOutputCaptured", arrayOf(Boolean::class.javaPrimitiveType!!), arrayOf(true))

            val vmConfig = cfgBuilderCls.getMethod("build").invoke(cfgBuilder)
            val vm = mgrCls.getMethod("getOrCreate", String::class.java, cfgCls)
                .invoke(mgr, "fiveos_${container.id}", vmConfig)
                ?: error("VirtualMachineManager.getOrCreate returned null")

            activeVm = vm
            vm.javaClass.getMethod("run").invoke(vm)
            onLog("[Engine B] AVF pKVM guest `fiveos_${container.id}` running (${memBytes shr 30} GiB RAM, EL2 hardware virt)")
            Unit
        }
    }

    override fun stop() {
        val vm = activeVm
        activeVm = null
        if (vm != null) {
            runCatching { vm.javaClass.getMethod("stop").invoke(vm) }
        }
    }

    private fun invokeOptional(target: Any, name: String, types: Array<Class<*>>, args: Array<Any?>) {
        runCatching {
            target.javaClass.getMethod(name, *types).invoke(target, *args)
        }
    }
}
