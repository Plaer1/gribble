package org.gribble.renderercheck;

import android.content.Context;
import android.content.res.AssetFileDescriptor;
import android.system.Os;
import android.util.Log;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileNotFoundException;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.channels.FileChannel;
import java.nio.file.Files;
import java.security.MessageDigest;
import java.util.function.BooleanSupplier;

/** Immutable optional desktop artwork, validated by stage-kitchen.py before signing. */
public final class KitchenPack {
    static final String PATH = "share/Lagom/ladybird/about-pages/newtab/emoji-assets/notomoji.pack";
    private static KitchenPack instance;
    private static boolean checked;
    private final ByteBuffer bytes;
    private final int count;
    private final String digest;

    public static synchronized KitchenPack get(Context context) {
        if (!checked) {
            try {
                instance = new KitchenPack(context);
            } catch (FileNotFoundException missing) {
                // Default APK uses the smaller embedded set.
            } catch (IOException error) {
                Log.w("KitchenPack", "Falling back to bundled sprites", error);
            }
            checked = true;
        }
        return instance;
    }

    private KitchenPack(Context context) throws IOException {
        try (AssetFileDescriptor asset = context.getAssets().openFd("kitchen.pack");
             FileInputStream file = new FileInputStream(asset.getFileDescriptor());
             InputStream hash = context.getAssets().open("kitchen.sha256")) {
            bytes = file.getChannel().map(FileChannel.MapMode.READ_ONLY, asset.getStartOffset(),
                    asset.getLength()).order(ByteOrder.LITTLE_ENDIAN);
            count = bytes.getInt(8);
            digest = new String(hash.readAllBytes(), java.nio.charset.StandardCharsets.US_ASCII);
        }
    }

    public int size() { return count; }

    public byte[] image(long seed) {
        if (seed < 0 || seed > 0xffffffffL) throw new IllegalArgumentException("Invalid sprite seed");
        int index = (int)(seed % count);
        int start = index == 0 ? 0 : bytes.getInt(8 + 4 * index);
        int end = bytes.getInt(12 + 4 * index);
        byte[] data = new byte[end - start];
        ByteBuffer view = bytes.duplicate();
        view.position(12 + count * 4 + start);
        view.get(data);
        return data;
    }

    // Native Gribble expects a filesystem resource in each transient renderer home.
    // Never write through a previous link. Atomically replace the extracted fallback.
    public synchronized void install(Context context, File home, BooleanSupplier cancelled) throws InterruptedException {
        File cache = new File(context.getCacheDir(), "kitchen-" + digest + ".pack");
        File partial = new File(context.getCacheDir(), "kitchen.tmp");
        File target = new File(home, PATH);
        File link = new File(target.getParentFile(), "kitchen.link");
        try {
            if (cache.length() != bytes.capacity()) {
                MessageDigest check = MessageDigest.getInstance("SHA-256");
                try (FileOutputStream output = new FileOutputStream(partial)) {
                    ByteBuffer data = bytes.duplicate();
                    byte[] buffer = new byte[131072];
                    while (data.hasRemaining()) {
                        if (cancelled.getAsBoolean()) throw new InterruptedException();
                        int size = Math.min(buffer.length, data.remaining());
                        data.get(buffer, 0, size);
                        check.update(buffer, 0, size);
                        output.write(buffer, 0, size);
                    }
                }
                if (!new java.math.BigInteger(digest, 16).equals(new java.math.BigInteger(1, check.digest())))
                    throw new IOException("Kitchen pack digest mismatch");
                Os.rename(partial.getPath(), cache.getPath());
            }
            Files.deleteIfExists(link.toPath());
            Os.symlink(cache.getPath(), link.getPath());
            Os.rename(link.getPath(), target.getPath());
        } catch (InterruptedException e) {
            throw e;
        } catch (Exception e) {
            Log.w("KitchenPack", "Keeping the small native sprite set", e);
        } finally {
            partial.delete();
            link.delete();
        }
    }
}
