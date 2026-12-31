package dev.fiveos.app.core

import android.content.Context
import org.json.JSONArray
import org.json.JSONObject
import java.io.File

enum class GuestOsFamily(val label: String, val defaultEngine: EngineKind, val accentHex: Long) {
    COLOROS("ColorOS / OxygenOS", EngineKind.USERSPACE_ANDROID, 0xFF10B981L),
    PIXEL("Pixel OS / AOSP", EngineKind.USERSPACE_ANDROID, 0xFF38BDF8L),
    HYPEROS("HyperOS (Guest)", EngineKind.USERSPACE_ANDROID, 0xFFF59E0BL),
    ONEUI("Samsung One UI", EngineKind.USERSPACE_ANDROID, 0xFF6366F1L),
    ORIGINOS("vivo OriginOS", EngineKind.USERSPACE_ANDROID, 0xFFEC4899L),
    NOTHING("Nothing OS", EngineKind.USERSPACE_ANDROID, 0xFFE2E8F0L),
    LINEAGE("LineageOS / Infinity-X", EngineKind.USERSPACE_ANDROID, 0xFF14B8A6L),
    LINUX_DESKTOP("Linux Desktop (Ubuntu / Arch)", EngineKind.AVF_PKVM, 0xFFF97316L),
    WINDOWS_ARM64("Windows 11 ARM64", EngineKind.AVF_PKVM, 0xFF0EA5E9L),
}

enum class EngineKind(val shortName: String, val title: String) {
    USERSPACE_ANDROID("Engine A", "Paravirtualized Android Runtime (2ns + 120Hz Zero-Copy)"),
    AVF_PKVM("Engine B", "Unprivileged AVF / pKVM + AF_VSOCK GPU"),
    HENGE_JIT("Engine C1", "QEMU + Henge 1:1 ARM64 JIT (No-KVM Fallback)"),
    DSU_BAREMETAL("Engine C2", "Shizuku Bare-Metal DSU Loader"),
}

data class OsContainer(
    val id: String,
    val name: String,
    val family: GuestOsFamily,
    val engine: EngineKind,
    val imageImported: Boolean,
    val bionicPatched: Boolean,
    val renderScalePercent: Int,
    val targetHz: Int,
    val reduceHeavyBlur: Boolean,
    val gpuTier: Int,
    val diskSizeMb: Long,
    val summary: String,
) {
    fun rootfsDir(context: Context): File =
        File(File(context.filesDir, "containers/$id"), "rootfs")

    fun runDir(context: Context): File =
        File(File(context.filesDir, "containers/$id"), "run")

    fun rawDiskFile(context: Context): File =
        File(File(context.filesDir, "containers/$id"), "disk.img")

    fun toJson(): JSONObject = JSONObject().apply {
        put("id", id)
        put("name", name)
        put("family", family.name)
        put("engine", engine.name)
        put("imageImported", imageImported)
        put("bionicPatched", bionicPatched)
        put("renderScalePercent", renderScalePercent)
        put("targetHz", targetHz)
        put("reduceHeavyBlur", reduceHeavyBlur)
        put("gpuTier", gpuTier)
        put("diskSizeMb", diskSizeMb)
        put("summary", summary)
    }

    companion object {
        fun fromJson(j: JSONObject): OsContainer = OsContainer(
            id = j.getString("id"),
            name = j.getString("name"),
            family = runCatching { GuestOsFamily.valueOf(j.getString("family")) }.getOrDefault(GuestOsFamily.PIXEL),
            engine = runCatching { EngineKind.valueOf(j.getString("engine")) }.getOrDefault(EngineKind.USERSPACE_ANDROID),
            imageImported = j.optBoolean("imageImported", false),
            bionicPatched = j.optBoolean("bionicPatched", false),
            renderScalePercent = j.optInt("renderScalePercent", 75),
            targetHz = j.optInt("targetHz", 120),
            reduceHeavyBlur = j.optBoolean("reduceHeavyBlur", true),
            gpuTier = j.optInt("gpuTier", 1),
            diskSizeMb = j.optLong("diskSizeMb", 0L),
            summary = j.optString("summary", "Ready to import OS image"),
        )
    }
}

class ContainerStore(private val context: Context) {
    private val indexFile = File(context.filesDir, "containers_index.json")

    fun loadAll(profile: DeviceProfile): List<OsContainer> {
        if (!indexFile.exists()) {
            val defaults = defaultCatalog(profile)
            saveAll(defaults)
            return defaults
        }
        return runCatching {
            val arr = JSONArray(indexFile.readText())
            (0 until arr.length()).map { OsContainer.fromJson(arr.getJSONObject(it)) }
        }.getOrElse { defaultCatalog(profile) }
    }

    fun saveAll(items: List<OsContainer>) {
        val arr = JSONArray()
        items.forEach { arr.put(it.toJson()) }
        indexFile.writeText(arr.toString(2))
    }

    fun upsert(item: OsContainer, profile: DeviceProfile): List<OsContainer> {
        val cur = loadAll(profile).toMutableList()
        val idx = cur.indexOfFirst { it.id == item.id }
        if (idx >= 0) cur[idx] = item else cur.add(0, item)
        saveAll(cur)
        return cur
    }

    private fun defaultCatalog(profile: DeviceProfile): List<OsContainer> {
        val scale = profile.recommendedRenderScale
        val blurCut = profile.isMaliJobManager
        val linuxEngine = if (profile.avfVmSupported) EngineKind.AVF_PKVM else EngineKind.HENGE_JIT
        return listOf(
            OsContainer(
                id = "coloros17",
                name = "ColorOS 17 (Global GSI)",
                family = GuestOsFamily.COLOROS,
                engine = EngineKind.USERSPACE_ANDROID,
                imageImported = false,
                bionicPatched = false,
                renderScalePercent = scale,
                targetHz = profile.panelRefreshHz,
                reduceHeavyBlur = blurCut,
                gpuTier = profile.recommendedGpuTier,
                diskSizeMb = 0,
                summary = "Import MysticGSI / Treble ext4 system.img (.img / .img.gz)",
            ),
            OsContainer(
                id = "pixel17",
                name = "Pixel OS (Android 16/17 GSI)",
                family = GuestOsFamily.PIXEL,
                engine = EngineKind.USERSPACE_ANDROID,
                imageImported = false,
                bionicPatched = false,
                renderScalePercent = scale,
                targetHz = profile.panelRefreshHz,
                reduceHeavyBlur = blurCut,
                gpuTier = profile.recommendedGpuTier,
                diskSizeMb = 0,
                summary = "Import Pixel GSI / AOSP ext4 system.img",
            ),
            OsContainer(
                id = "oneui9",
                name = "Samsung One UI / Nothing / OriginOS",
                family = GuestOsFamily.ONEUI,
                engine = EngineKind.USERSPACE_ANDROID,
                imageImported = false,
                bionicPatched = false,
                renderScalePercent = scale,
                targetHz = profile.panelRefreshHz,
                reduceHeavyBlur = blurCut,
                gpuTier = profile.recommendedGpuTier,
                diskSizeMb = 0,
                summary = "Universal Engine A container for any Treble OEM GSI",
            ),
            OsContainer(
                id = "ubuntu_arm64",
                name = "Ubuntu / Arch Linux ARM64",
                family = GuestOsFamily.LINUX_DESKTOP,
                engine = linuxEngine,
                imageImported = false,
                bionicPatched = false,
                renderScalePercent = scale,
                targetHz = 60,
                reduceHeavyBlur = true,
                gpuTier = 3,
                diskSizeMb = 0,
                summary = if (profile.avfVmSupported) {
                    "Engine B (AVF pKVM + AF_VSOCK GPU): import ARM64 disk/ISO"
                } else {
                    "Engine C1 (Henge 1:1 ARM64 JIT fallback): import ARM64 disk/ISO"
                },
            ),
            OsContainer(
                id = "win11_arm64",
                name = "Windows 11 ARM64",
                family = GuestOsFamily.WINDOWS_ARM64,
                engine = linuxEngine,
                imageImported = false,
                bionicPatched = false,
                renderScalePercent = 75,
                targetHz = 60,
                reduceHeavyBlur = true,
                gpuTier = 3,
                diskSizeMb = 0,
                summary = "UEFI ARM64 guest via ${linuxEngine.shortName}",
            ),
        )
    }
}
