package dev.fiveos.app.service

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.os.IBinder
import dev.fiveos.app.MainActivity
import dev.fiveos.app.engines.EngineOrchestrator
import dev.fiveos.app.ui.GuestDisplayActivity

class GuestSessionService : Service() {
    override fun onBind(intent: Intent?): IBinder? = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        if (intent?.action == ACTION_STOP) {
            EngineOrchestrator.stopActive()
            stopForeground(STOP_FOREGROUND_REMOVE)
            stopSelf()
            return START_NOT_STICKY
        }

        val title = intent?.getStringExtra(EXTRA_TITLE) ?: "5OS Session"
        ensureChannel()
        startForeground(NOTIFICATION_ID, buildNotification(title))
        return START_STICKY
    }

    override fun onDestroy() {
        EngineOrchestrator.stopActive()
        super.onDestroy()
    }

    private fun ensureChannel() {
        val nm = getSystemService(NotificationManager::class.java)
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
            val intent = Intent(context, GuestSessionService::class.java).putExtra(EXTRA_TITLE, title)
            context.startForegroundService(intent)
        }

        fun stop(context: Context) {
            context.startService(Intent(context, GuestSessionService::class.java).setAction(ACTION_STOP))
        }
    }
}
