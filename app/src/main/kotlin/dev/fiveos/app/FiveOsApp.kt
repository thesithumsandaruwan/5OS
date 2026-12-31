package dev.fiveos.app

import android.app.Application
import android.content.Context
import android.os.Build
import java.io.File
import java.io.PrintWriter
import java.io.StringWriter
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

class FiveOsApp : Application() {
    override fun onCreate() {
        super.onCreate()
        installCrashRecorder()
    }

    private fun installCrashRecorder() {
        val previous = Thread.getDefaultUncaughtExceptionHandler()
        Thread.setDefaultUncaughtExceptionHandler { thread, throwable ->
            runCatching {
                val sw = StringWriter()
                throwable.printStackTrace(PrintWriter(sw))
                val ts = SimpleDateFormat("yyyy-MM-dd HH:mm:ss", Locale.US).format(Date())
                val report = buildString {
                    appendLine("5OS Uncaught Crash Report ($ts)")
                    appendLine("Device: ${Build.MANUFACTURER} ${Build.MODEL} (${Build.DEVICE})")
                    appendLine("Android: ${Build.VERSION.RELEASE} (SDK ${Build.VERSION.SDK_INT})")
                    appendLine("Thread: ${thread.name}")
                    appendLine("---")
                    append(sw.toString())
                }
                crashFile(this).writeText(report)
            }
            previous?.uncaughtException(thread, throwable)
        }
    }

    companion object {
        private fun crashFile(context: Context): File = File(context.filesDir, "last_crash.txt")

        fun readLastCrash(context: Context): String? = runCatching {
            val f = crashFile(context)
            if (f.exists() && f.length() > 0) f.readText().take(4000) else null
        }.getOrNull()

        fun clearLastCrash(context: Context) {
            runCatching { crashFile(context).delete() }
        }
    }
}
