package org.peeria.app;

import android.Manifest;
import android.app.Activity;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.graphics.Color;
import android.graphics.ImageFormat;
import android.graphics.Insets;
import android.graphics.Matrix;
import android.graphics.RectF;
import android.graphics.SurfaceTexture;
import android.hardware.camera2.CameraAccessException;
import android.hardware.camera2.CameraCaptureSession;
import android.hardware.camera2.CameraCharacteristics;
import android.hardware.camera2.CameraDevice;
import android.hardware.camera2.CameraManager;
import android.hardware.camera2.CaptureRequest;
import android.hardware.camera2.params.StreamConfigurationMap;
import android.media.Image;
import android.media.ImageReader;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.HandlerThread;
import android.util.Log;
import android.util.Size;
import android.view.Gravity;
import android.view.Surface;
import android.view.TextureView;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowInsets;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.TextView;

import com.google.zxing.BarcodeFormat;
import com.google.zxing.BinaryBitmap;
import com.google.zxing.DecodeHintType;
import com.google.zxing.NotFoundException;
import com.google.zxing.PlanarYUVLuminanceSource;
import com.google.zxing.ReaderException;
import com.google.zxing.common.HybridBinarizer;
import com.google.zxing.qrcode.QRCodeReader;

import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.Collections;
import java.util.EnumMap;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;

/**
 * Self-contained QR scanner built on the platform Camera2 API and the pure-Java
 * ZXing core decoder. Keeping decoding in Java avoids adding native camera/ML
 * libraries, so the 16 KB ELF page-size packaging guarantees stay unchanged.
 */
public class QrScanActivity extends Activity {
    public static final String EXTRA_PAYLOAD = "org.peeria.app.QR_PAYLOAD";
    public static final String EXTRA_ERROR = "org.peeria.app.QR_ERROR";
    public static final String EXTRA_PURPOSE = "org.peeria.app.QR_PURPOSE";

    private static final String TAG = "PeeriaQrScan";
    private static final int REQUEST_CAMERA = 4401;
    private static final long DECODE_INTERVAL_MS = 160L;

    private TextureView textureView;
    private TextView statusView;
    private String purpose = "";
    private String cameraId = "";
    private int sensorOrientation = 90;
    private int previewWidth = 1280;
    private int previewHeight = 720;
    private int afMode = CaptureRequest.CONTROL_AF_MODE_CONTINUOUS_PICTURE;

    private HandlerThread backgroundThread;
    private Handler backgroundHandler;
    private CameraDevice cameraDevice;
    private CameraCaptureSession captureSession;
    private ImageReader imageReader;
    private final QRCodeReader reader = new QRCodeReader();
    private volatile boolean finished = false;
    private volatile boolean decoding = false;
    private volatile boolean cameraOpening = false;
    private volatile boolean resumeWanted = false;
    private int cameraRetries = 0;
    private long lastDecodeAt = 0L;
    private String lastStatus = "";

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        setTheme(android.R.style.Theme_DeviceDefault_NoActionBar);
        super.onCreate(savedInstanceState);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        purpose = getIntent() == null ? "" :
                getIntent().getStringExtra(EXTRA_PURPOSE);
        if (purpose == null)
            purpose = "";

        FrameLayout root = new FrameLayout(this);
        root.setBackgroundColor(Color.rgb(13, 17, 23));
        textureView = new TextureView(this);
        root.addView(textureView, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT));

        View frame = new QrFrameOverlay(this);
        root.addView(frame, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT));

        TextView title = new TextView(this);
        title.setText(purpose.equals("pair")
                ? "Scan device pairing QR"
                : (purpose.equals("contact")
                   ? "Scan contact QR" : "Scan Peeria QR"));
        title.setTextColor(Color.WHITE);
        title.setTextSize(19f);
        title.setPadding(28, 36, 28, 12);
        title.setGravity(Gravity.CENTER_HORIZONTAL);
        root.addView(title, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.TOP));

        statusView = new TextView(this);
        statusView.setText(purpose.equals("pair")
                ? "Point the camera at the pairing QR on the primary device"
                : "Point the camera at a contact QR code");
        statusView.setTextColor(Color.rgb(198, 208, 220));
        statusView.setTextSize(13f);
        statusView.setPadding(24, 12, 24, 12);
        statusView.setGravity(Gravity.CENTER);
        FrameLayout.LayoutParams statusParams = new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.BOTTOM);
        statusParams.bottomMargin = 140;
        root.addView(statusView, statusParams);

        Button cancel = new Button(this);
        cancel.setText("Cancel");
        cancel.setOnClickListener(v -> finish());
        FrameLayout.LayoutParams cancelParams = new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.BOTTOM | Gravity.CENTER_HORIZONTAL);
        cancelParams.bottomMargin = 48;
        root.addView(cancel, cancelParams);
        setContentView(root);

        if (Build.VERSION.SDK_INT >= 30) {
            root.setOnApplyWindowInsetsListener((view, insets) -> {
                Insets bars = insets.getInsets(WindowInsets.Type.systemBars() |
                        WindowInsets.Type.displayCutout());
                view.setPadding(0, bars.top, 0, bars.bottom);
                return insets;
            });
            root.requestApplyInsets();
        }

        textureView.setSurfaceTextureListener(new TextureView.SurfaceTextureListener() {
            @Override
            public void onSurfaceTextureAvailable(SurfaceTexture surface, int width, int height) {
                if (resumeWanted)
                    startCameraIfPermitted();
            }

            @Override
            public void onSurfaceTextureSizeChanged(SurfaceTexture surface, int width, int height) {
                configureTransform();
            }

            @Override
            public boolean onSurfaceTextureDestroyed(SurfaceTexture surface) {
                return true;
            }

            @Override
            public void onSurfaceTextureUpdated(SurfaceTexture surface) {
                // Frames are analyzed through ImageReader below.
            }
        });

        textureView.addOnLayoutChangeListener((v, l, t, r, b, ol, ot, or, ob) ->
                configureTransform());
    }

    @Override
    protected void onResume() {
        super.onResume();
        resumeWanted = true;
        startBackgroundThread();
        if (checkSelfPermission(Manifest.permission.CAMERA) ==
                PackageManager.PERMISSION_GRANTED) {
            startCameraIfPermitted();
        } else {
            requestPermissions(new String[]{Manifest.permission.CAMERA},
                    REQUEST_CAMERA);
        }
    }

    @Override
    protected void onPause() {
        resumeWanted = false;
        closeCamera();
        stopBackgroundThread();
        super.onPause();
    }

    @Override
    public void onRequestPermissionsResult(int requestCode, String[] permissions,
                                           int[] grantResults) {
        if (requestCode != REQUEST_CAMERA)
            return;
        if (grantResults.length > 0 &&
                grantResults[0] == PackageManager.PERMISSION_GRANTED) {
            // The permission dialog can pause/restart the activity; make sure
            // the background looper exists and the surface is ready before
            // opening the camera (this was the first-run configure failure).
            resumeWanted = true;
            startBackgroundThread();
            if (textureView != null && textureView.isAvailable()) {
                textureView.post(this::startCameraIfPermitted);
            }
        } else {
            finishWithError("Camera permission is required to scan QR codes");
        }
    }

    private void startBackgroundThread() {
        if (backgroundThread != null)
            return;
        backgroundThread = new HandlerThread("PeeriaQrScan");
        backgroundThread.start();
        backgroundHandler = new Handler(backgroundThread.getLooper());
    }

    private void stopBackgroundThread() {
        if (backgroundThread == null)
            return;
        backgroundThread.quitSafely();
        try {
            backgroundThread.join(1500);
        } catch (InterruptedException ignored) {
            Thread.currentThread().interrupt();
        }
        backgroundThread = null;
        backgroundHandler = null;
    }

    private void startCameraIfPermitted() {
        if (finished || !resumeWanted || cameraDevice != null || cameraOpening)
            return;
        if (!textureView.isAvailable())
            return;
        if (checkSelfPermission(Manifest.permission.CAMERA) !=
                PackageManager.PERMISSION_GRANTED)
            return;
        startBackgroundThread();
        if (backgroundHandler == null)
            return;
        try {
            CameraManager manager = (CameraManager) getSystemService(Context.CAMERA_SERVICE);
            if (manager == null)
                throw new CameraAccessException(CameraAccessException.CAMERA_ERROR,
                        "Camera service unavailable");
            String[] ids = manager.getCameraIdList();
            if (ids.length == 0) {
                finishWithError("No camera available on this device");
                return;
            }
            cameraId = "";
            for (String id : ids) {
                CameraCharacteristics chars = manager.getCameraCharacteristics(id);
                Integer facing = chars.get(CameraCharacteristics.LENS_FACING);
                if (facing != null &&
                        facing == CameraCharacteristics.LENS_FACING_BACK) {
                    cameraId = id;
                    break;
                }
            }
            if (cameraId.isEmpty())
                cameraId = ids[0];
            CameraCharacteristics chars = manager.getCameraCharacteristics(cameraId);
            Integer orientation =
                    chars.get(CameraCharacteristics.SENSOR_ORIENTATION);
            sensorOrientation = orientation == null ? 90 : orientation;
            Integer facing = chars.get(CameraCharacteristics.LENS_FACING);
            boolean front = facing != null &&
                    facing == CameraCharacteristics.LENS_FACING_FRONT;
            if (front)
                sensorOrientation = (360 - sensorOrientation) % 360;
            int[] afModes = chars.get(CameraCharacteristics.CONTROL_AF_AVAILABLE_MODES);
            afMode = CaptureRequest.CONTROL_AF_MODE_OFF;
            if (afModes != null) {
                for (int mode : afModes) {
                    if (mode == CaptureRequest.CONTROL_AF_MODE_CONTINUOUS_PICTURE) {
                        afMode = mode;
                        break;
                    }
                    if (mode == CaptureRequest.CONTROL_AF_MODE_AUTO)
                        afMode = mode;
                }
            }
            StreamConfigurationMap map =
                    chars.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP);
            Size previewSize = choosePreviewSize(
                    map == null ? null : map.getOutputSizes(SurfaceTexture.class),
                    map == null ? null : map.getOutputSizes(ImageFormat.YUV_420_888));
            previewWidth = previewSize.getWidth();
            previewHeight = previewSize.getHeight();
            imageReader = ImageReader.newInstance(previewWidth, previewHeight,
                    ImageFormat.YUV_420_888, 2);
            imageReader.setOnImageAvailableListener(this::onFrame, backgroundHandler);
            cameraOpening = true;
            manager.openCamera(cameraId, stateCallback, backgroundHandler);
        } catch (Exception exc) {
            cameraOpening = false;
            Log.w(TAG, "Could not open camera", exc);
            finishWithError("Could not open camera");
        }
    }

    private static Size choosePreviewSize(Size[] previewSizes, Size[] readerSizes) {
        if (previewSizes == null || previewSizes.length == 0)
            return new Size(1280, 720);
        Set<Long> readerSet = new HashSet<>();
        if (readerSizes != null) {
            for (Size size : readerSizes)
                readerSet.add(((long) size.getWidth() << 32) |
                        (size.getHeight() & 0xffffffffL));
        }
        List<Size> candidates = new ArrayList<>();
        for (Size size : previewSizes) {
            long key = ((long) size.getWidth() << 32) |
                    (size.getHeight() & 0xffffffffL);
            if (readerSet.isEmpty() || readerSet.contains(key))
                candidates.add(size);
        }
        if (candidates.isEmpty())
            for (Size size : previewSizes)
                candidates.add(size);
        Size best = candidates.get(0);
        long bestScore = Long.MAX_VALUE;
        for (Size size : candidates) {
            long pixels = (long) size.getWidth() * size.getHeight();
            if (pixels < 640L * 480L || pixels > 1920L * 1080L)
                continue;
            double ratio = (double) Math.max(size.getWidth(), size.getHeight()) /
                    Math.min(size.getWidth(), size.getHeight());
            long score = (long) (Math.abs(ratio - 16.0 / 9.0) * 1000000) +
                    Math.abs(pixels - 1280L * 720L);
            if (score < bestScore) {
                bestScore = score;
                best = size;
            }
        }
        return best;
    }

    private final CameraDevice.StateCallback stateCallback =
            new CameraDevice.StateCallback() {
        @Override
        public void onOpened(CameraDevice camera) {
            cameraOpening = false;
            if (finished || !resumeWanted) {
                camera.close();
                return;
            }
            cameraDevice = camera;
            // SurfaceTexture/TextureView must be touched on the UI thread.
            runOnUiThread(() -> {
                if (!finished && resumeWanted && cameraDevice == camera) {
                    createPreviewSession(camera);
                }
            });
        }

        @Override
        public void onDisconnected(CameraDevice camera) {
            cameraOpening = false;
            camera.close();
            if (cameraDevice == camera)
                cameraDevice = null;
            if (!finished && resumeWanted)
                scheduleCameraRetry();
        }

        @Override
        public void onError(CameraDevice camera, int error) {
            cameraOpening = false;
            camera.close();
            if (cameraDevice == camera)
                cameraDevice = null;
            if (!finished && resumeWanted)
                scheduleCameraRetry();
            else if (!finished)
                finishWithError("Camera error " + error);
        }
    };

    private void scheduleCameraRetry() {
        runOnUiThread(() -> {
            if (finished || !resumeWanted)
                return;
            if (cameraRetries >= 2) {
                finishWithError("Cannot configure camera preview");
                return;
            }
            cameraRetries++;
            closeCamera();
            textureView.postDelayed(this::startCameraIfPermitted, 350);
        });
    }

    private void createPreviewSession(CameraDevice camera) {
        if (finished || !resumeWanted || camera == null || imageReader == null ||
                !textureView.isAvailable())
            return;
        try {
            closeSessionOnly();
            SurfaceTexture texture = textureView.getSurfaceTexture();
            if (texture == null) {
                scheduleCameraRetry();
                return;
            }
            texture.setDefaultBufferSize(previewWidth, previewHeight);
            Surface previewSurface = new Surface(texture);
            List<Surface> surfaces = new ArrayList<>();
            surfaces.add(previewSurface);
            surfaces.add(imageReader.getSurface());
            camera.createCaptureSession(surfaces,
                    new CameraCaptureSession.StateCallback() {
                @Override
                public void onConfigured(CameraCaptureSession session) {
                    if (finished || !resumeWanted || cameraDevice != camera) {
                        try { session.close(); } catch (Exception ignored) {}
                        return;
                    }
                    captureSession = session;
                    cameraRetries = 0;
                    try {
                        CaptureRequest.Builder builder =
                                camera.createCaptureRequest(
                                        CameraDevice.TEMPLATE_PREVIEW);
                        builder.addTarget(previewSurface);
                        builder.addTarget(imageReader.getSurface());
                        builder.set(CaptureRequest.CONTROL_AF_MODE, afMode);
                        builder.set(CaptureRequest.CONTROL_AE_MODE,
                                CaptureRequest.CONTROL_AE_MODE_ON);
                        session.setRepeatingRequest(builder.build(), null,
                                backgroundHandler);
                        runOnUiThread(() -> {
                            configureTransform();
                            setStatusText(purpose.equals("pair")
                                    ? "Point the camera at the pairing QR on the primary device"
                                    : "Point the camera at a contact QR code");
                        });
                    } catch (Exception exc) {
                        Log.w(TAG, "Could not start preview", exc);
                        scheduleCameraRetry();
                    }
                }

                @Override
                public void onConfigureFailed(CameraCaptureSession session) {
                    Log.w(TAG, "Camera preview configure failed");
                    scheduleCameraRetry();
                }
            }, backgroundHandler);
        } catch (Exception exc) {
            Log.w(TAG, "Could not create preview session", exc);
            scheduleCameraRetry();
        }
    }

    private void configureTransform() {
        if (textureView == null || previewWidth <= 0 || previewHeight <= 0)
            return;
        int viewWidth = textureView.getWidth();
        int viewHeight = textureView.getHeight();
        if (viewWidth == 0 || viewHeight == 0)
            return;
        int displayDegrees = currentDisplayDegrees();
        // Sensor orientation is the clockwise rotation needed to make the
        // camera buffer upright in the device's natural orientation. Using
        // (sensor - display) keeps the live preview upright on portrait
        // phones; reversing this order rotates the preview 180 degrees.
        int rotation = (sensorOrientation - displayDegrees + 360) % 360;
        Matrix matrix = new Matrix();
        RectF viewRect = new RectF(0, 0, viewWidth, viewHeight);
        RectF bufferRect = new RectF(0, 0, previewHeight, previewWidth);
        float centerX = viewRect.centerX();
        float centerY = viewRect.centerY();
        if (rotation == 90 || rotation == 270) {
            bufferRect.offset(centerX - bufferRect.centerX(),
                    centerY - bufferRect.centerY());
            matrix.setRectToRect(viewRect, bufferRect, Matrix.ScaleToFit.FILL);
            float scale = Math.max(viewHeight / (float) previewHeight,
                    viewWidth / (float) previewWidth);
            matrix.postScale(scale, scale, centerX, centerY);
            matrix.postRotate(rotation, centerX, centerY);
        } else if (rotation == 180) {
            matrix.postRotate(180, centerX, centerY);
        }
        textureView.setTransform(matrix);
    }

    private void onFrame(ImageReader reader) {
        Image image = null;
        try {
            image = reader.acquireLatestImage();
            if (image == null || finished || decoding)
                return;
            long now = System.currentTimeMillis();
            if (now - lastDecodeAt < DECODE_INTERVAL_MS)
                return;
            lastDecodeAt = now;
            decoding = true;
            int width = image.getWidth();
            int height = image.getHeight();
            byte[] luma = extractLuma(image, width, height);
            if (luma == null)
                return;
            int displayDegrees = currentDisplayDegrees();
            int preferred = (sensorOrientation - displayDegrees + 360) % 360;
            // QR finder patterns are rotationally symmetric, but trying all
            // four right-angle rotations removes any sensor/HAL orientation
            // ambiguity (and makes scanning work even when the phone is held
            // sideways relative to the locked scanner UI).
            int[] rotations = {
                preferred,
                (preferred + 180) % 360,
                (preferred + 90) % 360,
                (preferred + 270) % 360
            };
            for (int rotation : rotations) {
                if (finished)
                    break;
                int outWidth = width;
                int outHeight = height;
                if (rotation == 90 || rotation == 270) {
                    outWidth = height;
                    outHeight = width;
                }
                byte[] rotated = rotateLuma(luma, width, height, rotation);
                if (decodeFrame(rotated, outWidth, outHeight))
                    break;
            }
        } catch (Exception exc) {
            Log.w(TAG, "QR frame error", exc);
        } finally {
            if (image != null)
                image.close();
            decoding = false;
        }
    }

    private int currentDisplayDegrees() {
        int rotation = getWindowManager().getDefaultDisplay().getRotation();
        if (rotation == Surface.ROTATION_90)
            return 90;
        if (rotation == Surface.ROTATION_180)
            return 180;
        if (rotation == Surface.ROTATION_270)
            return 270;
        return 0;
    }

    private static byte[] extractLuma(Image image, int width, int height) {
        Image.Plane plane = image.getPlanes()[0];
        ByteBuffer buffer = plane.getBuffer();
        int rowStride = plane.getRowStride();
        int pixelStride = plane.getPixelStride();
        byte[] out = new byte[width * height];
        if (pixelStride == 1) {
            for (int y = 0; y < height; y++) {
                int start = y * rowStride;
                if (start + width > buffer.limit())
                    return null;
                buffer.position(start);
                buffer.get(out, y * width, width);
            }
        } else {
            for (int y = 0; y < height; y++) {
                int rowStart = y * rowStride;
                for (int x = 0; x < width; x++) {
                    int index = rowStart + x * pixelStride;
                    if (index >= buffer.limit())
                        return null;
                    out[y * width + x] = buffer.get(index);
                }
            }
        }
        return out;
    }

    private static byte[] rotateLuma(byte[] src, int w, int h, int degrees) {
        int normalized = ((degrees % 360) + 360) % 360;
        if (normalized == 0)
            return src;
        byte[] out = new byte[w * h];
        if (normalized == 180) {
            for (int y = 0; y < h; y++)
                for (int x = 0; x < w; x++)
                    out[(h - 1 - y) * w + (w - 1 - x)] = src[y * w + x];
        } else if (normalized == 90) {
            for (int y = 0; y < h; y++)
                for (int x = 0; x < w; x++)
                    out[x * h + (h - 1 - y)] = src[y * w + x];
        } else {
            for (int y = 0; y < h; y++)
                for (int x = 0; x < w; x++)
                    out[(w - 1 - x) * h + y] = src[y * w + x];
        }
        return out;
    }

    private boolean decodeFrame(byte[] luma, int width, int height) {
        if (finished)
            return false;
        PlanarYUVLuminanceSource source = new PlanarYUVLuminanceSource(
                luma, width, height, 0, 0, width, height, false);
        BinaryBitmap bitmap = new BinaryBitmap(new HybridBinarizer(source));
        Map<DecodeHintType, Object> hints = new EnumMap<>(DecodeHintType.class);
        hints.put(DecodeHintType.TRY_HARDER, Boolean.TRUE);
        hints.put(DecodeHintType.POSSIBLE_FORMATS,
                Collections.singletonList(BarcodeFormat.QR_CODE));
        String text = null;
        try {
            text = reader.decode(bitmap, hints).getText();
        } catch (NotFoundException ignored) {
            return false;
        } catch (ReaderException | RuntimeException exc) {
            return false;
        } finally {
            reader.reset();
        }
        if (text == null || text.trim().isEmpty())
            return false;
        final String payload = text.trim();
        if (!matchesPurpose(payload)) {
            setStatusText(purpose.equals("pair")
                    ? "Not a Peeria device pairing QR code — keep scanning"
                    : "Not a Peeria contact QR code — keep scanning");
            return false;
        }
        finishWithPayload(payload);
        return true;
    }

    private boolean matchesPurpose(String text) {
        final boolean contact = text.matches("^[0-9a-fA-F]{64}$") ||
                text.regionMatches(true, 0, "peeria://contact/", 0,
                        "peeria://contact/".length());
        final boolean pair = text.regionMatches(true, 0, "peeria-pair:", 0,
                "peeria-pair:".length());
        if (purpose.equals("contact"))
            return contact;
        if (purpose.equals("pair"))
            return pair;
        return contact || pair;
    }

    private void setStatusText(String message) {
        if (message == null || message.equals(lastStatus))
            return;
        lastStatus = message;
        runOnUiThread(() -> {
            if (!finished && statusView != null)
                statusView.setText(message);
        });
    }

    private void finishWithPayload(String payload) {
        if (finished)
            return;
        finished = true;
        runOnUiThread(() -> {
            Intent result = new Intent();
            result.putExtra(EXTRA_PAYLOAD, payload);
            setResult(RESULT_OK, result);
            finish();
        });
    }

    private void finishWithError(String message) {
        if (finished)
            return;
        finished = true;
        runOnUiThread(() -> {
            Intent result = new Intent();
            result.putExtra(EXTRA_ERROR, message == null ? "QR scan failed" : message);
            setResult(RESULT_CANCELED, result);
            finish();
        });
    }

    private void closeSessionOnly() {
        if (captureSession != null) {
            try {
                captureSession.close();
            } catch (Exception ignored) {
                // Camera session already closed.
            }
            captureSession = null;
        }
    }

    private void closeCamera() {
        closeSessionOnly();
        if (cameraDevice != null) {
            try {
                cameraDevice.close();
            } catch (Exception ignored) {
                // Camera already closed.
            }
            cameraDevice = null;
        }
        if (imageReader != null) {
            try {
                imageReader.close();
            } catch (Exception ignored) {
                // Image reader already closed.
            }
            imageReader = null;
        }
        cameraOpening = false;
    }

    /** Draws a subtle square scanning guide over the camera preview. */
    private static final class QrFrameOverlay extends View {
        private final android.graphics.Paint paint = new android.graphics.Paint(
                android.graphics.Paint.ANTI_ALIAS_FLAG);

        QrFrameOverlay(Context context) {
            super(context);
            paint.setColor(Color.rgb(45, 212, 191));
            paint.setStyle(android.graphics.Paint.Style.STROKE);
            paint.setStrokeWidth(5f);
        }

        @Override
        protected void onDraw(android.graphics.Canvas canvas) {
            super.onDraw(canvas);
            int size = Math.min(getWidth(), getHeight()) * 6 / 10;
            float left = (getWidth() - size) / 2f;
            float top = (getHeight() - size) / 2f;
            float corner = size * 0.12f;
            float right = left + size;
            float bottom = top + size;
            canvas.drawLine(left, top + corner, left, top, paint);
            canvas.drawLine(left, top, left + corner, top, paint);
            canvas.drawLine(right - corner, top, right, top, paint);
            canvas.drawLine(right, top, right, top + corner, paint);
            canvas.drawLine(right, bottom - corner, right, bottom, paint);
            canvas.drawLine(right, bottom, right - corner, bottom, paint);
            canvas.drawLine(left + corner, bottom, left, bottom, paint);
            canvas.drawLine(left, bottom, left, bottom - corner, paint);
        }
    }
}
