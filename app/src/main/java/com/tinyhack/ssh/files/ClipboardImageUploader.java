package com.tinyhack.ssh.files;

import android.content.Context;
import android.net.Uri;

import com.tinyhack.ssh.model.ConnectionProfile;
import com.tinyhack.ssh.service.TerminalService;
import com.tinyhack.ssh.ssh.SshTarget;

import java.io.IOException;
import java.io.InputStream;
import java.util.Locale;
import java.util.UUID;

/** Uploads a user-pasted image to the SSH user's home directory. Call on a worker thread. */
public final class ClipboardImageUploader {
    private static final long MAX_IMAGE_BYTES = 20L * 1024L * 1024L;

    private ClipboardImageUploader() {}

    public static String upload(Context context, TerminalService service, ConnectionProfile profile,
                                Uri uri, String mimeType) throws IOException {
        if (profile.getType() != ConnectionProfile.Type.SSH || !profile.isImagePasteUploadEnabled()) {
            throw new IOException("Image paste is not enabled for this SSH profile");
        }
        SshTarget target = service.buildSshTarget(profile, true);
        if (target.error != null) throw new IOException(target.error);
        if (target.destination == null) throw new IOException("SSH profile has no host");

        try (RemoteConnection connection = new RemoteConnection(target, service.sshControlDir(),
                service.sshProcessEnvironment(target.envp))) {
            if (!connection.isMasterAlive()) {
                String error = connection.tryStartMasterSilently();
                if (error != null) {
                    throw new IOException("SSH login needed. Open Browse server and log in, then paste again. " + error);
                }
            }
            SftpClient sftp = connection.openSftp();
            String home = sftp.realpath(".");
            String path = RemoteConnection.join(home, "tinyhack-paste-" + UUID.randomUUID()
                    + extension(mimeType));
            try (InputStream image = context.getContentResolver().openInputStream(uri)) {
                if (image == null) throw new IOException("Cannot read clipboard image");
                sftp.upload(path, image, MAX_IMAGE_BYTES);
            }
            return path;
        }
    }

    private static String extension(String mimeType) throws IOException {
        if (mimeType == null) throw new IOException("Clipboard image type is unknown");
        switch (mimeType.toLowerCase(Locale.ROOT)) {
            case "image/png": return ".png";
            case "image/jpeg": return ".jpg";
            case "image/webp": return ".webp";
            case "image/gif": return ".gif";
            case "image/bmp": return ".bmp";
            case "image/heic": return ".heic";
            case "image/heif": return ".heif";
            case "image/avif": return ".avif";
            case "image/tiff": return ".tiff";
            default: throw new IOException("Unsupported clipboard image type: " + mimeType);
        }
    }
}
