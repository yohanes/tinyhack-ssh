# Tinyhack SSH

A high-performance Android terminal emulator powered by the native **Ghostty** terminal core, featuring full VT100/XTerm emulation, true color rendering, an embedded GNU/BSD userland with the complete OpenSSH suite, multi-session management, connection profiles, and a Termux-like touch UX.

Version 1.6.0 adds opt-in clipboard image uploads for SSH sessions. See the
[release notes](CHANGELOG.md) for the full history.

Tinyhack SSH is an independent, unofficial Android port. It uses the open-source Ghostty VT library and is not affiliated with or endorsed by the Ghostty project.

[Download Tinyhack SSH on Google Play](https://play.google.com/store/apps/details?id=com.tinyhack.ssh)

> Package id is `com.tinyhack.ssh`; the user-facing app name is **Tinyhack SSH**.

---

## 🚀 Features

- **Ghostty Native Core**: Embedded libghostty terminal engine providing accurate VT sequence parsing, reflow, colors, and styling. Profiles use `TERM=xterm-256color` by default and can explicitly enable `TERM=xterm-kitty`; matching terminfo entries are bundled via `TERMINFO`.
- **Optional Kitty Graphics Protocol**: Per-profile opt-in for image placements composited onto bounded cached bitmaps by z-layer. It is disabled by default to limit memory and untrusted remote-output capabilities.
- **Embedded GNU Bash Shell (5.3.20)**: Full interactive shell with GNU Readline, history management, persistent `~/.bashrc`, aliases, auto-wrap multi-line prompts, and programmable tab-completion.
- **Embedded BusyBox Suite (1.38.0)**: Over 270 user-space POSIX command-line utilities (`grep`, `sed`, `awk`, `find`, `tar`, `gzip`, `bzip2`, `xz`, `unzip`, `vi`, `less`, `tree`, `cal`, `bc`, `kill`, `pgrep`, `pkill`, `top`, `ps`, `nc`, `wget`, etc.) enabled for non-root execution.
- **Embedded curl (8.23.0 + OpenSSL 3.5.10 LTS)**: Full standalone `curl` with HTTPS, Android's system CA trust store, redirects, compression, uploads, and common transfer protocols; no root or separate installation required.
- **Embedded OpenSSH Suite (10.6p2 + OpenSSL 3.5.10 LTS)**: Built-in `ssh`, `ssh-keygen`, `ssh-keyscan`, `ssh-agent`, `ssh-add`, `scp`, and `sftp` binaries tailored for Android Bionic. OpenSSL is statically linked — ECDSA and security-key support without a runtime `libcrypto.so` dependency.
- **Embedded rsync (3.5.2)**: Full `rsync` binary for local copies and over-SSH transfers; with All files access it can sync phone storage files.
- **Embedded Mosh (1.4.0)**: Roaming/low-latency remote terminal with local echo prediction (`mosh [user@]host`; UDP survives Wi-Fi changes and sleep). Ships with a native launcher replacing mosh.pl.
- **Embedded cloudflared (2026.12.0)**: Cloudflare Tunnel client (`cloudflared access ssh --hostname`) for Zero Trust Access SSH. Works as `ProxyCommand` in `~/.ssh/config` (`Host x; ProxyCommand cloudflared access ssh --hostname %h`) and via connection-profile toggle "Use Cloudflare Access". Supports browser `cloudflared access login` and Service Token (`--id`/`--secret`) auth; CGO-enabled build fixes Android DNS.
- **SSH Key Management UI**:
  - Generate Ed25519, RSA (4096-bit), and ECDSA security keys (`id_ecdsa_sk`, backed by the Android Keystore with StrongBox/TEE and biometric authorization).
  - Import existing private/public keys.
  - View SHA256 fingerprints and public keys.
  - One-tap clipboard copy and sharing.
  - Automatic `0700` (`~/.ssh`) and `0600` (private key) permission management.
- **Embedded SSH Agent**:
  - Android abstract-Unix-socket agent with peer-UID validation; sessions get `SSH_AUTH_SOCK` injected automatically.
  - Signs with Ed25519/RSA identities and FIDO/OpenSSH `-sk` security keys from the Keystore (fingerprint/device-auth unlock, 5-minute authorization window).
- **Multi-Session & Connection Profiles**:
  - Named Debian 13 and Ubuntu 26.04 UML environments with sparse persistent
    disks, configurable size/user/memory, sudo, and APT, managed from the
    **Linux environments** screen or with `uml-env create -t ubuntu -n devenv -d 4G -u user`
    and `uml-env start devenv`. The app home appears at `/data` inside the guest
    (per-environment option). Choose an environment in a LOCAL profile for
    one-tap launch. The kernel is bundled; the first environment of each system
    downloads its image (35–45 MB, checked against a pinned SHA-256) from this
    project's GitHub releases, and creation needs internet. See
    [UML environment usage](experiments/uml/ENVIRONMENTS.md).
  - Drawer-based session list: switch, rename (long-press), close.
  - Connection profiles (LOCAL / SSH / MOSH) with host, port, username, key, shell, cwd, env, and extra args (ssh or mosh, e.g. `--predict=always`); one-tap connect into a new session.
  - SSH agent forwarding, Kitty graphics, OSC 52 clipboard writes, and OSC 99 notifications are separate per-profile opt-ins and default off.
  - SSH profiles can opt into **Auto-upload clipboard images on Paste**. The Paste action in the overflow or Quick menu uploads a copied image (up to 20 MB) to the remote home directory and pastes its absolute path after the upload succeeds. Existing file-browser logins are reused; otherwise a prompt-free key login is attempted. For password login, open **Browse server** and authenticate first. Reconnect the terminal after changing this profile setting.
  - Cloudflare Access option per SSH profile: toggle "Use Cloudflare Access", set Access hostname + optional Service Token ID/Secret and `--destination` for bastion mode. Mosh is not offered through this TCP tunnel because its data path requires direct UDP reachability.
- **Termux-like UX & Background Running**:
  - Three-finger tap menu, scrollback, selection mode with copy bar.
  - **Fullscreen mode** via the three-finger menu (hides the toolbar, status bar, and navigation bar); **Open drawer** menu entry keeps sessions/profiles reachable while fullscreen.
  - Closing the app keeps sessions running as a foreground service; a persistent notification reopens the terminal and offers an **Exit** action that fully terminates the app.
  - An optional **Storage Access** setting creates `~/storage -> /storage/emulated/0` so shells/rsync can reach phone files once All files access is granted.
- **File Manager with SCP / rsync / SFTP transfers**:
  - Files screen (drawer, overflow menu, or quick menu): browse the app home and, after granting All files access, phone storage, SD cards, and Downloads.
  - Copy, move, rename, delete, share, open with another app, edit in `vi`, create folders, sort by name/size/date, show hidden files, open a terminal in the current folder.
  - Select files and **Upload to server** with `scp` or resumable `rsync`, **Download from server** into the current folder, or **Open SFTP here** for an interactive `sftp>` session. Transfers use the chosen SSH profile's host, port, key, Cloudflare Access, and transfer-safe extra options, and run in a terminal session so password/host-key prompts work.
  - **Browse server**: a remote file browser for any saved SSH profile. Navigate, open, download (scp/rsync, several items at once), rename, delete, create folders, open an SSH terminal or SFTP session in the current remote folder, or pick the destination of an upload. It logs in once through an OpenSSH control master (silently with a prompt-free key, otherwise in a terminal), and every later listing and transfer reuses that login.
- **Clickable Hyperlinks (OSC 8)**:
  - URIs embedded as `ESC]8;;https://example.com ESC\` are underlined and tappable; tap opens the URL.
  - By default shows a confirmation dialog with the (truncated) URL and **Open** / **Copy Link** / **Cancel**. The **Confirm URL click** setting now directly reflects that behavior, and only HTTP(S)/mailto links can open.
- **Kitty Notifications (OSC 99)**:
  - Enable **Allow terminal notifications (OSC 99; local/SSH)** in a connection profile, then reconnect. Supports chunked title/body text, UTF-8/base64, notification IDs and updates, focus/report click actions, close events, alive/capability queries, expiry, and visibility filtering. Sound and urgency follow Android channel settings and notification permission.
  - State is scoped to the originating session and cleared when it closes. Requests are limited to 16 KiB decoded text, 8 pending/active notifications per session (64 each app-wide), and 10 posts per 10 seconds per session. Incomplete requests expire after 30 seconds.
  - Custom icons and action buttons are not advertised. Stock Mosh does not forward OSC 99; use a local shell or SSH.
- **Desktop Notifications (OSC 9 / OSC 777)**:
  - Programs that emit `ESC]9;message BEL` or `ESC]777;notify;title;body BEL` trigger an Android notification in channel *Desktop Notifications* that opens Tinyhack SSH on tap.
- **Styled Underlines & Underline Colors (SGR 4:x / 58)**:
  - Full `SGR 4:1` single, `4:2` double, `4:3` curly (wavy), `4:4` dotted, `4:5` dashed and `SGR 58:2::R:G:B` / `58:5:N` / `59` underline colors; hyperlink forces underline when none set.
- **Synchronized Output (DEC 2026)**:
  - `CSI ?2026h` suspends rendering and `CSI ?2026l` resumes with an atomic flip, eliminating screen tearing for fast full-screen redraws.
- **Semantic Shell Integration (OSC 133)**:
  - Bash is auto-wired via `~/.bashrc` to emit `OSC 133;A/B/C/D` prompt/input/output markers (`GHOSTTY_CELL_SEMANTIC_PROMPT/INPUT/OUTPUT`) with no Ghostty core changes.
  - **Command Navigation:** `Ctrl+Shift+Up` / `Ctrl+Shift+Down` (also overflow menu / 3-finger menu *Previous/Next prompt*) jumps the viewport to the previous/next prompt.
  - **Smart Resizing:** prompt blocks are kept intact on window resize/reflow.
  - **Output Capture:** *Copy last output* (overflow / 3-finger menu) copies only the last command's output without the prompt or command.
- **Monospace Typography & Font Picker (9 OFL families)**:
  - Bundled: JetBrains Mono (default), Hack, Fira Code, DejaVu Sans Mono, Cascadia Code/Mono, Noto Mono, Inconsolata, Ubuntu Mono (Regular/Bold/Italic/Bold-Italic each).
  - Pick via the **Settings** page (reachable from the toolbar overflow menu or the three-finger menu); family and size persist across restarts.
  - Monospace grid-anchored run scaling keeps box-drawing borders and cursors pixel-aligned.
- **Accessory Keyboard & Function Keys**:
  - Shortcut sets above the keyboard include `MOD`, `SYM`, `FN`, `NAV`, `VIM`, `EMACS`, `TMUX`, and `OSC133` by default. Settings → Shortcut key sets shows visual key previews and lets you add, reorder, edit, or remove any set and its individual keys, including the defaults. The same screen edits the compact row shown in fullscreen or when the keyboard is hidden.
  - `NAV` has sticky `SHIFT`, `CTRL`, and `ALT` buttons followed by arrows, `PGUP`, `PGDN`, `HOME`, and `END`. Tap a modifier before a navigation key or soft-keyboard key.
  - `FN` exposes `F1`–`F12`. Settings → Volume keys controls the hardware volume buttons. The default Termux Compatible mode holds Ctrl with Volume Down; Volume Up combines with touch-keyboard keys for Esc, Tab, function keys, arrows, Page Up/Down, Alt shortcuts, symbols, volume controls, and the extra-keys view. Other volume-button actions remain available.
  - **Adaptive layout**: when the soft keyboard is hidden the bar switches to a compact row — `ESC` | `ENTER` | `SPACE` | *keyboard icon* (reopens the IME) | arrows; the full layout returns when the keyboard is shown.
  - Desktop-like `ESC` sequencing (350 ms timeout; `ESC` + `0` sends instant `F10` for Midnight Commander).
  - Proper Backspace standard (`0x7F` DEL) handling for local shells and remote Linux SSH sessions.
- **Settings Page**:
  - Dedicated screen with Font (family + size), keyboard shortcut sets, volume-key actions, and Confirm URL click. Debug builds additionally expose the HTTP Debug Server; F-Droid/direct-download builds expose Storage Access.
  - Opened from the toolbar overflow menu or the three-finger tap menu; all options persisted.
- **Debug & Automation HTTP Server (opt-in)**:
  - Port 8080 HTTP server for screen inspection and automated input.
  - **Disabled by default** — enable via Settings → "HTTP Debug Server" (persisted).

---

## 🏗️ Architecture

```
┌─────────────────────────────────────────────────────────────┐
│                       Android App (UI)                      │
│  MainActivity  •  SshKeysActivity  •  ExtraKeysView (Toolbar)│
│                 TerminalView (Canvas)                │
└──────────────────────────────┬──────────────────────────────┘
                               │ JNI (NativeBridge.java)
┌──────────────────────────────▼──────────────────────────────┐
│                    ghostty_jni.cpp (C++)                    │
│  PTY Master/Slave Fork (forkpty) • Winsize IOCTL • VT Write │
│  Row Cells Iterator Buffer Mapping • Kitty Graphics Bridge  │
└──────────────────────────────┬──────────────────────────────┘
                               │ C API (ghostty.h)
┌──────────────────────────────▼──────────────────────────────┐
│               libghostty.a (Ghostty Core - Zig)             │
│  VT Engine • Render State • Color Palette • Key Encoding    │
└─────────────────────────────────────────────────────────────┘
```

---

## 🔧 Building & Installing

### Distribution variants

- `play`: Google Play build.
- `fdroid`: F-Droid/direct-download build.

Both declare `MANAGE_EXTERNAL_STORAGE` for the file manager, but access remains off until the user grants Android's All files access setting (from the file manager's **Allow** banner or the Storage Access setting, which additionally creates `~/storage`). Each shows an in-app explanation first. The flavors are kept so the Play build can drop the permission again (`STORAGE_ACCESS_AVAILABLE` in `app/build.gradle` plus `app/src/play/AndroidManifest.xml`).

Both variants use package ID `com.tinyhack.ssh`. Use the same signing key for direct-download upgrades if users should be able to move between your builds without reinstalling. Official F-Droid builds may use a different F-Droid-controlled signing key.

### Prerequisites

- **Android SDK & NDK** (API 34, NDK 26+).
- **Java 17+**.
- **Android Device or Emulator** (`arm64-v8a`).

### Build Steps

```bash
# Set Android SDK path
export ANDROID_HOME=$HOME/Android/Sdk

# Build the development APK with Storage Access available
./gradlew assembleFdroidDebug

# Install on connected device
adb install -r app/build/outputs/apk/fdroid/debug/app-fdroid-debug.apk

# Launch App
adb shell am start -n com.tinyhack.ssh/.MainActivity
```

---

## 🛠️ Testing & Automation via Debug Server (development builds only)

The debug HTTP server is excluded from runtime use in release builds and is
**disabled by default** in debug builds. Enable it first: Settings (toolbar
overflow menu → Settings) → "HTTP Debug Server" (the setting persists). Then:

```bash
# Forward port 8080 to host
adb forward tcp:8080 tcp:8080
TOK=$(adb shell run-as com.tinyhack.ssh cat files/http_debug_token | tr -d '\r\n')

# Get screen text dump
curl -s -H "Authorization: Bearer $TOK" http://localhost:8080/text

# Send text / commands to terminal
curl -s -H "Authorization: Bearer $TOK" -X POST --data-binary $'ls -la\n' http://localhost:8080/input

# Session / profile / agent introspection and automation
curl -s -H "Authorization: Bearer $TOK" http://localhost:8080/sessions | python3 -m json.tool
curl -s -H "Authorization: Bearer $TOK" -X POST "http://localhost:8080/sessions/new?profileId=<id>"
curl -s -H "Authorization: Bearer $TOK" http://localhost:8080/profiles | python3 -m json.tool
curl -s -H "Authorization: Bearer $TOK" http://localhost:8080/ssh-agent/status | python3 -m json.tool
```

---

## ☁️ Cloudflare Access SSH

Tinyhack SSH bundles `cloudflared` (CGO-enabled, `GOOS=android`, correctly resolves Android DNS) as `~/usr/bin/cloudflared` (`libcloudflared.so`).

**Option 1 – Connection profile (recommended):**
1. Create SSH profile → enable **Use Cloudflare Access**.
2. Set **Cloudflare Hostname** to your Access app (e.g. `xaccess.example.com`; leave empty to use the SSH Host).
3. Optional: set **Service Token ID/Secret** to skip browser; otherwise run once `cloudflared access login https://<hostname>` in a local shell and open the printed URL (tap the OSC 8 hyperlink) to authenticate.
4. Optional **Destination** (`host:port`) for bastion/jump-host mode.
5. Save → tap **Connect**.

The app validates and shell-quotes every generated ProxyCommand value. Service-token credentials are supplied through cloudflared's `TUNNEL_SERVICE_TOKEN_ID` and `TUNNEL_SERVICE_TOKEN_SECRET` environment variables so they do not appear in the child process arguments.

**Option 2 – `~/.ssh/config` (desktop parity):**
```ssh-config
Host ssh-cf
  Hostname ssh.example.com
  ProxyCommand /data/data/com.tinyhack.ssh/files/usr/bin/cloudflared access ssh --hostname %h
  User ubuntu
```
Then `ssh ssh-cf` from any local shell works. For Service Tokens, export
`TUNNEL_SERVICE_TOKEN_ID` and `TUNNEL_SERVICE_TOKEN_SECRET` in that shell before
starting SSH; do not put credentials in `~/.ssh/config` or process arguments.

**Building `cloudflared`:**
Requires Go 1.27.4 or newer. The build pins cloudflared 2026.12.0 and applies
its Android patch.

```bash
GOTOOLCHAIN=go1.27.4 ./scripts/build-cloudflared-android.sh   # GOOS=android CGO_ENABLED=1, patches applied, outputs libcloudflared.so
./gradlew assembleFdroidDebug
```

To rebuild just the curl/OpenSSL pair, use:

```bash
TINYHACK_SSH_NDK_DIR="$ANDROID_HOME/ndk/26.1.10909125" ./scripts/build-openssl-android.sh
TINYHACK_SSH_NDK_DIR="$ANDROID_HOME/ndk/26.1.10909125" ./scripts/build-curl-android.sh
```

Native userland can be rebuilt with `GOTOOLCHAIN=go1.27.4 JOBS="$(nproc)" scripts/rebuild-userland-16kb.sh`.
Bash uses the GNU 5.3 release plus official patches 001–020; its Android
Readline fallback and rsync’s existing data-directory compatibility behavior
are retained in `patches/`. curl 8.23.0 and Mosh 1.4.0 link OpenSSL 3.5.10 LTS; Mosh also links zlib 1.4,
ncurses 6.6, and protobuf 36.2 with Abseil 20260817.0.

To send an OSC 99 notification from an enabled profile:

```bash
printf '\033]99;i=build:d=0;Build complete\033\\'
printf '\033]99;i=build:p=body;All checks passed\033\\'
```

`a=report` requests an activation reply; `a=-focus,report` reports without
opening the terminal. Replies are written only to the originating live session.
Clients can discover supported features with `OSC 99;i=probe:p=?;ST`.
The protocol is documented at <https://sw.kovidgoyal.net/kitty/desktop-notifications/>.

Rebuild the VT core with `scripts/build-ghostty-android.sh` (Zig 0.17.0 and the
pinned libghostty-vt 1.0.0 source, tag `vt-1.0.0`, are required). The tracked
`patches/ghostty-osc99.patch` forwards parsed OSC 99 chunks through a dedicated
C callback; the Android bridge keeps notification effects outside the VT lock.

The opt-in debug HTTP server also provides `/notifications` to inspect active
OSC 99 notifications and `POST /notifications/action?id=<android-id>&action=activate|dismiss`
to exercise their real PendingIntents. Both require the existing bearer token,
and notification actions are limited to OSC 99 notifications owned by this app.
