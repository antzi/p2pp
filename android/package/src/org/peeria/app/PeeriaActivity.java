package org.peeria.app;

import android.Manifest;
import android.app.Activity;
import android.content.ActivityNotFoundException;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.ContentResolver;
import android.content.ContentValues;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.ResolveInfo;
import android.database.Cursor;
import android.graphics.Color;
import android.graphics.Insets;
import android.media.MediaScannerConnection;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.os.Handler;
import android.os.Looper;
import android.provider.DocumentsContract;
import android.provider.MediaStore;
import android.provider.OpenableColumns;
import android.util.Log;
import android.webkit.MimeTypeMap;
import android.widget.Toast;
import android.view.View;
import android.view.Window;
import android.view.WindowInsets;
import android.view.WindowInsetsController;

import androidx.core.content.FileProvider;

import org.qtproject.qt.android.bindings.QtActivity;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.ArrayList;
import java.util.List;

/**
 * Qt activity with native Android file picking (Storage Access Framework)
 * and ACTION_SEND share-intent import. Selected/shared content is copied into
 * app-private storage and reported to the shared AppController via JNI.
 */
public class PeeriaActivity extends QtActivity {
    private static final int REQUEST_PICK_FILE = 4301;
    private static final int REQUEST_CAPTURE_PHOTO = 4302;
    private static final int REQUEST_PICK_FOLDER = 4303;
    private static final int REQUEST_SCAN_QR = 4304;
    private static final int REQUEST_LIVE_PERMISSIONS = 4305;
    private static final String AUTO_SHARE_PREFS = "peeria_autoshare";
    private static final String KEY_TREE_URI = "tree_uri";
    private static final String KEY_TREE_PATH = "tree_path";
    private static final String KEY_LAST_SYNC = "last_sync_ms";
    private static final long AUTO_SHARE_REFRESH_MS = 60000L;
    private static final long AUTO_SHARE_WATCH_INTERVAL_MS = 60000L;
    private static final Object AUTO_SHARE_LOCK = new Object();
    public static final int PURPOSE_POST = 1;
    public static final int PURPOSE_MESSAGE = 2;
    public static final int PURPOSE_SHARE = 3;

    private final Handler autoShareHandler = new Handler(Looper.getMainLooper());
    private final Runnable autoShareRefreshRunnable = new Runnable() {
        @Override
        public void run() {
            new Thread(PeeriaActivity.this::refreshImportedAutoShareTree).start();
            autoShareHandler.postDelayed(this, AUTO_SHARE_WATCH_INTERVAL_MS);
        }
    };
    private int pendingPickPurpose = PURPOSE_POST;
    private int pendingCapturePurpose = PURPOSE_POST;
    private String pendingCapturePath = "";
    private Uri pendingCaptureUri = null;
    private String pendingQrPurpose = "";
    private static boolean qtReady = false;
    private static String pendingShareText = "";
    private static String pendingSharePath = "";
    private static String pendingShareName = "";
    private static String pendingQrPayload = "";
    private static final ArrayList<String> pendingSharePaths = new ArrayList<>();
    private static final ArrayList<String> pendingShareNames = new ArrayList<>();

    private static native void nativeFilePicked(int purpose, boolean ok,
                                                String path, String name,
                                                String error);
    private static native void nativeSharedContent(String text, String path,
                                                   String name);
    private static native void nativeSharedContentBatch(String text,
                                                        String[] paths,
                                                        String[] names);
    private static native void nativeFolderPicked(String path, String name);
    private static native void nativeFolderPickFailed(String error);
    private static native void nativeQrScanned(String payload, String error,
                                               String purpose);

    @Override
    public void onCreate(Bundle savedInstanceState) {
        // Peeria has a dark-first UI. Qt 6.10 defaults to
        // Theme_DeviceDefault_DayNight, which picks a light window/status/
        // navigation-bar theme when the phone is in light mode. Setting a
        // custom theme before super.onCreate makes QtActivityBase keep the
        // dark DeviceDefault theme (dialogs/system bar icon contrast match).
        setTheme(android.R.style.Theme_DeviceDefault);
        super.onCreate(savedInstanceState);
        applySystemBarInsets();
        handleShareIntent(getIntent());
        handleQrIntent(getIntent());
    }

    /**
     * Android 15+ (targetSdk 35+) enforces edge-to-edge drawing, while Qt does
     * not expose window safe-area insets to QML. Pad the Android content
     * container by the system bar/IME insets (API 35+) so the bottom tabs and
     * page headers stay clear of the navigation and status bars on all devices.
     */
    private void applySystemBarInsets() {
        if (Build.VERSION.SDK_INT < 35)
            return;
        final int background = Color.rgb(13, 17, 23); /* theme.bg #0D1117 */
        final Window window = getWindow();
        if (window != null) {
            window.getDecorView().setBackgroundColor(background);
            final WindowInsetsController controller = window.getInsetsController();
            if (controller != null) {
                final int bars = WindowInsetsController.APPEARANCE_LIGHT_STATUS_BARS |
                                  WindowInsetsController.APPEARANCE_LIGHT_NAVIGATION_BARS;
                controller.setSystemBarsAppearance(0, bars);
            }
        }
        final View content = findViewById(android.R.id.content);
        if (content == null)
            return;
        content.setBackgroundColor(background);
        content.setOnApplyWindowInsetsListener((view, insets) -> {
            final Insets bars = insets.getInsets(
                    WindowInsets.Type.systemBars() |
                    WindowInsets.Type.displayCutout() |
                    WindowInsets.Type.ime());
            if (view.getPaddingLeft() != bars.left ||
                    view.getPaddingTop() != bars.top ||
                    view.getPaddingRight() != bars.right ||
                    view.getPaddingBottom() != bars.bottom) {
                view.setPadding(bars.left, bars.top, bars.right, bars.bottom);
            }
            return insets;
        });
        content.requestApplyInsets();
    }

    @Override
    protected void onResume() {
        super.onResume();
        // Restart the foreground service if the user returns after tapping Stop.
        PeeriaBackgroundService.start(this);
        autoShareHandler.removeCallbacks(autoShareRefreshRunnable);
        autoShareHandler.post(autoShareRefreshRunnable);
    }

    @Override
    protected void onPause() {
        autoShareHandler.removeCallbacks(autoShareRefreshRunnable);
        super.onPause();
    }

    @Override
    protected void onDestroy() {
        autoShareHandler.removeCallbacks(autoShareRefreshRunnable);
        super.onDestroy();
    }

    @Override
    public void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        setIntent(intent);
        handleShareIntent(intent);
        handleQrIntent(intent);
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        if (requestCode == REQUEST_SCAN_QR) {
            final String purpose = pendingQrPurpose;
            pendingQrPurpose = "";
            if (resultCode == RESULT_OK && data != null) {
                String payload = data.getStringExtra(QrScanActivity.EXTRA_PAYLOAD);
                String error = data.getStringExtra(QrScanActivity.EXTRA_ERROR);
                nativeQrScanned(payload == null ? "" : payload,
                        error == null ? "" : error, purpose);
            } else {
                String error = data != null
                        ? data.getStringExtra(QrScanActivity.EXTRA_ERROR) : "";
                nativeQrScanned("", error == null || error.isEmpty()
                        ? "cancelled" : error, purpose);
            }
            return;
        }
        if (requestCode == REQUEST_PICK_FOLDER) {
            if (resultCode != RESULT_OK || data == null || data.getData() == null) {
                nativeFolderPickFailed("No folder selected");
                return;
            }
            final Uri treeUri = data.getData();
            try {
                getContentResolver().takePersistableUriPermission(treeUri,
                        Intent.FLAG_GRANT_READ_URI_PERMISSION);
            } catch (Exception ignored) {
                // The snapshot copy below still works with the temporary grant.
            }
            new Thread(() -> copyPickedFolder(treeUri)).start();
            return;
        }
        if (requestCode == REQUEST_CAPTURE_PHOTO) {
            final int purpose = pendingCapturePurpose;
            final String path = pendingCapturePath;
            pendingCapturePath = "";
            pendingCaptureUri = null;
            File photo = path.isEmpty() ? null : new File(path);
            if (resultCode != RESULT_OK || photo == null || !photo.exists() ||
                    photo.length() == 0) {
                if (photo != null)
                    //noinspection ResultOfMethodCallIgnored
                    photo.delete();
                nativeFilePicked(purpose, false, "", "",
                        "No photo captured");
                return;
            }
            final String name = photo.getName();
            nativeFilePicked(purpose, true, path, name, "");
            return;
        }
        if (requestCode == REQUEST_PICK_FILE) {
            final int purpose = pendingPickPurpose;
            if (resultCode != RESULT_OK || data == null || data.getData() == null) {
                nativeFilePicked(purpose, false, "", "", "No file selected");
                return;
            }
            final Uri uri = data.getData();
            new Thread(() -> copyPickedDocument(purpose, uri)).start();
            return;
        }
        super.onActivityResult(requestCode, resultCode, data);
    }

    private void copyPickedDocument(final int purpose, final Uri uri) {
        try {
            CopiedFile copied = copyUriToIncoming(uri, "picked");
            runOnUiThread(() -> nativeFilePicked(purpose, true,
                    copied.path, copied.name, ""));
        } catch (Exception exc) {
            Log.w("PeeriaActivity", "Could not import picked document", exc);
            final String message = exc.getMessage() != null
                    ? exc.getMessage() : "Could not import selected file";
            runOnUiThread(() -> nativeFilePicked(purpose, false, "", "",
                    message));
        }
    }

    /** Called from C++ through JNI to pick a folder tree and import a snapshot. */
    /**
     * Debug-only smoke-test hook: launch with
     * `--ez peeria_smoke_onboarding true` to run the same device-held
     * onboarding completion path as the UI button without depending on
     * software-emulated rendering speed. No-op in non-debuggable builds.
     */
    public static boolean consumeSmokeOnboarding(Activity activity) {
        if (activity == null)
            return false;
        if ((activity.getApplicationInfo().flags &
                android.content.pm.ApplicationInfo.FLAG_DEBUGGABLE) == 0)
            return false;
        Intent intent = activity.getIntent();
        if (intent == null ||
                !intent.getBooleanExtra("peeria_smoke_onboarding", false))
            return false;
        intent.removeExtra("peeria_smoke_onboarding");
        return true;
    }

    /** Request camera and microphone access for live broadcast capture. */
    public static boolean ensureLivePermissions(Activity activity) {
        if (activity == null)
            return false;
        final String[] required = new String[]{
                Manifest.permission.CAMERA,
                Manifest.permission.RECORD_AUDIO
        };
        final ArrayList<String> missing = new ArrayList<>();
        for (String permission : required) {
            if (activity.checkSelfPermission(permission) !=
                    android.content.pm.PackageManager.PERMISSION_GRANTED)
                missing.add(permission);
        }
        if (missing.isEmpty())
            return true;
        activity.requestPermissions(missing.toArray(new String[0]),
                REQUEST_LIVE_PERMISSIONS);
        return false;
    }

    public static void pickFolderTree(Activity activity) {
        if (activity == null)
            return;
        activity.runOnUiThread(() -> {
            if (!(activity instanceof PeeriaActivity)) {
                nativeFolderPickFailed("Folder picking requires the Peeria activity");
                return;
            }
            PeeriaActivity peeria = (PeeriaActivity) activity;
            Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
            intent.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION |
                    Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION);
            try {
                peeria.startActivityForResult(intent, REQUEST_PICK_FOLDER);
            } catch (ActivityNotFoundException exc) {
                nativeFolderPickFailed("No folder picker available on this device");
            }
        });
    }

    private void copyTreeSnapshot(Uri treeUri, File dest) throws IOException {
        if (!dest.exists() && !dest.mkdirs())
            throw new IOException("Could not create folder " + dest.getName());
        String treeId = DocumentsContract.getTreeDocumentId(treeUri);
        Uri childrenUri = DocumentsContract.buildChildDocumentsUriUsingTree(
                treeUri, treeId);
        copyTreeChildren(treeUri, childrenUri, dest);
    }

    private void copyPickedFolder(final Uri treeUri) {
        try {
            File root = new File(getFilesDir(), "autoshare");
            if (!root.exists() && !root.mkdirs())
                throw new IOException("Could not create auto-share directory");
            File dest = new File(root, "imported-" + System.currentTimeMillis());
            synchronized (AUTO_SHARE_LOCK) {
                copyTreeSnapshot(treeUri, dest);
                SharedPreferences prefs = getSharedPreferences(AUTO_SHARE_PREFS, MODE_PRIVATE);
                prefs.edit()
                        .putString(KEY_TREE_URI, treeUri.toString())
                        .putString(KEY_TREE_PATH, dest.getAbsolutePath())
                        .putLong(KEY_LAST_SYNC, System.currentTimeMillis())
                        .apply();
            }
            String treeId = DocumentsContract.getTreeDocumentId(treeUri);
            String name = "Imported folder";
            if (treeId != null && !treeId.isEmpty()) {
                String cleaned = treeId;
                int colon = cleaned.lastIndexOf(':');
                if (colon >= 0 && colon + 1 < cleaned.length())
                    cleaned = cleaned.substring(colon + 1);
                int slash = cleaned.lastIndexOf('/');
                if (slash >= 0 && slash + 1 < cleaned.length())
                    cleaned = cleaned.substring(slash + 1);
                if (!cleaned.isEmpty())
                    name = cleaned;
            }
            final String finalName = name;
            final String finalPath = dest.getAbsolutePath();
            runOnUiThread(() -> nativeFolderPicked(finalPath, finalName));
        } catch (Exception exc) {
            Log.w("PeeriaActivity", "Could not import folder tree", exc);
            final String message = exc.getMessage() != null
                    ? exc.getMessage() : "Could not import selected folder";
            runOnUiThread(() -> nativeFolderPickFailed(message));
        }
    }

    /** Refresh the imported auto-share folder snapshot from its SAF tree URI. */
    private void refreshImportedAutoShareTree() {
        synchronized (AUTO_SHARE_LOCK) {
            try {
                SharedPreferences prefs = getSharedPreferences(AUTO_SHARE_PREFS, MODE_PRIVATE);
                final String uriText = prefs.getString(KEY_TREE_URI, "");
                final String path = prefs.getString(KEY_TREE_PATH, "");
                if (uriText.isEmpty() || path.isEmpty())
                    return;
                final long now = System.currentTimeMillis();
                if (now - prefs.getLong(KEY_LAST_SYNC, 0L) < AUTO_SHARE_REFRESH_MS)
                    return;
                final File dest = new File(path);
                final File root = new File(getFilesDir(), "autoshare");
                if (!dest.getAbsolutePath().startsWith(root.getAbsolutePath() + File.separator))
                    return;
                final File temp = new File(path + ".sync");
                deleteRecursive(temp);
                copyTreeSnapshot(Uri.parse(uriText), temp);
                deleteRecursive(dest);
                if (!temp.renameTo(dest)) {
                    Log.w("PeeriaActivity", "Could not replace auto-share folder snapshot");
                    deleteRecursive(temp);
                    return;
                }
                prefs.edit().putLong(KEY_LAST_SYNC, now).apply();
            } catch (Exception exc) {
                Log.w("PeeriaActivity", "Could not refresh auto-share folder", exc);
            }
        }
    }

    private static void deleteRecursive(File file) {
        if (file == null || !file.exists())
            return;
        File[] children = file.listFiles();
        if (children != null) {
            for (File child : children)
                deleteRecursive(child);
        }
        //noinspection ResultOfMethodCallIgnored
        file.delete();
    }

    private void copyTreeChildren(Uri treeUri, Uri childrenUri, File destDir)
            throws IOException {
        ContentResolver resolver = getContentResolver();
        String[] projection = new String[]{
                DocumentsContract.Document.COLUMN_DOCUMENT_ID,
                DocumentsContract.Document.COLUMN_DISPLAY_NAME,
                DocumentsContract.Document.COLUMN_MIME_TYPE
        };
        Cursor cursor = null;
        try {
            cursor = resolver.query(childrenUri, projection, null, null, null);
            if (cursor == null)
                return;
            while (cursor.moveToNext()) {
                String docId = cursor.getString(0);
                String display = cursor.getString(1);
                String mime = cursor.getString(2);
                if (docId == null)
                    continue;
                String safe = sanitizeFileName(
                        display == null || display.isEmpty() ? "file" : display);
                if (DocumentsContract.Document.MIME_TYPE_DIR.equals(mime)) {
                    File sub = uniqueChild(destDir, safe, true);
                    if (!sub.exists() && !sub.mkdirs())
                        throw new IOException("Could not create folder " + safe);
                    Uri childChildren =
                            DocumentsContract.buildChildDocumentsUriUsingTree(
                                    treeUri, docId);
                    copyTreeChildren(treeUri, childChildren, sub);
                } else {
                    Uri docUri = DocumentsContract.buildDocumentUriUsingTree(
                            treeUri, docId);
                    File out = uniqueChild(destDir, safe, false);
                    InputStream in = resolver.openInputStream(docUri);
                    if (in == null)
                        throw new IOException("Could not open " + safe);
                    try (InputStream input = in;
                         FileOutputStream output = new FileOutputStream(out)) {
                        byte[] buffer = new byte[64 * 1024];
                        int read;
                        while ((read = input.read(buffer)) > 0)
                            output.write(buffer, 0, read);
                    } catch (IOException exc) {
                        //noinspection ResultOfMethodCallIgnored
                        out.delete();
                        throw exc;
                    }
                }
            }
        } finally {
            if (cursor != null)
                cursor.close();
        }
    }

    private static File uniqueChild(File dir, String name, boolean directory) {
        File candidate = new File(dir, name);
        if (!candidate.exists())
            return candidate;
        String base = name;
        String ext = "";
        if (!directory) {
            int dot = name.lastIndexOf('.');
            if (dot > 0) {
                base = name.substring(0, dot);
                ext = name.substring(dot);
            }
        }
        for (int i = 2; i < 10000; ++i) {
            candidate = new File(dir, base + "-" + i + ext);
            if (!candidate.exists())
                return candidate;
        }
        return new File(dir, base + "-" + System.currentTimeMillis() + ext);
    }

    /** Called from C++ through JNI to capture a photo with the camera app. */
    public static void capturePhoto(Activity activity, int purpose) {
        if (activity == null)
            return;
        activity.runOnUiThread(() -> {
            if (!(activity instanceof PeeriaActivity)) {
                nativeFilePicked(purpose, false, "", "",
                        "Camera capture requires the Peeria activity");
                return;
            }
            PeeriaActivity peeria = (PeeriaActivity) activity;
            Intent intent = new Intent(MediaStore.ACTION_IMAGE_CAPTURE);
            List<ResolveInfo> handlers = activity.getPackageManager()
                    .queryIntentActivities(intent,
                            android.content.pm.PackageManager.MATCH_DEFAULT_ONLY);
            if (handlers == null || handlers.isEmpty()) {
                nativeFilePicked(purpose, false, "", "",
                        "No camera app available on this device");
                return;
            }
            try {
                File dir = new File(activity.getFilesDir(), "incoming");
                if (!dir.exists() && !dir.mkdirs())
                    throw new IOException("Could not create import directory");
                File photo = new File(dir,
                        "capture-" + System.currentTimeMillis() + ".jpg");
                Uri uri = FileProvider.getUriForFile(activity,
                        activity.getPackageName() + ".qtprovider", photo);
                peeria.pendingCapturePurpose = purpose;
                peeria.pendingCapturePath = photo.getAbsolutePath();
                peeria.pendingCaptureUri = uri;
                intent.putExtra(MediaStore.EXTRA_OUTPUT, uri);
                intent.addFlags(Intent.FLAG_GRANT_WRITE_URI_PERMISSION |
                        Intent.FLAG_GRANT_READ_URI_PERMISSION);
                for (ResolveInfo handler : handlers) {
                    if (handler.activityInfo != null) {
                        activity.grantUriPermission(
                                handler.activityInfo.packageName, uri,
                                Intent.FLAG_GRANT_WRITE_URI_PERMISSION |
                                        Intent.FLAG_GRANT_READ_URI_PERMISSION);
                    }
                }
                peeria.startActivityForResult(intent, REQUEST_CAPTURE_PHOTO);
            } catch (Exception exc) {
                Log.w("PeeriaActivity", "Could not launch camera", exc);
                final String message = exc.getMessage() != null
                        ? exc.getMessage() : "Could not launch camera";
                nativeFilePicked(purpose, false, "", "", message);
            }
        });
    }

    /** Called from C++ through JNI to open the system document picker. */
    public static void pickMedia(Activity activity, int purpose) {
        if (activity == null)
            return;
        activity.runOnUiThread(() -> {
            PeeriaActivity peeria = activity instanceof PeeriaActivity
                    ? (PeeriaActivity) activity : null;
            Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT);
            intent.addCategory(Intent.CATEGORY_OPENABLE);
            intent.setType("*/*");
            intent.putExtra(Intent.EXTRA_ALLOW_MULTIPLE, false);
            try {
                if (peeria != null) {
                    peeria.pendingPickPurpose = purpose;
                    peeria.startActivityForResult(intent, REQUEST_PICK_FILE);
                } else {
                    activity.startActivity(intent);
                }
            } catch (ActivityNotFoundException exc) {
                nativeFilePicked(purpose, false, "", "",
                        "No document picker available on this device");
            }
        });
    }

    /** Called from C++ to launch the in-app QR scanner for a contact or pairing code. */
    public static void startQrScanner(Activity activity, String purpose) {
        if (activity == null)
            return;
        final String cleanPurpose = purpose == null ? "" : purpose;
        activity.runOnUiThread(() -> {
            if (!(activity instanceof PeeriaActivity)) {
                nativeQrScanned("", "QR scanner requires the Peeria activity",
                        cleanPurpose);
                return;
            }
            PeeriaActivity peeria = (PeeriaActivity) activity;
            peeria.pendingQrPurpose = cleanPurpose;
            Intent intent = new Intent(activity, QrScanActivity.class);
            intent.putExtra(QrScanActivity.EXTRA_PURPOSE, cleanPurpose);
            try {
                peeria.startActivityForResult(intent, REQUEST_SCAN_QR);
            } catch (Exception exc) {
                Log.w("PeeriaActivity", "Could not launch QR scanner", exc);
                peeria.pendingQrPurpose = "";
                nativeQrScanned("", "Could not launch QR scanner", cleanPurpose);
            }
        });
    }

    /** Restart the app after identity migration so the core loads delegated files. */
    public static void restartApp(Activity activity) {
        if (activity == null)
            return;
        activity.runOnUiThread(() -> {
            Intent intent = new Intent(activity, PeeriaActivity.class);
            intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK |
                    Intent.FLAG_ACTIVITY_CLEAR_TASK);
            activity.startActivity(intent);
            activity.finishAffinity();
            activity.finish();
            android.os.Process.killProcess(android.os.Process.myPid());
        });
    }

    /** Called from C++ to share a Peeria post card PNG plus portable text. */
    public static void sharePost(Activity activity, String path, String title,
                                 String text) {
        if (activity == null)
            return;
        activity.runOnUiThread(() -> {
            try {
                Intent send = new Intent(Intent.ACTION_SEND);
                final String cleanTitle = title == null ? "Share Peeria post" : title;
                if (path != null && !path.isEmpty()) {
                    File file = new File(path);
                    if (!file.exists() || file.length() == 0)
                        throw new IOException("Post card image not found");
                    Uri uri = FileProvider.getUriForFile(activity,
                            activity.getPackageName() + ".qtprovider", file);
                    send.setType("image/png");
                    send.putExtra(Intent.EXTRA_STREAM, uri);
                    send.setClipData(ClipData.newRawUri(cleanTitle, uri));
                    send.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
                } else {
                    send.setType("text/plain");
                }
                if (text != null && !text.isEmpty())
                    send.putExtra(Intent.EXTRA_TEXT, text);
                send.putExtra(Intent.EXTRA_TITLE, cleanTitle);
                send.putExtra(Intent.EXTRA_SUBJECT, cleanTitle);
                Intent chooser = Intent.createChooser(send, cleanTitle);
                chooser.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
                activity.startActivity(chooser);
            } catch (Exception exc) {
                Log.w("PeeriaActivity", "Could not share post", exc);
                Toast.makeText(activity, "Could not share post",
                        Toast.LENGTH_SHORT).show();
            }
        });
    }

    /** Called from C++ to share a generated PNG (for example a contact card). */
    public static void shareImage(Activity activity, String path, String title) {
        if (activity == null)
            return;
        activity.runOnUiThread(() -> {
            try {
                File file = new File(path == null ? "" : path);
                if (!file.exists() || file.length() == 0)
                    throw new IOException("Image file not found");
                Uri uri = FileProvider.getUriForFile(activity,
                        activity.getPackageName() + ".qtprovider", file);
                Intent send = new Intent(Intent.ACTION_SEND);
                send.setType("image/png");
                send.putExtra(Intent.EXTRA_STREAM, uri);
                if (title != null && !title.isEmpty())
                    send.putExtra(Intent.EXTRA_TITLE, title);
                send.setClipData(ClipData.newRawUri(
                        title == null || title.isEmpty() ? "Peeria contact card" : title,
                        uri));
                send.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
                Intent chooser = Intent.createChooser(send,
                        title == null || title.isEmpty() ? "Share image" : title);
                chooser.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
                activity.startActivity(chooser);
            } catch (Exception exc) {
                Log.w("PeeriaActivity", "Could not share image", exc);
                Toast.makeText(activity, "Could not share image",
                        Toast.LENGTH_SHORT).show();
            }
        });
    }

    private static String mimeFromName(String name) {
        String clean = name == null ? "" : name;
        int dot = clean.lastIndexOf('.');
        if (dot >= 0 && dot + 1 < clean.length()) {
            String ext = clean.substring(dot + 1).toLowerCase();
            String mime = MimeTypeMap.getSingleton().getMimeTypeFromExtension(ext);
            if (mime != null && !mime.isEmpty())
                return mime;
        }
        return "application/octet-stream";
    }

    private static String safeImageMime(String path, String mime) {
        if (mime != null && !mime.trim().isEmpty() &&
                !mime.startsWith("application/octet-stream"))
            return mime.trim();
        String guessed = mimeFromName(path);
        return guessed.startsWith("image/") ? guessed : "image/jpeg";
    }

    /** Called from C++ to copy an image file to the Android clipboard. */
    public static void copyImageToClipboard(Activity activity, String path,
                                            String title) {
        if (activity == null)
            return;
        activity.runOnUiThread(() -> {
            try {
                File file = new File(path == null ? "" : path);
                if (!file.exists() || file.length() == 0)
                    throw new IOException("Image file not found");
                Uri uri = FileProvider.getUriForFile(activity,
                        activity.getPackageName() + ".qtprovider", file);
                ClipboardManager clipboard = (ClipboardManager) activity
                        .getSystemService(Context.CLIPBOARD_SERVICE);
                if (clipboard == null)
                    throw new IOException("Clipboard unavailable");
                String label = title == null || title.trim().isEmpty()
                        ? file.getName() : title.trim();
                ClipData clip = ClipData.newUri(activity.getContentResolver(),
                        label, uri);
                clipboard.setPrimaryClip(clip);
                Toast.makeText(activity, "Image copied to clipboard",
                        Toast.LENGTH_SHORT).show();
            } catch (Exception exc) {
                Log.w("PeeriaActivity", "Could not copy image", exc);
                Toast.makeText(activity, "Could not copy image",
                        Toast.LENGTH_SHORT).show();
            }
        });
    }

    /** Called from C++ to share any media file as a file stream with another app. */
    public static void shareMediaFile(Activity activity, String path,
                                      String mime, String title) {
        if (activity == null)
            return;
        activity.runOnUiThread(() -> {
            try {
                File file = new File(path == null ? "" : path);
                if (!file.exists() || file.length() == 0)
                    throw new IOException("File not found");
                Uri uri = FileProvider.getUriForFile(activity,
                        activity.getPackageName() + ".qtprovider", file);
                String cleanTitle = title == null || title.trim().isEmpty()
                        ? file.getName() : title.trim();
                String type = mime == null || mime.trim().isEmpty()
                        ? mimeFromName(file.getName()) : mime.trim();
                Intent send = new Intent(Intent.ACTION_SEND);
                send.setType(type);
                send.putExtra(Intent.EXTRA_STREAM, uri);
                send.putExtra(Intent.EXTRA_TITLE, cleanTitle);
                send.putExtra(Intent.EXTRA_SUBJECT, cleanTitle);
                send.setClipData(ClipData.newRawUri(cleanTitle, uri));
                send.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
                Intent chooser = Intent.createChooser(send, cleanTitle);
                chooser.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
                activity.startActivity(chooser);
            } catch (Exception exc) {
                Log.w("PeeriaActivity", "Could not share media file", exc);
                Toast.makeText(activity, "Could not share file",
                        Toast.LENGTH_SHORT).show();
            }
        });
    }

    /** Called from C++ to save an image into the device Pictures/Peeria album. */
    public static void saveImageToDevice(Activity activity, String path,
                                         String name, String mime) {
        if (activity == null)
            return;
        final File source = new File(path == null ? "" : path);
        if (!source.exists() || source.length() == 0) {
            Toast.makeText(activity, "Image file not found",
                    Toast.LENGTH_SHORT).show();
            return;
        }
        final String displayName = sanitizeFileName(
                name == null || name.trim().isEmpty() ? source.getName() : name.trim());
        final String mimeType = safeImageMime(source.getName(), mime);
        new Thread(() -> {
            try {
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
                    ContentValues values = new ContentValues();
                    values.put(MediaStore.Images.Media.DISPLAY_NAME, displayName);
                    values.put(MediaStore.Images.Media.MIME_TYPE, mimeType);
                    values.put(MediaStore.Images.Media.RELATIVE_PATH,
                            Environment.DIRECTORY_PICTURES + File.separator + "Peeria");
                    values.put(MediaStore.Images.Media.IS_PENDING, 1);
                    ContentResolver resolver = activity.getContentResolver();
                    Uri uri = resolver.insert(
                            MediaStore.Images.Media.EXTERNAL_CONTENT_URI, values);
                    if (uri == null)
                        throw new IOException("Could not create media entry");
                    try (InputStream in = new FileInputStream(source);
                         OutputStream out = resolver.openOutputStream(uri)) {
                        if (out == null)
                            throw new IOException("Could not open output stream");
                        byte[] buffer = new byte[64 * 1024];
                        int read;
                        while ((read = in.read(buffer)) > 0)
                            out.write(buffer, 0, read);
                    } catch (Exception exc) {
                        resolver.delete(uri, null, null);
                        throw exc;
                    }
                    ContentValues done = new ContentValues();
                    done.put(MediaStore.Images.Media.IS_PENDING, 0);
                    resolver.update(uri, done, null, null);
                    activity.runOnUiThread(() -> Toast.makeText(activity,
                            "Image saved to Pictures/Peeria",
                            Toast.LENGTH_SHORT).show());
                } else {
                    File pictures = activity.getExternalFilesDir(
                            Environment.DIRECTORY_PICTURES);
                    File dir = new File(pictures, "Peeria");
                    if (!dir.exists() && !dir.mkdirs())
                        throw new IOException("Could not create Pictures folder");
                    File target = uniqueChild(dir, displayName, false);
                    try (InputStream in = new FileInputStream(source);
                         OutputStream out = new FileOutputStream(target)) {
                        byte[] buffer = new byte[64 * 1024];
                        int read;
                        while ((read = in.read(buffer)) > 0)
                            out.write(buffer, 0, read);
                    }
                    MediaScannerConnection.scanFile(activity,
                            new String[]{target.getAbsolutePath()},
                            new String[]{mimeType}, null);
                    final String savedPath = target.getAbsolutePath();
                    activity.runOnUiThread(() -> Toast.makeText(activity,
                            "Image saved to " + savedPath,
                            Toast.LENGTH_SHORT).show());
                }
            } catch (Exception exc) {
                Log.w("PeeriaActivity", "Could not save image", exc);
                activity.runOnUiThread(() -> Toast.makeText(activity,
                        "Could not save image", Toast.LENGTH_SHORT).show());
            }
        }).start();
    }

    /** Called from C++ once the Qt/QML shell is loaded and can accept events. */
    public static void notifyQtReady() {
        qtReady = true;
        dispatchPendingShare();
        dispatchPendingQr();
    }

    private void handleQrIntent(Intent intent) {
        if (intent == null || !Intent.ACTION_VIEW.equals(intent.getAction()))
            return;
        String payload = intent.getDataString();
        if (payload == null && intent.getData() != null)
            payload = intent.getData().toString();
        if (payload == null || payload.isEmpty())
            return;
        if (!payload.startsWith("peeria://contact/") &&
                !payload.startsWith("peeria://post/") &&
                !payload.startsWith("peeria-pair:"))
            return;
        Log.i("PeeriaActivity", "Received QR deep link (" +
                payload.length() + " chars)");
        setIntent(new Intent(Intent.ACTION_MAIN));
        queueQrPayload(payload);
    }

    private static synchronized void queueQrPayload(String payload) {
        pendingQrPayload = payload;
        dispatchPendingQr();
    }

    private static synchronized void dispatchPendingQr() {
        if (!qtReady || pendingQrPayload.isEmpty())
            return;
        final String payload = pendingQrPayload;
        pendingQrPayload = "";
        nativeQrScanned(payload, "", "");
    }

    private void handleShareIntent(Intent intent) {
        if (intent == null)
            return;
        final String action = intent.getAction();
        if (!Intent.ACTION_SEND.equals(action) &&
                !Intent.ACTION_SEND_MULTIPLE.equals(action))
            return;
        final String text = intent.getStringExtra(Intent.EXTRA_TEXT);
        final ArrayList<Uri> streams = new ArrayList<>();
        if (intent.getClipData() != null && intent.getClipData().getItemCount() > 0) {
            for (int i = 0; i < intent.getClipData().getItemCount(); ++i) {
                Uri uri = intent.getClipData().getItemAt(i).getUri();
                if (uri != null && !streams.contains(uri))
                    streams.add(uri);
            }
        }
        if (streams.isEmpty()) {
            Object extra = intent.getParcelableExtra(Intent.EXTRA_STREAM);
            if (extra instanceof Uri) {
                streams.add((Uri) extra);
            } else if (extra instanceof ArrayList) {
                for (Object item : (ArrayList<?>) extra) {
                    if (item instanceof Uri && !streams.contains(item))
                        streams.add((Uri) item);
                }
            }
        }
        if ((text == null || text.isEmpty()) && streams.isEmpty())
            return;
        setIntent(new Intent(Intent.ACTION_MAIN));
        if (streams.isEmpty()) {
            queueShare(text == null ? "" : text, "", "");
            return;
        }
        final String shareText = text == null ? "" : text;
        new Thread(() -> {
            final ArrayList<String> paths = new ArrayList<>();
            final ArrayList<String> names = new ArrayList<>();
            for (Uri uri : streams) {
                try {
                    CopiedFile copied = copyUriToIncoming(uri, "shared");
                    paths.add(copied.path);
                    names.add(copied.name);
                } catch (Exception exc) {
                    // Keep importing the rest; text-only share still works.
                    Log.w("PeeriaActivity", "Could not import shared stream", exc);
                }
            }
            if (paths.size() == 1) {
                queueShare(shareText, paths.get(0), names.get(0));
            } else if (paths.size() > 1) {
                queueShareBatch(shareText, paths, names);
            } else {
                queueShare(shareText, "", "");
            }
        }).start();
    }

    private static synchronized void queueShare(String text, String path,
                                                String name) {
        pendingShareText = text;
        pendingSharePath = path;
        pendingShareName = name;
        pendingSharePaths.clear();
        pendingShareNames.clear();
        dispatchPendingShare();
    }

    private static synchronized void queueShareBatch(String text,
                                                     ArrayList<String> paths,
                                                     ArrayList<String> names) {
        pendingShareText = text;
        pendingSharePath = "";
        pendingShareName = "";
        pendingSharePaths.clear();
        pendingShareNames.clear();
        pendingSharePaths.addAll(paths);
        pendingShareNames.addAll(names);
        dispatchPendingShare();
    }

    private static synchronized void dispatchPendingShare() {
        if (!qtReady)
            return;
        if (pendingShareText.isEmpty() && pendingSharePath.isEmpty() &&
                pendingSharePaths.isEmpty())
            return;
        final String text = pendingShareText;
        final String path = pendingSharePath;
        final String name = pendingShareName;
        final String[] paths = pendingSharePaths.toArray(new String[0]);
        final String[] names = pendingShareNames.toArray(new String[0]);
        pendingShareText = "";
        pendingSharePath = "";
        pendingShareName = "";
        pendingSharePaths.clear();
        pendingShareNames.clear();
        if (paths.length > 1)
            nativeSharedContentBatch(text, paths, names);
        else
            nativeSharedContent(text, path, name);
    }

    private static final class CopiedFile {
        final String path;
        final String name;

        CopiedFile(String path, String name) {
            this.path = path;
            this.name = name;
        }
    }

    private CopiedFile copyUriToIncoming(Uri uri, String prefix) throws IOException {
        ContentResolver resolver = getContentResolver();
        String displayName = queryDisplayName(resolver, uri);
        if (displayName == null || displayName.trim().isEmpty())
            displayName = uri.getLastPathSegment();
        if (displayName == null || displayName.trim().isEmpty())
            displayName = "file";
        displayName = sanitizeFileName(displayName);
        File dir = new File(getFilesDir(), "incoming");
        if (!dir.exists() && !dir.mkdirs())
            throw new IOException("Could not create import directory");
        File out = new File(dir, prefix + "-" + System.currentTimeMillis() +
                "-" + displayName);
        InputStream in;
        if ("file".equals(uri.getScheme()) && uri.getPath() != null)
            in = new java.io.FileInputStream(uri.getPath());
        else
            in = resolver.openInputStream(uri);
        if (in == null)
            throw new IOException("Could not open selected content");
        try (InputStream input = in;
             FileOutputStream output = new FileOutputStream(out)) {
            byte[] buffer = new byte[64 * 1024];
            int read;
            while ((read = input.read(buffer)) > 0)
                output.write(buffer, 0, read);
        } catch (IOException exc) {
            //noinspection ResultOfMethodCallIgnored
            out.delete();
            throw exc;
        }
        return new CopiedFile(out.getAbsolutePath(), displayName);
    }

    private static String queryDisplayName(ContentResolver resolver, Uri uri) {
        Cursor cursor = null;
        try {
            cursor = resolver.query(uri,
                    new String[]{OpenableColumns.DISPLAY_NAME}, null, null, null);
            if (cursor != null && cursor.moveToFirst()) {
                int index = cursor.getColumnIndex(OpenableColumns.DISPLAY_NAME);
                if (index >= 0)
                    return cursor.getString(index);
            }
        } catch (Exception ignored) {
            // fall back to the URI's last path segment
        } finally {
            if (cursor != null)
                cursor.close();
        }
        return null;
    }

    private static String sanitizeFileName(String raw) {
        String name = raw.replace('/', '_').replace('\\', '_');
        while (name.startsWith("."))
            name = name.substring(1);
        if (name.isEmpty() || name.equals(".") || name.equals(".."))
            name = "file";
        if (name.length() > 160)
            name = name.substring(name.length() - 160);
        return name;
    }
}
