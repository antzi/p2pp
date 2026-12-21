package org.peeria.app;

import android.content.Context;
import android.security.keystore.KeyGenParameterSpec;
import android.security.keystore.KeyProperties;

import java.io.ByteArrayOutputStream;
import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.security.KeyStore;

import javax.crypto.Cipher;
import javax.crypto.KeyGenerator;
import javax.crypto.SecretKey;
import javax.crypto.spec.GCMParameterSpec;

/**
 * Android Keystore-backed storage for identity/root/device Ed25519 seeds.
 * Seeds are encrypted with an AES-256-GCM key that never leaves the Android
 * Keystore; only a versioned encrypted blob is written under the app's files
 * directory.
 */
public final class PeeriaSeedStore {
    private static final String KEYSTORE = "AndroidKeyStore";
    private static final String KEY_ALIAS = "peeria.identity.seed.v1";
    private static final byte[] MAGIC = new byte[]{'P', 'S', 'V', '1'};
    private static final int IV_BYTES = 12;
    private static final int TAG_BITS = 128;

    private PeeriaSeedStore() {}

    private static synchronized SecretKey getOrCreateKey() throws Exception {
        KeyStore keyStore = KeyStore.getInstance(KEYSTORE);
        keyStore.load(null);
        if (keyStore.containsAlias(KEY_ALIAS)) {
            KeyStore.Entry entry = keyStore.getEntry(KEY_ALIAS, null);
            if (entry instanceof KeyStore.SecretKeyEntry) {
                SecretKey key = ((KeyStore.SecretKeyEntry) entry).getSecretKey();
                if (key != null)
                    return key;
            }
            keyStore.deleteEntry(KEY_ALIAS);
        }
        KeyGenerator generator = KeyGenerator.getInstance(
                KeyProperties.KEY_ALGORITHM_AES, KEYSTORE);
        KeyGenParameterSpec spec = new KeyGenParameterSpec.Builder(
                KEY_ALIAS,
                KeyProperties.PURPOSE_ENCRYPT | KeyProperties.PURPOSE_DECRYPT)
                .setBlockModes(KeyProperties.BLOCK_MODE_GCM)
                .setEncryptionPaddings(KeyProperties.ENCRYPTION_PADDING_NONE)
                .setKeySize(256)
                .setUserAuthenticationRequired(false)
                .build();
        generator.init(spec);
        return generator.generateKey();
    }

    private static File seedFile(Context context, String name) {
        if (name == null || name.isEmpty() ||
                name.contains("/") || name.contains("\\") ||
                name.contains(".."))
            throw new IllegalArgumentException("invalid seed name");
        return new File(context.getFilesDir(), name + ".enc");
    }

    /** Returns the 32-byte seed, or null when no encrypted seed exists yet. */
    public static byte[] loadSeed(Context context, String name) {
        if (context == null)
            throw new IllegalArgumentException("context is null");
        File file = seedFile(context, name);
        if (!file.exists())
            return null;
        try (DataInputStream input = new DataInputStream(
                new FileInputStream(file))) {
            byte[] magic = new byte[MAGIC.length];
            input.readFully(magic);
            for (int i = 0; i < MAGIC.length; i++) {
                if (magic[i] != MAGIC[i])
                    throw new IOException("unsupported seed file format");
            }
            int ivLen = input.readUnsignedByte();
            if (ivLen <= 0 || ivLen > 32)
                throw new IOException("invalid seed IV length");
            byte[] iv = new byte[ivLen];
            input.readFully(iv);
            ByteArrayOutputStream cipherBytes = new ByteArrayOutputStream();
            byte[] buffer = new byte[128];
            int read;
            while ((read = input.read(buffer)) > 0)
                cipherBytes.write(buffer, 0, read);
            byte[] ciphertext = cipherBytes.toByteArray();
            if (ciphertext.length < TAG_BITS / 8)
                throw new IOException("truncated encrypted seed");
            Cipher cipher = Cipher.getInstance("AES/GCM/NoPadding");
            cipher.init(Cipher.DECRYPT_MODE, getOrCreateKey(),
                    new GCMParameterSpec(TAG_BITS, iv));
            byte[] plain = cipher.doFinal(ciphertext);
            if (plain.length != 32)
                throw new IOException("seed has invalid length");
            return plain;
        } catch (Exception exc) {
            throw new IllegalStateException("Could not decrypt " + name, exc);
        }
    }

    /** Encrypts and atomically persists a 32-byte seed. */
    public static void saveSeed(Context context, String name, byte[] seed) {
        if (context == null)
            throw new IllegalArgumentException("context is null");
        if (seed == null || seed.length != 32)
            throw new IllegalArgumentException("seed must be 32 bytes");
        File file = seedFile(context, name);
        File tmp = new File(file.getParentFile(), file.getName() + ".tmp");
        try {
            Cipher cipher = Cipher.getInstance("AES/GCM/NoPadding");
            cipher.init(Cipher.ENCRYPT_MODE, getOrCreateKey());
            byte[] iv = cipher.getIV();
            if (iv == null || iv.length == 0 || iv.length > 32)
                iv = new byte[IV_BYTES];
            byte[] ciphertext = cipher.doFinal(seed);
            ByteArrayOutputStream bytes = new ByteArrayOutputStream();
            DataOutputStream output = new DataOutputStream(bytes);
            output.write(MAGIC);
            output.writeByte(iv.length);
            output.write(iv);
            output.write(ciphertext);
            output.flush();
            byte[] blob = bytes.toByteArray();
            File parent = file.getParentFile();
            if (parent != null && !parent.exists() && !parent.mkdirs())
                throw new IOException("could not create files directory");
            try (FileOutputStream out = new FileOutputStream(tmp)) {
                out.write(blob);
                out.getFD().sync();
            }
            if (!tmp.renameTo(file)) {
                //noinspection ResultOfMethodCallIgnored
                file.delete();
                if (!tmp.renameTo(file))
                    throw new IOException("could not replace seed file");
            }
        } catch (Exception exc) {
            //noinspection ResultOfMethodCallIgnored
            tmp.delete();
            throw new IllegalStateException("Could not store " + name, exc);
        }
    }

    /** True when the Keystore-backed seed file exists. */
    public static boolean hasSeed(Context context, String name) {
        return context != null && seedFile(context, name).exists();
    }
}
