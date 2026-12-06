package com.tinyhack.ssh.service;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.os.Binder;
import android.os.Build;
import android.os.IBinder;
import com.tinyhack.ssh.util.SafeLog;

import androidx.annotation.Nullable;
import androidx.core.app.NotificationCompat;

import com.tinyhack.ssh.MainActivity;
import com.tinyhack.ssh.R;
import com.tinyhack.ssh.model.ConnectionProfile;
import com.tinyhack.ssh.session.TerminalSession;
import com.tinyhack.ssh.ssh.SshAgentManager;
import com.tinyhack.ssh.ssh.SshKeyManager;
import com.tinyhack.ssh.ssh.SshTarget;

import java.io.File;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.CopyOnWriteArrayList;

public class TerminalService extends Service {
    private static final String TAG = "TerminalService";
    private static final String CHANNEL_ID = "tinyhack_sessions_channel";
    private static final int NOTIFICATION_ID = 1337;
    private static final String PREFS_NAME = "tinyhack_ssh_prefs";
    private static final String KEY_HTTP_DEBUG_ENABLED = "http_debug_enabled";
    private static final String KEY_STORAGE_ACCESS_ENABLED = "storage_access_enabled";
    private static final String KEY_STAY_CONNECTED_ENABLED = "stay_connected";
    /** Primary external storage root the ~/storage symlink points to. */
    public static final String STORAGE_TARGET = "/storage/emulated/0";
    public static final String ACTION_EXIT = "com.tinyhack.ssh.action.EXIT";

    public interface SessionsListener {
        void onSessionsChanged();
        void onCurrentSessionChanged(TerminalSession session, int index);
    }

    public class TerminalBinder extends Binder {
        public TerminalService getService() {
            return TerminalService.this;
        }
    }

    private final IBinder binder = new TerminalBinder();
    private final List<TerminalSession> sessions = new ArrayList<>();
    private int currentSessionIndex = -1;
    private com.tinyhack.ssh.debug.DebugHttpServer debugHttpServer;
    private com.tinyhack.ssh.util.KittyNotificationManager kittyNotifications;
    private volatile boolean terminalUiVisible;
    private volatile boolean terminalUiFocused;

    public void setTerminalUiState(boolean visible, boolean focused) {
        terminalUiVisible = visible;
        terminalUiFocused = focused;
    }

    public boolean isTerminalVisible(TerminalSession session) {
        return terminalUiVisible && getCurrentSession() == session;
    }

    public boolean isTerminalFocused(TerminalSession session) {
        return isTerminalVisible(session) && terminalUiFocused;
    }

    public com.tinyhack.ssh.util.KittyNotificationManager getKittyNotifications() { return kittyNotifications; }
    private final CopyOnWriteArrayList<SessionsListener> sessionsListeners = new CopyOnWriteArrayList<>();

    @Override
    public void onCreate() {
        super.onCreate();
        com.tinyhack.ssh.util.DesktopNotificationHelper.init(this);
        kittyNotifications = new com.tinyhack.ssh.util.KittyNotificationManager(this);
        createNotificationChannel();
        com.tinyhack.ssh.util.BootstrapInstaller.installIfNeeded(this);
        // Development automation must not be reachable in any release build,
        // even if an old preference is restored during a local upgrade.
        if (com.tinyhack.ssh.BuildConfig.DEBUG) {
            debugHttpServer = new com.tinyhack.ssh.debug.DebugHttpServer(this, 8080);
            if (isDebugServerEnabled()) debugHttpServer.start();
        } else {
            prefs().edit().putBoolean(KEY_HTTP_DEBUG_ENABLED, false).apply();
        }
        // Re-establish ~/storage if storage access was previously enabled
        if (com.tinyhack.ssh.BuildConfig.STORAGE_ACCESS_AVAILABLE && isStorageAccessEnabled()) {
            if (hasManageStoragePermission()) {
                String warning = setupStorageSymlink();
                if (warning != null) SafeLog.w(TAG, warning);
            } else {
                SafeLog.w(TAG, "Storage access enabled but MANAGE_EXTERNAL_STORAGE not granted");
            }
        } else if (!com.tinyhack.ssh.BuildConfig.STORAGE_ACCESS_AVAILABLE) {
            prefs().edit().putBoolean(KEY_STORAGE_ACCESS_ENABLED, false).apply();
            removeStorageSymlink();
        }
        // Auto-start SSH agent if enabled
        try {
            com.tinyhack.ssh.ssh.SshAgentManager agent = com.tinyhack.ssh.ssh.SshAgentManager.getInstance(this);
            if (agent.isAutoStart()) {
                // Start in background to avoid blocking main thread
                new Thread(() -> {
                    try { agent.ensureAgentRunning(); } catch (Exception ignored) {}
                }, "SshAgentAutoStart").start();
            }
        } catch (Exception e) {
            SafeLog.w(TAG, "Failed to auto-start ssh-agent", e);
        }
    }

    private void createNotificationChannel() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            NotificationChannel channel = new NotificationChannel(
                CHANNEL_ID,
                "Tinyhack SSH Terminal Sessions",
                NotificationManager.IMPORTANCE_LOW
            );
            channel.setDescription("Shows active terminal session status");
            NotificationManager manager = getSystemService(NotificationManager.class);
            if (manager != null) {
                manager.createNotificationChannel(channel);
            }
        }
    }

    public Notification createNotification() {
        Intent notificationIntent = new Intent(this, MainActivity.class);
        notificationIntent.addFlags(
            Intent.FLAG_ACTIVITY_NEW_TASK
            | Intent.FLAG_ACTIVITY_CLEAR_TOP
            | Intent.FLAG_ACTIVITY_SINGLE_TOP);
        PendingIntent pendingIntent = PendingIntent.getActivity(
            this,
            0,
            notificationIntent,
            PendingIntent.FLAG_IMMUTABLE | PendingIntent.FLAG_UPDATE_CURRENT
        );

        // The service is non-exported. Keep the privileged Exit operation out
        // of the exported launcher activity by granting only this PendingIntent.
        Intent exitIntent = new Intent(this, TerminalService.class);
        exitIntent.setAction(ACTION_EXIT);
        PendingIntent exitPendingIntent = PendingIntent.getService(
            this,
            1,
            exitIntent,
            PendingIntent.FLAG_IMMUTABLE | PendingIntent.FLAG_UPDATE_CURRENT
        );

        int count = sessions.size();
        String text = count == 1 ? "1 active terminal session" : count + " active terminal sessions";
        String title = "Tinyhack SSH";
        TerminalSession cur = getCurrentSession();
        if (cur != null) {
            String curTitle = cur.getDisplayTitle();
            if (curTitle != null && !curTitle.isEmpty()) {
                title = curTitle;
            }
        }

        return new NotificationCompat.Builder(this, CHANNEL_ID)
            .setContentTitle(title)
            .setContentText(text)
            .setSmallIcon(R.drawable.ic_notification)
            .setContentIntent(pendingIntent)
            .setOngoing(true)
            .setPriority(NotificationCompat.PRIORITY_LOW)
            .addAction(new NotificationCompat.Action.Builder(0, "Exit", exitPendingIntent).build())
            .build();
    }

    private void updateNotification() {
        if (sessions.isEmpty()) return;
        if (!isStayConnectedEnabled()) {
            stopForegroundIfNeeded();
            return;
        }
        startForegroundIfNeeded();
    }

    public void addSessionsListener(SessionsListener l) {
        if (l != null) sessionsListeners.addIfAbsent(l);
    }

    public void removeSessionsListener(SessionsListener l) {
        sessionsListeners.remove(l);
    }

    private void notifySessionsChanged() {
        updateNotification();
        for (SessionsListener l : sessionsListeners) {
            try { l.onSessionsChanged(); } catch (Exception ignored) {}
        }
    }

    private void notifyCurrentChanged() {
        TerminalSession cur = getCurrentSession();
        int idx = currentSessionIndex;
        for (SessionsListener l : sessionsListeners) {
            try { l.onCurrentSessionChanged(cur, idx); } catch (Exception ignored) {}
        }
        updateNotification();
    }

    public synchronized TerminalSession createSession(String cmd, String cwd, String[] argv, String[] envp) {
        return createSessionInternal(cmd, cwd, argv, envp, null, null);
    }

    public synchronized TerminalSession createSessionWithProfile(String cmd, String cwd, String[] argv, String[] envp, String profileId, String sessionName) {
        return createSessionInternal(cmd, cwd, argv, envp, profileId, sessionName);
    }

    public com.tinyhack.ssh.ssh.SshAgentManager getSshAgentManager() {
        return com.tinyhack.ssh.ssh.SshAgentManager.getInstance(this);
    }

    private android.content.SharedPreferences prefs() {
        return getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE);
    }

    /** HTTP debug server is opt-in; disabled by default. */
    public boolean isDebugServerEnabled() {
        return com.tinyhack.ssh.BuildConfig.DEBUG
                && prefs().getBoolean(KEY_HTTP_DEBUG_ENABLED, false);
    }

    public boolean isDebugServerRunning() {
        return debugHttpServer != null && debugHttpServer.isRunning();
    }

    public void setDebugServerEnabled(boolean enabled) {
        boolean allowed = enabled && com.tinyhack.ssh.BuildConfig.DEBUG;
        prefs().edit().putBoolean(KEY_HTTP_DEBUG_ENABLED, allowed).apply();
        if (debugHttpServer == null) return;
        if (allowed) {
            debugHttpServer.start();
        } else {
            debugHttpServer.stop();
        }
    }

    /** Storage access (rsync of phone files) is opt-in; disabled by default. */
    public boolean isStorageAccessEnabled() {
        return com.tinyhack.ssh.BuildConfig.STORAGE_ACCESS_AVAILABLE
                && prefs().getBoolean(KEY_STORAGE_ACCESS_ENABLED, false);
    }

    public void setStorageAccessEnabled(boolean enabled) {
        boolean allowed = enabled && com.tinyhack.ssh.BuildConfig.STORAGE_ACCESS_AVAILABLE;
        prefs().edit().putBoolean(KEY_STORAGE_ACCESS_ENABLED, allowed).apply();
    }

    /**
     * Stay connected: keep sessions alive in the background via the persistent
     * (foreground-service) notification. Default: on.
     */
    public boolean isStayConnectedEnabled() {
        return prefs().getBoolean(KEY_STAY_CONNECTED_ENABLED, true);
    }

    public void setStayConnectedEnabled(boolean enabled) {
        prefs().edit().putBoolean(KEY_STAY_CONNECTED_ENABLED, enabled).apply();
        if (enabled) {
            if (!sessions.isEmpty()) startForegroundIfNeeded();
        } else {
            stopForegroundIfNeeded();
        }
    }

    /** Promote the service to foreground (persistent notification) if "stay connected" is on. */
    private void startForegroundIfNeeded() {
        if (!isStayConnectedEnabled()) return;
        try {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.UPSIDE_DOWN_CAKE) {
                startForeground(NOTIFICATION_ID, createNotification(), ServiceInfo.FOREGROUND_SERVICE_TYPE_SPECIAL_USE);
            } else {
                startForeground(NOTIFICATION_ID, createNotification());
            }
        } catch (Exception e) {
            SafeLog.w(TAG, "startForeground error", e);
        }
    }

    /** Remove the persistent notification if "stay connected" is off. */
    private void stopForegroundIfNeeded() {
        if (isStayConnectedEnabled()) return;
        try {
            stopForeground(STOP_FOREGROUND_REMOVE);
        } catch (Exception ignored) {}
    }

    /** Re-post the persistent notification (e.g. after notification permission is granted). */
    public void refreshForegroundNotification() {
        if (sessions.isEmpty()) return;
        startForegroundIfNeeded();
    }

    public boolean hasManageStoragePermission() {
        return com.tinyhack.ssh.BuildConfig.STORAGE_ACCESS_AVAILABLE
                && (Build.VERSION.SDK_INT < Build.VERSION_CODES.R
                || android.os.Environment.isExternalStorageManager());
    }

    /**
     * Create (or fix) the ~/storage symlink to the shared storage root.
     * Returns null on success (including "already correct"), or a user-facing
     * warning/error message. Never touches ~/storage if it exists as a real file/dir.
     */
    public String setupStorageSymlink() {
        if (!com.tinyhack.ssh.BuildConfig.STORAGE_ACCESS_AVAILABLE) {
            return "Storage Access is not included in this distribution";
        }
        java.nio.file.Path link = new java.io.File(getFilesDir(), "home/storage").toPath();
        try {
            if (java.nio.file.Files.isSymbolicLink(link)) {
                String cur = java.nio.file.Files.readSymbolicLink(link).toString();
                if (cur.equals(STORAGE_TARGET)) return null; // already correct
                java.nio.file.Files.delete(link);            // stale link: recreate
            } else if (java.nio.file.Files.exists(link)) {
                // Real file/directory: do not touch, warn the user
                return "~/storage already exists and is not a symbolic link; it was left untouched";
            }
            java.io.File parent = link.getParent().toFile();
            if (!parent.exists()) parent.mkdirs();
            android.system.Os.symlink(STORAGE_TARGET, link.toString());
            return null;
        } catch (Exception e) {
            SafeLog.w(TAG, "setupStorageSymlink failed", e);
            return "Failed to create ~/storage symlink: " + e.getMessage();
        }
    }

    /** Remove ~/storage only if it is still our symlink (never touches real files). */
    public void removeStorageSymlink() {
        java.nio.file.Path link = new java.io.File(getFilesDir(), "home/storage").toPath();
        try {
            if (java.nio.file.Files.isSymbolicLink(link)
                    && STORAGE_TARGET.equals(java.nio.file.Files.readSymbolicLink(link).toString())) {
                java.nio.file.Files.delete(link);
            }
        } catch (Exception ignored) {}
    }

    private String[] injectAgentEnv(String[] envp) {
        try {
            com.tinyhack.ssh.ssh.SshAgentManager agent = com.tinyhack.ssh.ssh.SshAgentManager.getInstance(this);
            if (agent.isAgentRunning()) {
                String agentEnv = agent.getAgentEnv();
                if (envp == null) return new String[]{agentEnv};
                // Avoid duplicate
                for (String e : envp) if (e.startsWith("SSH_AUTH_SOCK=")) return envp;
                String[] out = new String[envp.length + 1];
                System.arraycopy(envp, 0, out, 0, envp.length);
                out[envp.length] = agentEnv;
                return out;
            }
        } catch (Exception ignored) {}
        return envp;
    }

    private synchronized TerminalSession createSessionInternal(String cmd, String cwd, String[] argv, String[] envp, String profileId, String sessionName) {
        return createSessionInternal(cmd, cwd, argv, envp, profileId, sessionName, false, false, false);
    }

    private synchronized TerminalSession createSessionInternal(String cmd, String cwd, String[] argv, String[] envp,
            String profileId, String sessionName, boolean kittyGraphicsEnabled, boolean osc52ClipboardEnabled, boolean notificationsEnabled) {
        // Inject SSH agent env if running
        envp = injectAgentEnv(envp);
        String homeDir = getFilesDir().getAbsolutePath() + "/home";
        java.io.File home = new java.io.File(homeDir);
        if (!home.exists()) {
            home.mkdirs();
        }

        String workDir = (cwd != null) ? cwd : homeDir;
        java.io.File bashBin = new java.io.File(getApplicationInfo().nativeLibraryDir, "libbash.so");
        String command = cmd;
        String[] arguments = argv;
        if (command == null) {
            if (bashBin.exists()) {
                command = bashBin.getAbsolutePath();
                if (arguments == null) {
                    arguments = new String[]{"bash", "-l"};
                }
            } else {
                command = "/system/bin/sh";
            }
        }

        TerminalSession session = new TerminalSession(getFilesDir().getAbsolutePath(), command, workDir, arguments, envp, 24, 80, 10, 20,
                profileId, sessionName, kittyGraphicsEnabled, osc52ClipboardEnabled, notificationsEnabled, kittyNotifications);
        sessions.add(session);
        currentSessionIndex = sessions.size() - 1;

        try {
            startForegroundIfNeeded();
        } catch (Exception e) {
            SafeLog.w(TAG, "startForeground error", e);
        }

        notifySessionsChanged();
        notifyCurrentChanged();
        return session;
    }

    public synchronized TerminalSession createSessionForProfile(ConnectionProfile profile) {
        if (profile == null) return createSession(null, null, null, null);
        String homeDir = getFilesDir().getAbsolutePath() + "/home";
        String workDir;
        String cmd = null;
        String[] argv = null;
        String[] envp = null;
        String profileId = profile.getId();
        String sessionName = profile.getName();

        if (profile.getType() == ConnectionProfile.Type.SSH
                || profile.getType() == ConnectionProfile.Type.MOSH) {
            boolean isMosh = profile.getType() == ConnectionProfile.Type.MOSH;
            if (isMosh && profile.isCloudflaredEnabled()) {
                File busybox = new File(getApplicationInfo().nativeLibraryDir, "libbusybox.so");
                String shBin = busybox.exists() ? busybox.getAbsolutePath() : "sh";
                return createSessionInternal(shBin, homeDir, new String[]{"sh", "-c",
                        "printf '%s\\n\\n' 'Cannot connect: Cloudflare Access is supported for SSH profiles only because Mosh requires a direct UDP path.'; exec sh"},
                        null, profileId, sessionName);
            }
            String rawHost = profile.getHost() != null ? profile.getHost().trim() : "";
            if (!rawHost.isEmpty() && !ConnectionProfile.isValidHost(rawHost)) {
                File busybox = new File(getApplicationInfo().nativeLibraryDir, "libbusybox.so");
                String shBin = busybox.exists() ? busybox.getAbsolutePath() : "sh";
                String msg = "Cannot connect: profile '" + profile.getName() + "' has an invalid host '" + rawHost + "'.";
                return createSessionInternal(shBin, homeDir, new String[]{"sh", "-c",
                        "printf '%s\\n' \"$1\"; printf '%s\\n\\n' 'Host names cannot contain spaces, @, or other special characters.'; exec sh",
                        "sh", msg}, null, profileId, sessionName);
            }
            // Build SSH command
            String sshPath = resolveSshPath();

            if (isMosh) {
                String identityPath = resolveIdentityPath(profile, homeDir);
                // mosh <launcher> [--ssh=ssh -i KEY -o ForwardAgent=no] [--ssh-port=N] [extra mosh args] user@host
                File moshBin = new File(getApplicationInfo().nativeLibraryDir, "libmosh.so");
                if (!moshBin.exists()) {
                    moshBin = new File(getFilesDir(), "usr/bin/mosh");
                }
                cmd = moshBin.exists() ? moshBin.getAbsolutePath() : "mosh";

                java.util.ArrayList<String> args = new java.util.ArrayList<>();
                args.add("mosh");

                StringBuilder sshCmd = new StringBuilder(sshPath);
                sshCmd.append(" -o ForwardAgent=")
                        .append(profile.isAgentForwardingEnabled() ? "yes" : "no");
                if (identityPath != null) {
                    sshCmd.append(" -i ").append(shellQuote(identityPath));
                }
                args.add("--ssh=" + sshCmd);

                if (profile.getPort() != 22 && profile.getPort() > 0) {
                    args.add("--ssh-port=" + profile.getPort());
                }
                // For MOSH profiles sshArgs carries extra mosh args (--predict=always, --port=...)
                String moshArgsStr = profile.getSshArgs();
                if (moshArgsStr != null && !moshArgsStr.trim().isEmpty()) {
                    String[] extra = moshArgsStr.trim().split("\\s+");
                    for (String e : extra) if (!e.isEmpty()) args.add(e);
                }

                String host = profile.getHost() != null ? profile.getHost().trim() : "";
                String user = profile.getUsername() != null ? profile.getUsername().trim() : "";
                if (host.isEmpty()) {
                    return createSessionInternal(null, null, null, null, profileId, sessionName);
                }
                if (!ConnectionProfile.isValidHost(host)) {
                    return createErrorSession("Cannot connect: invalid host '" + host + "'", profileId, sessionName);
                }
                if (!user.isEmpty() && !ConnectionProfile.isValidUsername(user)) {
                    return createErrorSession("Cannot connect: invalid username '" + user + "'", profileId, sessionName);
                }
                args.add("--");
                args.add(user.isEmpty() ? host : user + "@" + host);

                argv = args.toArray(new String[0]);
                workDir = homeDir;
                envp = null;
                return createSessionInternal(cmd, workDir, argv, envp, profileId, sessionName,
                        profile.isKittyGraphicsEnabled(), profile.isOsc52ClipboardEnabled(), profile.isTerminalNotificationsEnabled());
            }

            SshTarget target = buildSshTarget(profile, false);
            if (target.error != null) {
                return createErrorSession("Cannot connect: " + target.error, profileId, sessionName);
            }
            if (target.destination == null) {
                // Fallback to local shell if host empty
                return createSessionInternal(null, null, null, null, profileId, sessionName);
            }
            cmd = sshPath;
            java.util.ArrayList<String> args = new java.util.ArrayList<>();
            args.add("ssh");
            args.addAll(target.options);
            args.add("--");
            args.add(target.destination);
            argv = args.toArray(new String[0]);
            workDir = homeDir;
            // TERM and the base environment are added by native code. These
            // credentials are inherited by ProxyCommand's cloudflared process;
            // OpenSSH does not forward arbitrary variables to the remote host.
            envp = target.envp;
        } else {
            // LOCAL
            String shell = profile.getShell();
            String cwd = profile.getCwd();
            if (cwd != null && !cwd.isEmpty()) {
                File cwdFile = new File(cwd);
                if (cwdFile.isDirectory()) workDir = cwdFile.getAbsolutePath();
                else workDir = homeDir;
            } else {
                workDir = homeDir;
            }
            if (shell != null && !shell.isEmpty()) {
                File shellFile = new File(shell);
                if (shellFile.exists() && shellFile.canExecute()) {
                    cmd = shellFile.getAbsolutePath();
                    argv = new String[]{shellFile.getName(), "-l"};
                } else if (shell.contains("/")) {
                    cmd = shell;
                    argv = null;
                } else {
                    // shell is like "bash" or "fish"
                    File binDir = new File(getFilesDir(), "usr/bin/" + shell);
                    if (binDir.exists()) {
                        cmd = binDir.getAbsolutePath();
                        argv = new String[]{shell, "-l"};
                    } else {
                        File lib = new File(getApplicationInfo().nativeLibraryDir, "lib" + shell + ".so");
                        if (lib.exists()) {
                            cmd = lib.getAbsolutePath();
                            argv = new String[]{shell, "-l"};
                        } else {
                            cmd = null; // fallback to bash
                        }
                    }
                }
            } else {
                cmd = null; // fallback to default bash
            }
            if (profile.getUmlEnvironment() != null && !profile.getUmlEnvironment().isEmpty()) {
                String umlEnvName = profile.getUmlEnvironment();
                if (!com.tinyhack.ssh.uml.UmlEnv.NAME.matcher(umlEnvName).matches()) {
                    return createErrorSession("Cannot start: invalid Linux environment name '" + umlEnvName + "'", profileId, sessionName);
                }
                cmd = new File(getApplicationInfo().nativeLibraryDir, "libbash.so").getAbsolutePath();
                argv = new String[]{"bash", new File(getFilesDir(), "usr/libexec/uml-env").getAbsolutePath(),
                        "start", umlEnvName};
                if (profile.getUmlMemoryMb() > 0) {
                    argv = new String[]{"bash", new File(getFilesDir(), "usr/libexec/uml-env").getAbsolutePath(),
                            "start", umlEnvName, "--memory", profile.getUmlMemoryMb() + "M"};
                }
                workDir = homeDir;
            }
            // Parse env
            if (profile.getEnv() != null && !profile.getEnv().trim().isEmpty()) {
                String[] lines = profile.getEnv().split("\n");
                List<String> envList = new ArrayList<>();
                for (String line : lines) {
                    line = line.trim();
                    if (line.isEmpty() || line.startsWith("#")) continue;
                    if (line.contains("=")) envList.add(line);
                }
                if (!envList.isEmpty()) envp = envList.toArray(new String[0]);
            }
        }

        return createSessionInternal(cmd, workDir, argv, envp, profileId, sessionName,
                profile.isKittyGraphicsEnabled(), profile.isOsc52ClipboardEnabled(), profile.isTerminalNotificationsEnabled());
    }

    /**
     * @param forTransfer true for scp/sftp/rsync: the port is passed as
     *        {@code -o Port=} (scp/sftp use -P), agent forwarding is always
     *        off, and only transfer-safe extra ssh args are kept.
     */
    public SshTarget buildSshTarget(ConnectionProfile profile, boolean forTransfer) {
        SshTarget t = new SshTarget();
        t.sshPath = resolveSshPath();
        String homeDir = getFilesDir().getAbsolutePath() + "/home";
        boolean isMosh = profile.getType() == ConnectionProfile.Type.MOSH;
        String host = profile.getHost() != null ? profile.getHost().trim() : "";
        if (!host.isEmpty() && !ConnectionProfile.isValidHost(host)) {
            t.error = "profile '" + profile.getName() + "' has an invalid host '" + host + "'";
            return t;
        }
        String identityPath = resolveIdentityPath(profile, homeDir);
        if (identityPath != null) {
            t.options.add("-i");
            t.options.add(identityPath);
        }
        if (profile.getPort() != 22 && profile.getPort() > 0) {
            if (forTransfer) {
                t.options.add("-o");
                t.options.add("Port=" + profile.getPort());
            } else {
                t.options.add("-p");
                t.options.add(String.valueOf(profile.getPort()));
            }
        }
        // For MOSH profiles sshArgs carries mosh arguments, not ssh ones.
        String sshArgsStr = isMosh ? null : profile.getSshArgs();
        // Always set an explicit safe value; OpenSSH uses the first value
        // obtained, so extra args cannot silently reverse this profile option.
        t.options.add("-o");
        t.options.add("ForwardAgent=" + (!forTransfer && profile.isAgentForwardingEnabled() ? "yes" : "no"));
        // Cloudflare Access tunnel (cloudflared ProxyCommand)
        if (profile.isCloudflaredEnabled()) {
            String cfHost = profile.getCloudflaredHostname();
            if (cfHost == null || cfHost.trim().isEmpty()) {
                cfHost = host;
            } else {
                cfHost = cfHost.trim();
            }
            if (!cfHost.isEmpty()) {
                String cfHostError = ConnectionProfile.hostValidationError(cfHost, "Cloudflared hostname");
                String destinationError = ConnectionProfile.destinationValidationError(profile.getCloudflaredDestination());
                if (cfHostError != null || destinationError != null) {
                    t.error = cfHostError != null ? cfHostError : destinationError;
                    return t;
                }
                boolean hasProxy = sshArgsStr != null
                        && sshArgsStr.toLowerCase(java.util.Locale.ROOT).contains("proxycommand");
                if (!hasProxy) {
                    String cfPath;
                    File cfNative = new File(getApplicationInfo().nativeLibraryDir, "libcloudflared.so");
                    if (cfNative.exists()) {
                        cfPath = cfNative.getAbsolutePath();
                    } else {
                        cfPath = new File(getFilesDir(), "usr/bin/cloudflared").getAbsolutePath();
                    }
                    String tokenId = profile.getCloudflaredServiceTokenId();
                    String tokenSecret = profile.getCloudflaredServiceTokenSecret();
                    boolean hasTokenId = tokenId != null && !tokenId.trim().isEmpty();
                    boolean hasTokenSecret = tokenSecret != null && !tokenSecret.isEmpty();
                    if (hasTokenId != hasTokenSecret) {
                        t.error = "Cloudflare service token ID and secret must both be set.";
                        return t;
                    }
                    if (hasTokenId) {
                        // cloudflared inherits these from ssh. Supplying the
                        // values in envp keeps them out of both ssh's and
                        // cloudflared's process arguments.
                        t.envp = new String[]{
                                "TUNNEL_SERVICE_TOKEN_ID=" + tokenId.trim(),
                                "TUNNEL_SERVICE_TOKEN_SECRET=" + tokenSecret
                        };
                    }
                    StringBuilder proxy = new StringBuilder();
                    proxy.append(shellQuoteForProxy(cfPath)).append(" access ssh --hostname ")
                            .append(shellQuoteForProxy(cfHost));
                    String dest = profile.getCloudflaredDestination();
                    if (dest != null && !dest.trim().isEmpty()) {
                        proxy.append(" --destination ").append(shellQuoteForProxy(dest.trim()));
                    }
                    t.options.add("-o");
                    t.options.add("ProxyCommand=" + proxy);
                }
            }
        }
        // Extra args split
        if (sshArgsStr != null && !sshArgsStr.trim().isEmpty()) {
            String[] extra = sshArgsStr.trim().split("\\s+");
            if (forTransfer) {
                t.options.addAll(SshTarget.filterTransferSshArgs(extra));
            } else {
                for (String e : extra) if (!e.isEmpty()) t.options.add(e);
            }
        }
        String user = profile.getUsername() != null ? profile.getUsername().trim() : "";
        if (!user.isEmpty() && !ConnectionProfile.isValidUsername(user)) {
            t.error = "profile '" + profile.getName() + "' has an invalid username '" + user + "'";
            return t;
        }
        if (!host.isEmpty()) t.destination = user.isEmpty() ? host : user + "@" + host;
        return t;
    }

    private String resolveSshPath() {
        File sshBin = new File(getApplicationInfo().nativeLibraryDir, "libssh.so");
        if (!sshBin.exists()) {
            sshBin = new File(getFilesDir(), "usr/bin/ssh");
        }
        return sshBin.exists() ? sshBin.getAbsolutePath() : "ssh";
    }

    private String resolveIdentityPath(ConnectionProfile profile, String homeDir) {
        if (profile.getAuthType() != ConnectionProfile.AuthType.KEY
                || profile.getKeyName() == null || profile.getKeyName().isEmpty()) {
            return null;
        }
        String keyName = profile.getKeyName();
        if (!SshKeyManager.isSafeKeyName(keyName)) {
            SafeLog.w(TAG, "Refusing unsafe SSH key name in profile: " + keyName);
            return null;
        }
        File keyFile = new File(homeDir + "/.ssh/" + keyName);
        if (SshKeyManager.readAndroidSecurityKey(keyFile) != null) {
            // Security key: the private key lives in the agent (Android
            // Keystore), never in a file. Point ssh at the public key so it
            // selects the agent-held identity, and make sure it is loaded.
            try {
                SshAgentManager agent = SshAgentManager.getInstance(this);
                if (agent.ensureAgentRunning()) {
                    agent.addKey(keyFile.getAbsolutePath(), null);
                }
            } catch (Exception e) {
                SafeLog.w(TAG, "Cannot load security key into agent", e);
            }
            return keyFile.getAbsolutePath() + ".pub";
        }
        return keyFile.exists() ? keyFile.getAbsolutePath() : null;
    }

    private TerminalSession createErrorSession(String message, String profileId, String sessionName) {
        File busybox = new File(getApplicationInfo().nativeLibraryDir, "libbusybox.so");
        String shBin = busybox.exists() ? busybox.getAbsolutePath() : "sh";
        String home = getFilesDir().getAbsolutePath() + "/home";
        return createSessionInternal(shBin, home, new String[]{"sh", "-c",
                "printf '%s\\n\\n' \"$1\"; exec sh", "sh", message}, null, profileId, sessionName);
    }

    /**
     * Run a one-shot command (scp, rsync, ...) in a new terminal session so
     * password, passphrase and host-key prompts stay interactive. When
     * {@code holdOnExit} is set the session prints the exit status and waits
     * for Enter, so the result stays readable.
     */
    public synchronized TerminalSession createCommandSession(String sessionName, String cwd,
            List<String> command, String[] envp, boolean holdOnExit) {
        return createCommandSession(sessionName, cwd, command, envp,
                holdOnExit ? HoldMode.ALWAYS : HoldMode.NONE);
    }

    /** What a command session does when its command exits. */
    public enum HoldMode {
        /** Close immediately. */
        NONE,
        /** Show the result and wait for Enter. */
        ALWAYS,
        /** Close on success; show the error and wait for Enter on failure. */
        ON_FAILURE
    }

    public synchronized TerminalSession createCommandSession(String sessionName, String cwd,
            List<String> command, String[] envp, HoldMode hold) {
        File bashBin = new File(getApplicationInfo().nativeLibraryDir, "libbash.so");
        String header = "printf '\\033[1m%s\\033[0m\\n\\n' \"$1\"; shift; ";
        String script;
        if (hold == HoldMode.ALWAYS) {
            script = header + "\"$@\"; rc=$?; echo; "
                  + "if [ $rc -eq 0 ]; then printf '\\033[32mDone.\\033[0m\\n'; "
                  + "else printf '\\033[31mFailed (exit %d).\\033[0m\\n' \"$rc\"; fi; "
                  + "printf 'Press Enter to continue.'; read -r _; exit $rc";
        } else if (hold == HoldMode.ON_FAILURE) {
            script = header + "\"$@\"; rc=$?; "
                  + "if [ $rc -ne 0 ]; then echo; printf '\\033[31mFailed (exit %d).\\033[0m\\n' \"$rc\"; "
                  + "printf 'Press Enter to continue.'; read -r _; fi; exit $rc";
        } else {
            script = header + "exec \"$@\"";
        }
        List<String> argv = new ArrayList<>();
        argv.add("bash");
        argv.add("-c");
        argv.add(script);
        argv.add("bash");
        argv.add(sessionName);
        argv.addAll(command);
        return createSessionInternal(bashBin.getAbsolutePath(), cwd, argv.toArray(new String[0]),
                envp, null, sessionName);
    }

    /**
     * Environment for ssh/scp processes started outside a terminal (the
     * remote file browser): the same HOME, PATH and agent socket a terminal
     * session gets, plus the target's extra variables.
     */
    public java.util.Map<String, String> sshProcessEnvironment(String[] extra) {
        String files = getFilesDir().getAbsolutePath();
        String prefix = files + "/usr";
        java.util.Map<String, String> env = new java.util.HashMap<>();
        env.put("HOME", files + "/home");
        env.put("PREFIX", prefix);
        env.put("PATH", prefix + "/bin:/system/bin:/system/xbin");
        File tmp = new File(prefix, "tmp");
        //noinspection ResultOfMethodCallIgnored
        tmp.mkdirs();
        env.put("TMPDIR", tmp.getAbsolutePath());
        env.put("LANG", "en_US.UTF-8");
        env.put("TERM", "dumb");
        String sysRoot = System.getenv("ANDROID_ROOT");
        if (sysRoot != null) env.put("ANDROID_ROOT", sysRoot);
        String[] withAgent = injectAgentEnv(extra);
        if (withAgent != null) {
            for (String kv : withAgent) {
                int eq = kv.indexOf('=');
                if (eq > 0) env.put(kv.substring(0, eq), kv.substring(eq + 1));
            }
        }
        return env;
    }

    /** Private folder for OpenSSH control sockets (kept short: socket path limit). */
    public File sshControlDir() {
        File dir = new File(getFilesDir(), "cm");
        //noinspection ResultOfMethodCallIgnored
        dir.mkdirs();
        try {
            android.system.Os.chmod(dir.getAbsolutePath(), 0700);
        } catch (Exception ignored) {}
        return dir;
    }

    /** Log out of every file-browser connection (shared ssh masters). */
    public void closeRemoteConnections() {
        try {
            com.tinyhack.ssh.files.RemoteConnection.exitAll(sshControlDir(), resolveSshPath(),
                    sshProcessEnvironment(null));
        } catch (Exception e) {
            SafeLog.w(TAG, "Cannot close remote connections", e);
        }
    }

    private static String shellQuote(String value) {
        if (value == null) return "''";
        return "'" + value.replace("'", "'\"'\"'") + "'";
    }

    /** Protect against both the ProxyCommand shell and OpenSSH %-token expansion. */
    private static String shellQuoteForProxy(String value) {
        return shellQuote(value == null ? "" : value.replace("%", "%%"));
    }

    public synchronized List<TerminalSession> getSessions() {
        return new ArrayList<>(sessions);
    }

    public synchronized TerminalSession getCurrentSession() {
        if (currentSessionIndex >= 0 && currentSessionIndex < sessions.size()) {
            return sessions.get(currentSessionIndex);
        }
        if (!sessions.isEmpty()) {
            currentSessionIndex = 0;
            return sessions.get(0);
        }
        return null;
    }

    public synchronized int getCurrentSessionIndex() {
        return currentSessionIndex;
    }

    public synchronized TerminalSession getSessionById(String id) {
        if (id == null) return null;
        for (TerminalSession s : sessions) {
            if (id.equals(s.getId())) return s;
        }
        return null;
    }

    public synchronized int getSessionIndexById(String id) {
        if (id == null) return -1;
        for (int i = 0; i < sessions.size(); i++) {
            if (id.equals(sessions.get(i).getId())) return i;
        }
        return -1;
    }

    public synchronized void setCurrentSession(int index) {
        if (index >= 0 && index < sessions.size() && index != currentSessionIndex) {
            currentSessionIndex = index;
            notifyCurrentChanged();
        }
    }

    public synchronized boolean setCurrentSessionById(String id) {
        int idx = getSessionIndexById(id);
        if (idx >= 0) {
            setCurrentSession(idx);
            return true;
        }
        return false;
    }

    public synchronized void setCurrentSession(TerminalSession session) {
        if (session == null) return;
        int idx = sessions.indexOf(session);
        if (idx >= 0) setCurrentSession(idx);
    }

    public synchronized boolean renameSession(String sessionId, String newName) {
        TerminalSession s = getSessionById(sessionId);
        if (s != null && newName != null && !newName.trim().isEmpty()) {
            s.setSessionName(newName.trim());
            notifySessionsChanged();
            if (sessions.indexOf(s) == currentSessionIndex) updateNotification();
            return true;
        }
        return false;
    }

    public synchronized boolean renameSession(TerminalSession session, String newName) {
        if (session == null) return false;
        return renameSession(session.getId(), newName);
    }

    public synchronized void removeSession(TerminalSession session) {
        if (session == null) return;
        int idx = sessions.indexOf(session);
        if (idx < 0) return;
        boolean wasCurrent = (idx == currentSessionIndex);
        // Remove from list immediately to update UI without blocking
        if (kittyNotifications != null) kittyNotifications.onSessionClosed(session);
        sessions.remove(idx);
        if (idx < currentSessionIndex) {
            currentSessionIndex--;
        } else if (currentSessionIndex >= sessions.size()) {
            currentSessionIndex = sessions.size() - 1;
        }
        if (sessions.isEmpty()) {
            currentSessionIndex = -1;
            try { stopForeground(STOP_FOREGROUND_REMOVE); } catch (Exception ignored) {}
            // No sessions left; nothing to keep alive in background
            stopSelf();
        } else {
            updateNotification();
        }
        notifySessionsChanged();
        if (wasCurrent || sessions.isEmpty()) notifyCurrentChanged();
        // Close native resources off the UI thread to avoid ANR (pthread_join can block)
        final TerminalSession toClose = session;
        new Thread(() -> {
            try { toClose.close(); } catch (Exception ignored) {}
        }, "TerminalClose-" + session.getId().substring(0, 6)).start();
    }

    public synchronized boolean closeSessionById(String id) {
        TerminalSession s = getSessionById(id);
        if (s != null) {
            removeSession(s);
            return true;
        }
        return false;
    }

    @Nullable
    @Override
    public IBinder onBind(Intent intent) {
        return binder;
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        if (intent != null && ACTION_EXIT.equals(intent.getAction())) {
            exitApp();
            return START_NOT_STICKY;
        }
        // Keep running in background even when the activity is closed
        return START_STICKY;
    }

    /**
     * Termux-style "Exit": close all sessions and stop the service entirely.
     */
    public void exitApp() {
        List<TerminalSession> toClose;
        synchronized (this) {
            sessionsListeners.clear();
            toClose = new ArrayList<>(sessions);
            sessions.clear();
            currentSessionIndex = -1;
        }
        // Native close can block (pthread_join); do it off the main thread
        new Thread(() -> {
            for (TerminalSession s : toClose) {
                try { s.close(); } catch (Exception ignored) {}
            }
            // Background ssh masters of the remote file browser.
            closeRemoteConnections();
            // Terminate the whole app once sessions are cleaned up
            android.os.Process.killProcess(android.os.Process.myPid());
        }, "TerminalExit").start();
        try { stopForeground(true); } catch (Exception ignored) {}
        stopSelf();
    }

    @Override
    public void onDestroy() {
        if (kittyNotifications != null) kittyNotifications.destroy();
        super.onDestroy();
        if (debugHttpServer != null) {
            debugHttpServer.stop();
        }
        NotificationManager nm = (NotificationManager) getSystemService(Context.NOTIFICATION_SERVICE);
        if (nm != null) nm.cancel(NOTIFICATION_ID);
        final List<TerminalSession> toClose;
        synchronized (this) {
            toClose = new ArrayList<>(sessions);
            sessions.clear();
            currentSessionIndex = -1;
        }
        // nativeClose joins the PTY reader and must never run on the service
        // main thread, including framework-driven service destruction.
        new Thread(() -> {
            for (TerminalSession session : toClose) {
                try { session.close(); } catch (Exception ignored) {}
            }
            closeRemoteConnections();
        }, "TerminalServiceShutdown").start();
    }
}
