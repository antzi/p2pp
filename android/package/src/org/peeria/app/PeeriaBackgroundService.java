package org.peeria.app;

import android.Manifest;
import android.app.Activity;
import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.content.pm.ServiceInfo;
import android.os.Build;
import android.os.IBinder;
import android.provider.Settings;
import android.net.Uri;
import android.util.Log;

/**
 * Foreground service that keeps the Peeria process alive while the Qt
 * activity is in the background so the embedded core can continue syncing,
 * receiving messages and seeding retained content.
 */
public class PeeriaBackgroundService extends Service {
    public static final String CHANNEL_ID = "peeria_background";
    public static final String ACTION_STOP = "org.peeria.app.action.STOP_PEERIA_SERVICE";
    public static final int NOTIFICATION_ID = 4201;
    public static final int NOTIFICATION_PERMISSION_REQUEST = 4202;
    public static final int TIMEOUT_NOTIFICATION_ID = 4203;

    @Override
    public void onCreate() {
        super.onCreate();
        createNotificationChannel();
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        if (intent != null && ACTION_STOP.equals(intent.getAction())) {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.N)
                stopForeground(STOP_FOREGROUND_REMOVE);
            else
                stopForeground(true);
            stopSelf();
            return START_NOT_STICKY;
        }
        NotificationManager manager = getSystemService(NotificationManager.class);
        if (manager != null)
            manager.cancel(TIMEOUT_NOTIFICATION_ID);
        Notification notification = buildNotification();
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            startForeground(NOTIFICATION_ID, notification,
                    ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC);
        } else {
            startForeground(NOTIFICATION_ID, notification);
        }
        return START_STICKY;
    }

    /**
     * Android 15+ limits targetSdk 35+ dataSync foreground services to six
     * hours per 24-hour period. Stop gracefully and tell the user to reopen
     * Peeria (which restarts the service and resets the budget).
     */
    @Override
    public void onTimeout(int startId, int fgsType) {
        Log.w("PeeriaBackgroundService",
                "Foreground dataSync timeout reached; pausing background sync");
        NotificationManager manager = getSystemService(NotificationManager.class);
        if (manager != null) {
            try {
                manager.notify(TIMEOUT_NOTIFICATION_ID, buildTimeoutNotification());
            } catch (Exception exc) {
                Log.w("PeeriaBackgroundService",
                        "Could not post background timeout notification", exc);
            }
        }
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.N)
            stopForeground(STOP_FOREGROUND_REMOVE);
        else
            stopForeground(true);
        stopSelf(startId);
    }

    @Override
    public IBinder onBind(Intent intent) {
        return null;
    }

    private void createNotificationChannel() {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.O)
            return;
        NotificationManager manager = getSystemService(NotificationManager.class);
        if (manager == null || manager.getNotificationChannel(CHANNEL_ID) != null)
            return;
        NotificationChannel channel = new NotificationChannel(
                CHANNEL_ID, "Peeria background service",
                NotificationManager.IMPORTANCE_LOW);
        channel.setDescription(
                "Keeps Peeria connected, syncing and sharing in the background");
        channel.setShowBadge(false);
        manager.createNotificationChannel(channel);
    }

    @SuppressWarnings("deprecation")
    private Notification buildNotification() {
        Notification.Builder builder;
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O)
            builder = new Notification.Builder(this, CHANNEL_ID);
        else
            builder = new Notification.Builder(this);

        Intent openIntent = getPackageManager().getLaunchIntentForPackage(getPackageName());
        PendingIntent contentIntent = null;
        if (openIntent != null) {
            openIntent.setFlags(Intent.FLAG_ACTIVITY_SINGLE_TOP |
                    Intent.FLAG_ACTIVITY_CLEAR_TOP);
            int flags = PendingIntent.FLAG_UPDATE_CURRENT;
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.M)
                flags |= PendingIntent.FLAG_IMMUTABLE;
            contentIntent = PendingIntent.getActivity(this, 0, openIntent, flags);
        }

        Intent stopIntent = new Intent(this, PeeriaBackgroundService.class);
        stopIntent.setAction(ACTION_STOP);
        int stopFlags = PendingIntent.FLAG_UPDATE_CURRENT;
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.M)
            stopFlags |= PendingIntent.FLAG_IMMUTABLE;
        PendingIntent stopPending = PendingIntent.getService(this, 1, stopIntent,
                stopFlags);

        builder.setSmallIcon(android.R.drawable.ic_dialog_info)
                .setContentTitle("Peeria is running")
                .setContentText("Syncing and sharing your network in the background")
                .setOngoing(true)
                .setOnlyAlertOnce(true)
                .setShowWhen(false)
                .setCategory(Notification.CATEGORY_SERVICE)
                .setPriority(Notification.PRIORITY_LOW)
                .addAction(android.R.drawable.ic_menu_close_clear_cancel,
                        "Stop", stopPending);
        if (contentIntent != null)
            builder.setContentIntent(contentIntent);
        return builder.build();
    }

    private Notification buildTimeoutNotification() {
        Notification.Builder builder;
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O)
            builder = new Notification.Builder(this, CHANNEL_ID);
        else
            builder = new Notification.Builder(this);
        Intent openIntent = getPackageManager().getLaunchIntentForPackage(getPackageName());
        if (openIntent != null) {
            openIntent.setFlags(Intent.FLAG_ACTIVITY_SINGLE_TOP |
                    Intent.FLAG_ACTIVITY_CLEAR_TOP);
            int flags = PendingIntent.FLAG_UPDATE_CURRENT;
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.M)
                flags |= PendingIntent.FLAG_IMMUTABLE;
            PendingIntent contentIntent = PendingIntent.getActivity(this, 2,
                    openIntent, flags);
            builder.setContentIntent(contentIntent);
        }
        builder.setSmallIcon(android.R.drawable.ic_dialog_info)
                .setContentTitle("Background sync paused")
                .setContentText("Android's background time limit was reached. Open Peeria to resume syncing and sharing.")
                .setStyle(new Notification.BigTextStyle().bigText(
                        "Android's background time limit was reached. Open Peeria to resume syncing and sharing."))
                .setAutoCancel(true)
                .setOnlyAlertOnce(true)
                .setShowWhen(false)
                .setCategory(Notification.CATEGORY_STATUS)
                .setPriority(Notification.PRIORITY_DEFAULT);
        return builder.build();
    }

    /** Start the foreground service from the Qt application (called via JNI). */
    public static void start(Context context) {
        if (context == null)
            return;
        Intent intent = new Intent(context, PeeriaBackgroundService.class);
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O)
            context.startForegroundService(intent);
        else
            context.startService(intent);
    }

    /** Open Android's app-details page (battery optimization, permissions, etc.). */
    public static void openAppSettings(Activity activity) {
        if (activity == null)
            return;
        activity.runOnUiThread(() -> {
            try {
                Intent intent = new Intent(Settings.ACTION_APPLICATION_DETAILS_SETTINGS,
                        Uri.parse("package:" + activity.getPackageName()));
                activity.startActivity(intent);
            } catch (Exception exc) {
                Log.w("PeeriaBackgroundService", "Could not open app settings", exc);
            }
        });
    }

    /** Open this app's notification settings (channel/importance controls). */
    public static void openNotificationSettings(Activity activity) {
        if (activity == null)
            return;
        activity.runOnUiThread(() -> {
            try {
                Intent intent;
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
                    intent = new Intent(Settings.ACTION_APP_NOTIFICATION_SETTINGS);
                    intent.putExtra(Settings.EXTRA_APP_PACKAGE, activity.getPackageName());
                } else {
                    intent = new Intent(Settings.ACTION_APPLICATION_DETAILS_SETTINGS,
                            Uri.parse("package:" + activity.getPackageName()));
                }
                activity.startActivity(intent);
            } catch (Exception exc) {
                Log.w("PeeriaBackgroundService", "Could not open notification settings", exc);
            }
        });
    }

    /** Ask for Android 13+ notification permission so the FGS notification is visible. */
    public static void requestNotificationPermission(Activity activity) {
        if (activity == null || Build.VERSION.SDK_INT < 33)
            return;
        activity.runOnUiThread(() -> {
            if (activity.checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) !=
                    PackageManager.PERMISSION_GRANTED) {
                activity.requestPermissions(
                        new String[]{Manifest.permission.POST_NOTIFICATIONS},
                        NOTIFICATION_PERMISSION_REQUEST);
            }
        });
    }
}
