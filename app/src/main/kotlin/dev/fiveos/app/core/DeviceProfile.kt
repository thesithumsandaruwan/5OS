package dev.fiveos.app.core

import android.app.ActivityManager
import android.content.Context
import android.content.pm.PackageManager
import android.os.Build
import android.view.WindowManager
import org.json.JSONObject

data class DeviceProfile(
    val manufacturer: String,
    val brand: String,
    val model: String,
    val deviceCodename: String,
    val androidVersion: String,
    val sdkInt: Int,
    val hyperOsVersion: String,
    val totalRamGb: Float,
    val panelWidth: Int,
    val panelHeight: Int,
    val panelRefreshHz: Int,
    val kernelRelease: String,
    val pageSize: Int,
    val cpuCount: Int,
    val hasLse: Boolean,
    val hasPac: Boolean,
    val affinityUnlocked: Boolean,
    val hasMemfd: Boolean,
    val hasAHardwareBuffer: Boolean,
    val hasVsock: Boolean,
    val gpuVendor: String,
    val gpuRenderer: String,
    val isMali: Boolean,
    val isMaliJobManager: Boolean,
    val isMediaTek: Boolean,
    val sphalDirectReady: Boolean,
    val devMaliAccessible: Boolean,
    val devKgslAccessible: Boolean,
    val recommendedGpuTier: Int,
    val recommendedRenderScale: Int,
    val socModel: String,
    val boardPlatform: String,
    val avfVmSupported: Boolean,
    val avfProtectedVmSupported: Boolean,
    val avfPermissionGranted: Boolean,
    val avfCustomVmPermissionGranted: Boolean,
    val tuningTag: String,
) {
    val engineAReady: Boolean
        get() = hasMemfd && hasAHardwareBuffer && cpuCount >= 4

    val engineBReady: Boolean
        get() = avfVmSupported && avfPermissionGranted && avfCustomVmPermissionGranted

    val avfNeedsGrantOnly: Boolean
        get() = avfVmSupported && (!avfPermissionGranted || !avfCustomVmPermissionGranted)

    val isRedmiNote15Pro4G: Boolean
        get() = deviceCodename.equals("charoite", ignoreCase = true) ||
            model.contains("25100RA69", ignoreCase = true) ||
            (isMediaTek && gpuRenderer.contains("G57", ignoreCase = true))

    companion object {
        fun probe(context: Context): DeviceProfile {
            val rawJson = NativeBridge.safeProbeHardware()
            val j = runCatching { JSONObject(rawJson) }.getOrDefault(JSONObject())

            val totalRamGb = runCatching {
                val am = context.getSystemService(Context.ACTIVITY_SERVICE) as? ActivityManager
                val mi = ActivityManager.MemoryInfo()
                am?.getMemoryInfo(mi)
                mi.totalMem / (1024f * 1024f * 1024f)
            }.getOrDefault(8.0f)

            val (panelW, panelH) = runCatching {
                val wm = context.getSystemService(Context.WINDOW_SERVICE) as? WindowManager
                val b = wm?.currentWindowMetrics?.bounds
                if (b != null && b.width() > 0 && b.height() > 0) b.width() to b.height() else 1080 to 2392
            }.getOrDefault(1080 to 2392)

            val hz = runCatching {
                @Suppress("DEPRECATION")
                context.display?.refreshRate?.toInt() ?: 60
            }.getOrDefault(60).coerceIn(60, 144)

            val avfManage = runCatching {
                context.checkSelfPermission("android.permission.MANAGE_VIRTUAL_MACHINE") ==
                    PackageManager.PERMISSION_GRANTED
            }.getOrDefault(false)
            val avfCustom = runCatching {
                context.checkSelfPermission("android.permission.USE_CUSTOM_VIRTUAL_MACHINE") ==
                    PackageManager.PERMISSION_GRANTED
            }.getOrDefault(false)

            val isMediaTek = j.optBoolean("isMediaTek", false)
            val isMaliJm = j.optBoolean("isMaliJobManager", false)
            val gpuRenderer = j.optString("gpuRenderer", "Unknown GPU")

            val tuningTag = when {
                isMediaTek && isMaliJm ->
                    "MediaTek Helio / Mali-JM Tuned: Tier 1 sp-hal + 75% DPU Scaling + Cached Arena + 8-Core Unlock"
                gpuRenderer.contains("Adreno", ignoreCase = true) ->
                    "Snapdragon Adreno Tuned: Tier 1 sp-hal + Turnip Fallback + 120Hz Zero-Copy"
                gpuRenderer.contains("Mali", ignoreCase = true) || gpuRenderer.contains("Immortalis", ignoreCase = true) ->
                    "ARM Mali/Immortalis CSF Tuned: Tier 1 sp-hal + PanVK Fallback + 120Hz Zero-Copy"
                gpuRenderer.contains("Xclipse", ignoreCase = true) ->
                    "Exynos Xclipse RDNA Tuned: Tier 1 sp-hal + SHM Venus Fallback"
                else ->
                    "Universal ARM64 Tuned: Zero-Copy AHardwareBuffer + ASurfaceControl"
            }

            val fallbackSoc = runCatching { Build.SOC_MODEL }.getOrDefault("")
            return DeviceProfile(
                manufacturer = Build.MANUFACTURER ?: "Android",
                brand = Build.BRAND ?: "",
                model = Build.MODEL ?: "ARM64",
                deviceCodename = Build.DEVICE ?: "",
                androidVersion = Build.VERSION.RELEASE ?: "",
                sdkInt = Build.VERSION.SDK_INT,
                hyperOsVersion = j.optString("hyperOsVersion", ""),
                totalRamGb = totalRamGb,
                panelWidth = panelW,
                panelHeight = panelH,
                panelRefreshHz = hz,
                kernelRelease = j.optString("kernelRelease", "unknown"),
                pageSize = j.optInt("pageSize", 4096),
                cpuCount = j.optInt("cpuCount", Runtime.getRuntime().availableProcessors()),
                hasLse = j.optBoolean("hasLse", true),
                hasPac = j.optBoolean("hasPac", false),
                affinityUnlocked = j.optBoolean("affinityUnlocked", true),
                hasMemfd = j.optBoolean("hasMemfd", true),
                hasAHardwareBuffer = j.optBoolean("hasAHardwareBuffer", true),
                hasVsock = j.optBoolean("hasVsock", false),
                gpuVendor = j.optString("gpuVendor", ""),
                gpuRenderer = gpuRenderer,
                isMali = j.optBoolean("isMali", false),
                isMaliJobManager = isMaliJm,
                isMediaTek = isMediaTek,
                sphalDirectReady = j.optBoolean("sphalDirectReady", false),
                devMaliAccessible = j.optBoolean("devMaliAccessible", false),
                devKgslAccessible = j.optBoolean("devKgslAccessible", false),
                recommendedGpuTier = j.optInt("recommendedGpuTier", 1),
                recommendedRenderScale = j.optInt("recommendedRenderScale", 75),
                socModel = j.optString("socModel", fallbackSoc),
                boardPlatform = j.optString("boardPlatform", Build.HARDWARE ?: ""),
                avfVmSupported = j.optBoolean("avfVmSupported", false),
                avfProtectedVmSupported = j.optBoolean("avfProtectedVmSupported", false),
                avfPermissionGranted = avfManage,
                avfCustomVmPermissionGranted = avfCustom,
                tuningTag = tuningTag,
            )
        }
    }
}
