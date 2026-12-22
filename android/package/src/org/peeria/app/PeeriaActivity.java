package org.peeria.app;

import android.app.Activity;
import android.content.ActivityNotFoundException;
import android.content.ContentResolver;
import android.content.Intent;
import android.content.pm.ResolveInfo;
import android.database.Cursor;
import android.net.Uri;
import android.os.Bundle;
import android.provider.MediaStore;
import android.provider.OpenableColumns;
import android.util.Log;

import androidx.core.content.FileProvider;

import org.qtproject.qt.android.bindings.QtActivity;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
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
    public static final int PURPOSE_POST = 1;
    public static final int PURPOSE_MESSAGE = 2;
    public static final int PURPOSE_SHARE = 3;

    private int pendingPickPurpose = PURPOSE_POST;
    private int pendingCapturePurpose = PURPOSE_POST;
    private String pendingCapturePath = "";
    private Uri pendingCaptureUri = null;
    private static boolean qtReady = false;
    private static String pendingShareText = "";
    private static String pendingSharePath = "";
    private static String pendingShareName = "";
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

    @Override
    public void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        handleShareIntent(getIntent());
    }

    @Override
    protected void onResume() {
        super.onResume();
        // Restart the foreground service if the user returns after tapping Stop.
        PeeriaBackgroundService.start(this);
    }

    @Override
    public void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        setIntent(intent);
        handleShareIntent(intent);
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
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

    /** Called from C++ once the Qt/QML shell is loaded and can accept events. */
    public static void notifyQtReady() {
        qtReady = true;
        dispatchPendingShare();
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
