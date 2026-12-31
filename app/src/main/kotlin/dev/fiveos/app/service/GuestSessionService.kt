package dev.fiveos.app.service

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.os.Build
import android.os.IBinder
import dev.fiveos.app.engines.EngineOrchestrator
import dev.fiveos.app.ui.GuestDisplayActivity

class GuestSessionService : Service() {
    override fun onBind(intent: Intent?): IBinder? = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        if (intent?.action == ACTION_STOP) {
            EngineOrchestrator.stopActive()
            runCatching { stopForeground(STOP_FOREGROUND_REMOVE) }
            stopSelf()
            return START_NOT_STICKY
        }

        val title = intent?.getStringExtra(EXTRA_TITLE) ?: "5OS Session"
        ensureChannel()
        val notif = buildNotification(title)
        val started = runCatching {
            if (Build.VERSION.SDK_INT >= 34) {
                startForeground(NOTIFICATION_ID, notif, ServiceInfo.FOREGROUND_SERVICE_TYPE_SPECIAL_USE)
            } else {
                startForeground(NOTIFICATION_ID, notif)
            }
        }
        if (started.isFailure) {
            stopSelf()
            return START_NOT_STICKY
        }
        return START_STICKY
    }

    override fun onDestroy() {
        EngineOrchestrator.stopActive()
        super.onDestroy()
    }

    private fun ensureChannel() {
        val nm = getSystemService(NotificationManager::class.java) ?: return
        val ch = NotificationChannel(
            CHANNEL_ID,
            "Guest OS Sessions",
            NotificationManager.IMPORTANCE_LOW,
        ).apply {
            description = "Keeps the isolated rootless OS container running smoothly in background"
        }
        nm.createNotificationChannel(ch)
    }

    private fun buildNotification(title: String): Notification {
        val openIntent = PendingIntent.getActivity(
            this,
            1,
            Intent(this, GuestDisplayActivity::class.java),
            PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT,
        )
        val stopIntent = PendingIntent.getService(
            this,
            2,
            Intent(this, GuestSessionService::class.java).setAction(ACTION_STOP),
            PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT,
        )
        return Notification.Builder(this, CHANNEL_ID)
            .setContentTitle(title)
            .setContentText("Tap to switch instantly back to guest OS (0% GPU burn while hidden)")
            .setSmallIcon(android.R.drawable.sym_def_app_icon)
            .setContentIntent(openIntent)
            .addAction(Notification.Action.Builder(null, "Stop OS", stopIntent).build())
            .setOngoing(true)
            .build()
    }

    companion object {
        private const val CHANNEL_ID = "fiveos_guest_session"
        private const val NOTIFICATION_ID = 1001
        const val ACTION_STOP = "dev.fiveos.app.ACTION_STOP"
        const val EXTRA_TITLE = "extra_title"

        fun start(context: Context, title: String) {
            runCatching {
                val intent = Intent(context, GuestSessionService::class.java).putExtra(EXTRA_TITLE, title)
                context.startForegroundService(intent)
            }
        }

        fun stop(context: Context) {
            runCatching {
                context.stopService(Intent(context, GuestSessionService::class.java))
            }
        }
    }
}
