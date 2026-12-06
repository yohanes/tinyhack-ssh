#include <jni.h>
#include <android/log.h>
#include <android/bitmap.h>
#include <dirent.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>
#include <mutex>
#include <string>
#include <vector>
#include <poll.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <errno.h>

#include <ghostty/vt.h>

#define LOG_TAG "GhosttyJNI"
#define LOGI(...) ((void)0)
#define LOGE(...) ((void)0)
#define LOGD(...) ((void)0)

static JavaVM* g_jvm = nullptr;
static jclass g_desktopNotifyHelperCls = nullptr;

struct CachedRenderFrameIds {
    bool valid = false;
    jfieldID ownerSessionPtr = nullptr;
    jfieldID cols = nullptr;
    jfieldID rows = nullptr;
    jfieldID cursorX = nullptr;
    jfieldID cursorY = nullptr;
    jfieldID cursorStyle = nullptr;
    jfieldID cursorVisible = nullptr;
    jfieldID cursorBlinking = nullptr;
    jfieldID defaultBgColor = nullptr;
    jfieldID defaultFgColor = nullptr;
    jfieldID cursorColor = nullptr;
    jfieldID hasCursorColor = nullptr;
    jfieldID isDirty = nullptr;
    jfieldID altScreenActive = nullptr;
    jfieldID kittyKeyboardFlags = nullptr;
    jfieldID scrollTotal = nullptr;
    jfieldID scrollOffset = nullptr;
    jfieldID scrollLen = nullptr;
    jfieldID palette = nullptr;
    jfieldID kittyPlacementCount = nullptr;
    jfieldID kittyBitmaps = nullptr;
    jfieldID kittyArrays[10]{};
};

struct CachedCallbackIds {
    bool valid = false;
    jmethodID onDataAvailable = nullptr;
    jmethodID onTitleChanged = nullptr;
    jmethodID onBell = nullptr;
    jmethodID onClipboardWrite = nullptr;
    jmethodID onKittyNotification = nullptr;
};

static CachedRenderFrameIds g_rf;
static CachedCallbackIds g_cb;

static bool write_all(int fd, const void* data, size_t len) {
    if (fd < 0 || !data || len == 0) return false;
    const auto* ptr = static_cast<const uint8_t*>(data);
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = write(fd, ptr + sent, len - sent);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        sent += static_cast<size_t>(n);
    }
    return true;
}

// Convert standard UTF-8 (including 4-byte non-BMP emoji) to a Java String via
// UTF-16 so ART never aborts on NewStringUTF's Modified UTF-8 requirement.
static jstring utf8_to_jstring(JNIEnv* env, const char* data, size_t len) {
    if (!env) return nullptr;
    if (!data || len == 0) return env->NewString(nullptr, 0);
    std::vector<jchar> u16;
    u16.reserve(len);
    size_t i = 0;
    while (i < len) {
        uint8_t c = static_cast<uint8_t>(data[i]);
        uint32_t cp = 0xFFFD;
        if (c < 0x80) {
            cp = c;
            i += 1;
        } else if ((c & 0xE0) == 0xC0 && i + 1 < len) {
            uint8_t c1 = static_cast<uint8_t>(data[i + 1]);
            if ((c1 & 0xC0) == 0x80) {
                cp = ((c & 0x1F) << 6) | (c1 & 0x3F);
                if (cp < 0x80) cp = 0xFFFD;
                i += 2;
            } else {
                i += 1;
            }
        } else if ((c & 0xF0) == 0xE0 && i + 2 < len) {
            uint8_t c1 = static_cast<uint8_t>(data[i + 1]);
            uint8_t c2 = static_cast<uint8_t>(data[i + 2]);
            if ((c1 & 0xC0) == 0x80 && (c2 & 0xC0) == 0x80) {
                cp = ((c & 0x0F) << 12) | ((c1 & 0x3F) << 6) | (c2 & 0x3F);
                if (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF)) cp = 0xFFFD;
                i += 3;
            } else {
                i += 1;
            }
        } else if ((c & 0xF8) == 0xF0 && i + 3 < len) {
            uint8_t c1 = static_cast<uint8_t>(data[i + 1]);
            uint8_t c2 = static_cast<uint8_t>(data[i + 2]);
            uint8_t c3 = static_cast<uint8_t>(data[i + 3]);
            if ((c1 & 0xC0) == 0x80 && (c2 & 0xC0) == 0x80 && (c3 & 0xC0) == 0x80) {
                cp = ((c & 0x07) << 18) | ((c1 & 0x3F) << 12) | ((c2 & 0x3F) << 6) | (c3 & 0x3F);
                if (cp < 0x10000 || cp > 0x10FFFF) cp = 0xFFFD;
                i += 4;
            } else {
                i += 1;
            }
        } else {
            i += 1;
        }
        if (cp <= 0xFFFF) {
            u16.push_back(static_cast<jchar>(cp));
        } else {
            cp -= 0x10000;
            u16.push_back(static_cast<jchar>(0xD800 | (cp >> 10)));
            u16.push_back(static_cast<jchar>(0xDC00 | (cp & 0x3FF)));
        }
    }
    return env->NewString(u16.data(), static_cast<jsize>(u16.size()));
}

struct KittyBitmapCache {
    uint32_t image_id = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint64_t generation = 0;
    jobject bitmap = nullptr;
};

struct NativeSession {
    int ptm_fd = -1;
    int wake_fd = -1;
    pid_t child_pid = -1;
    pthread_t read_thread = 0;
    GhosttyTerminal terminal = nullptr;
    GhosttyRenderState render_state = nullptr;
    GhosttyKeyEncoder key_encoder = nullptr;
    GhosttyRenderStateRowIterator row_it = nullptr;
    GhosttyRenderStateRowCells row_cells = nullptr;
    GhosttyKittyGraphicsPlacementIterator kitty_placement_it = nullptr;
    GhosttyKeyEvent key_event = nullptr;
    GhosttyMouseEncoder mouse_encoder = nullptr;
    GhosttyMouseEvent mouse_event = nullptr;
    jobject java_callback = nullptr;
    std::mutex session_mutex;
    std::atomic<bool> is_closed{false};
    uint16_t cols = 80;
    uint16_t rows = 24;
    uint32_t cell_width = 10;
    uint32_t cell_height = 20;
    std::vector<KittyBitmapCache> kitty_bitmap_cache;
    std::atomic<int64_t> last_pty_activity_ms{0};
};

static int64_t monotonic_millis() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

static JNIEnv* get_jni_env() {
    if (!g_jvm) return nullptr;
    JNIEnv* env = nullptr;
    jint res = g_jvm->GetEnv((void**)&env, JNI_VERSION_1_6);
    if (res == JNI_EDETACHED) {
        if (g_jvm->AttachCurrentThread(&env, nullptr) != 0) {
            return nullptr;
        }
    }
    return env;
}

// Background PTY reader thread in C++
static void* pty_read_loop(void* arg) {
    auto* session = static_cast<NativeSession*>(arg);
    uint8_t buffer[8192];
    const int ptm_fd = session->ptm_fd;
    const int wake_fd = session->wake_fd;
    LOGI("pty_read_loop started for ptm_fd=%d", ptm_fd);

    while (!session->is_closed.load() && ptm_fd >= 0) {
        struct pollfd pfds[2];
        int nfds = 1;
        pfds[0].fd = ptm_fd;
        pfds[0].events = POLLIN;
        pfds[0].revents = 0;
        if (wake_fd >= 0) {
            pfds[1].fd = wake_fd;
            pfds[1].events = POLLIN;
            pfds[1].revents = 0;
            nfds = 2;
        }
        int ret = poll(pfds, nfds, wake_fd >= 0 ? -1 : 200);
        if (session->is_closed.load()) break;
        if (ret < 0) {
            if (errno == EINTR) continue;
            LOGI("pty_read_loop poll error errno=%d, exiting", errno);
            break;
        }
        if (ret == 0) {
            continue;
        }
        if (nfds == 2 && (pfds[1].revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL))) {
            break;
        }
        if (!(pfds[0].revents & POLLIN)) {
            if (pfds[0].revents & (POLLHUP | POLLERR | POLLNVAL)) {
                LOGI("pty_read_loop poll hup/err (revents=%d), exiting", pfds[0].revents);
                break;
            }
            continue;
        }
        ssize_t bytes_read = read(ptm_fd, buffer, sizeof(buffer));
        if (bytes_read <= 0) {
            if (bytes_read < 0 && errno == EINTR) continue;
            LOGI("pty_read_loop read <= 0 (errno=%d), exiting", errno);
            break;
        }
        session->last_pty_activity_ms.store(monotonic_millis());

        {
            std::lock_guard<std::mutex> lock(session->session_mutex);
            if (session->terminal && !session->is_closed.load()) {
                ghostty_terminal_vt_write(session->terminal, buffer, bytes_read);
            }
        }

        if (!session->is_closed.load()) {
            JNIEnv* env = get_jni_env();
            if (env && session->java_callback) {
                jmethodID mid = g_cb.onDataAvailable;
                jclass cls = nullptr;
                if (!mid) {
                    cls = env->GetObjectClass(session->java_callback);
                    mid = cls ? env->GetMethodID(cls, "onDataAvailable", "()V") : nullptr;
                }
                if (mid) {
                    env->CallVoidMethod(session->java_callback, mid);
                    if (env->ExceptionCheck()) env->ExceptionClear();
                }
                if (cls) env->DeleteLocalRef(cls);
            }
        }
    }

    // W2 fix: release /dev/ptmx as soon as the child closes its slave end,
    // even if the user keeps the exited session open to inspect/copy output.
    {
        std::lock_guard<std::mutex> lock(session->session_mutex);
        if (session->ptm_fd >= 0) {
            close(session->ptm_fd);
            session->ptm_fd = -1;
        }
    }

    if (g_jvm) {
        JNIEnv* env = nullptr;
        if (g_jvm->GetEnv((void**)&env, JNI_VERSION_1_6) == JNI_OK) {
            g_jvm->DetachCurrentThread();
        }
    }
    return nullptr;
}

// Ghostty terminal callbacks
static void on_write_pty(GhosttyTerminal terminal, void* userdata, const uint8_t* data, size_t len) {
    (void)terminal;
    auto* session = static_cast<NativeSession*>(userdata);
    if (!session || session->is_closed.load() || session->ptm_fd < 0 || !data || len == 0) return;
    write_all(session->ptm_fd, data, len);
}

static void on_title_changed(GhosttyTerminal terminal, void* userdata) {
    auto* session = static_cast<NativeSession*>(userdata);
    if (!session || !session->java_callback) return;
    JNIEnv* env = get_jni_env();
    if (!env) return;

    GhosttyString title;
    title.ptr = nullptr;
    title.len = 0;
    ghostty_terminal_get(terminal, GHOSTTY_TERMINAL_DATA_TITLE, &title);

    jstring jtitle = utf8_to_jstring(env, title.ptr ? reinterpret_cast<const char*>(title.ptr) : "", title.len);
    jmethodID mid = g_cb.onTitleChanged;
    jclass cls = nullptr;
    if (!mid) {
        cls = env->GetObjectClass(session->java_callback);
        mid = cls ? env->GetMethodID(cls, "onTitleChanged", "(Ljava/lang/String;)V") : nullptr;
    }
    if (mid && jtitle) {
        env->CallVoidMethod(session->java_callback, mid, jtitle);
        if (env->ExceptionCheck()) env->ExceptionClear();
    }
    if (jtitle) env->DeleteLocalRef(jtitle);
    if (cls) env->DeleteLocalRef(cls);
}

static void on_bell(GhosttyTerminal terminal, void* userdata) {
    (void)terminal;
    auto* session = static_cast<NativeSession*>(userdata);
    if (!session || !session->java_callback) return;
    JNIEnv* env = get_jni_env();
    if (!env) return;

    jmethodID mid = g_cb.onBell;
    jclass cls = nullptr;
    if (!mid) {
        cls = env->GetObjectClass(session->java_callback);
        mid = cls ? env->GetMethodID(cls, "onBell", "()V") : nullptr;
    }
    if (mid) {
        env->CallVoidMethod(session->java_callback, mid);
        if (env->ExceptionCheck()) env->ExceptionClear();
    }
    if (cls) env->DeleteLocalRef(cls);
}

static void on_clipboard_write(GhosttyTerminal terminal, void* userdata, const GhosttyClipboardWrite* write_req) {
    (void)terminal;
    auto* session = static_cast<NativeSession*>(userdata);
    if (!session || !write_req) return;

    if (write_req->contents && write_req->contents_len > 0 && session->java_callback) {
        JNIEnv* env = get_jni_env();
        if (env) {
            const auto& content = write_req->contents[0];
            jstring jtext = utf8_to_jstring(env, reinterpret_cast<const char*>(content.data.ptr), content.data.len);
            jmethodID mid = g_cb.onClipboardWrite;
            jclass cls = nullptr;
            if (!mid) {
                cls = env->GetObjectClass(session->java_callback);
                mid = cls ? env->GetMethodID(cls, "onClipboardWrite", "(Ljava/lang/String;)V") : nullptr;
            }
            if (mid && jtext) {
                env->CallVoidMethod(session->java_callback, mid, jtext);
                if (env->ExceptionCheck()) env->ExceptionClear();
            }
            if (jtext) env->DeleteLocalRef(jtext);
            if (cls) env->DeleteLocalRef(cls);
        }
    }

    if (write_req->reply) {
        GhosttyClipboardWriteReply reply = GHOSTTY_INIT_SIZED(GhosttyClipboardWriteReply);
        reply.result = GHOSTTY_CLIPBOARD_WRITE_RESULT_SUCCESS;
        write_req->reply(write_req, &reply);
    }
}

static void on_desktop_notification(GhosttyTerminal terminal, void* userdata, const GhosttyTerminalDesktopNotification* notification) {
    (void)terminal;
    (void)userdata;
    if (!notification) return;
    std::string title;
    std::string body;
    if (notification->title.ptr && notification->title.len > 0) {
        title.assign((const char*)notification->title.ptr, notification->title.len);
    }
    if (notification->body.ptr && notification->body.len > 0) {
        body.assign((const char*)notification->body.ptr, notification->body.len);
    }
    JNIEnv* env = get_jni_env();
    if (!env) return;
    jclass helperCls = g_desktopNotifyHelperCls ? (jclass)env->NewLocalRef(g_desktopNotifyHelperCls) : nullptr;
    bool needDeleteHelper = helperCls != nullptr;
    if (!helperCls) {
        helperCls = env->FindClass("com/tinyhack/ssh/util/DesktopNotificationHelper");
        if (!helperCls) {
            env->ExceptionClear();
            return;
        }
        needDeleteHelper = true;
    }
    jmethodID mid = env->GetStaticMethodID(helperCls, "show", "(Ljava/lang/String;Ljava/lang/String;)V");
    if (!mid) {
        env->ExceptionClear();
        if (needDeleteHelper) env->DeleteLocalRef(helperCls);
        return;
    }
    jstring jTitle = utf8_to_jstring(env, title.data(), title.size());
    jstring jBody = utf8_to_jstring(env, body.data(), body.size());
    env->CallStaticVoidMethod(helperCls, mid, jTitle, jBody);
    if (env->ExceptionCheck()) {
        env->ExceptionDescribe();
        env->ExceptionClear();
    }
    if (jTitle) env->DeleteLocalRef(jTitle);
    if (jBody) env->DeleteLocalRef(jBody);
    if (needDeleteHelper) env->DeleteLocalRef(helperCls);
}

// The core owns these bytes only during this call. Java copies them and queues
// notification work, keeping Android APIs and PTY replies outside the VT lock.
static void on_kitty_notification(GhosttyTerminal, void* userdata, const GhosttyTerminalKittyNotification* chunk) {
    auto* session = static_cast<NativeSession*>(userdata);
    if (!session || !session->java_callback || !chunk || chunk->metadata.len > 2048 || chunk->payload.len > 4096) return;
    JNIEnv* env = get_jni_env();
    if (!env) return;
    jbyteArray metadata = env->NewByteArray(static_cast<jsize>(chunk->metadata.len));
    jbyteArray payload = metadata ? env->NewByteArray(static_cast<jsize>(chunk->payload.len)) : nullptr;
    jclass cls = nullptr;
    if (metadata && payload) {
        if (chunk->metadata.len) env->SetByteArrayRegion(metadata, 0, chunk->metadata.len, reinterpret_cast<const jbyte*>(chunk->metadata.ptr));
        if (chunk->payload.len) env->SetByteArrayRegion(payload, 0, chunk->payload.len, reinterpret_cast<const jbyte*>(chunk->payload.ptr));
        cls = env->GetObjectClass(session->java_callback);
        jmethodID mid = cls ? env->GetMethodID(cls, "onKittyNotification", "([B[B)[B") : nullptr;
        if (mid && !env->ExceptionCheck()) {
            auto reply = static_cast<jbyteArray>(env->CallObjectMethod(session->java_callback, mid, metadata, payload));
            if (reply && !env->ExceptionCheck()) {
                jsize len = env->GetArrayLength(reply);
                if (len > 0 && len <= 1024) {
                    jbyte* data = env->GetByteArrayElements(reply, nullptr);
                    if (data) {
                        on_write_pty(session->terminal, session, reinterpret_cast<uint8_t*>(data), len);
                        env->ReleaseByteArrayElements(reply, data, JNI_ABORT);
                    }
                }
                env->DeleteLocalRef(reply);
            }
        }
    }
    if (env->ExceptionCheck()) env->ExceptionClear();
    if (cls) env->DeleteLocalRef(cls);
    if (metadata) env->DeleteLocalRef(metadata);
    if (payload) env->DeleteLocalRef(payload);
}

static int throw_exception(JNIEnv* env, const char* msg) {
    jclass cls = env->FindClass("java/lang/RuntimeException");
    if (cls) {
        env->ThrowNew(cls, msg);
        env->DeleteLocalRef(cls);
    }
    return -1;
}

static void destroy_session_resources(JNIEnv* env, NativeSession* session) {
    if (!session) return;
    if (session->ptm_fd >= 0) {
        close(session->ptm_fd);
        session->ptm_fd = -1;
    }
    if (session->wake_fd >= 0) {
        close(session->wake_fd);
        session->wake_fd = -1;
    }
    if (session->mouse_event) { ghostty_mouse_event_free(session->mouse_event); session->mouse_event = nullptr; }
    if (session->mouse_encoder) { ghostty_mouse_encoder_free(session->mouse_encoder); session->mouse_encoder = nullptr; }
    if (session->key_event) { ghostty_key_event_free(session->key_event); session->key_event = nullptr; }
    if (session->key_encoder) { ghostty_key_encoder_free(session->key_encoder); session->key_encoder = nullptr; }
    if (session->row_cells) { ghostty_render_state_row_cells_free(session->row_cells); session->row_cells = nullptr; }
    if (session->row_it) { ghostty_render_state_row_iterator_free(session->row_it); session->row_it = nullptr; }
    if (session->kitty_placement_it) {
        ghostty_kitty_graphics_placement_iterator_free(session->kitty_placement_it);
        session->kitty_placement_it = nullptr;
    }
    if (env) {
        for (auto& cache : session->kitty_bitmap_cache) {
            if (cache.bitmap) env->DeleteGlobalRef(cache.bitmap);
        }
    }
    session->kitty_bitmap_cache.clear();
    if (session->render_state) { ghostty_render_state_free(session->render_state); session->render_state = nullptr; }
    if (session->terminal) { ghostty_terminal_free(session->terminal); session->terminal = nullptr; }
    if (env && session->java_callback) {
        env->DeleteGlobalRef(session->java_callback);
        session->java_callback = nullptr;
    }
}

extern "C" {

JNIEXPORT jint JNI_OnLoad(JavaVM* vm, void* reserved) {
    (void)reserved;
    g_jvm = vm;
    JNIEnv* env = nullptr;
    if (vm->GetEnv((void**)&env, JNI_VERSION_1_6) == JNI_OK && env) {
        jclass local = env->FindClass("com/tinyhack/ssh/util/DesktopNotificationHelper");
        if (local) {
            g_desktopNotifyHelperCls = (jclass)env->NewGlobalRef(local);
            env->DeleteLocalRef(local);
            LOGI("Cached DesktopNotificationHelper class");
        } else {
            env->ExceptionClear();
            LOGI("Failed to cache DesktopNotificationHelper class in JNI_OnLoad");
        }

        jclass rfCls = env->FindClass("com/tinyhack/ssh/terminal/RenderFrame");
        if (rfCls) {
            g_rf.ownerSessionPtr = env->GetFieldID(rfCls, "ownerSessionPtr", "J");
            g_rf.cols = env->GetFieldID(rfCls, "cols", "I");
            g_rf.rows = env->GetFieldID(rfCls, "rows", "I");
            g_rf.cursorX = env->GetFieldID(rfCls, "cursorX", "I");
            g_rf.cursorY = env->GetFieldID(rfCls, "cursorY", "I");
            g_rf.cursorStyle = env->GetFieldID(rfCls, "cursorStyle", "I");
            g_rf.cursorVisible = env->GetFieldID(rfCls, "cursorVisible", "Z");
            g_rf.cursorBlinking = env->GetFieldID(rfCls, "cursorBlinking", "Z");
            g_rf.defaultBgColor = env->GetFieldID(rfCls, "defaultBgColor", "I");
            g_rf.defaultFgColor = env->GetFieldID(rfCls, "defaultFgColor", "I");
            g_rf.cursorColor = env->GetFieldID(rfCls, "cursorColor", "I");
            g_rf.hasCursorColor = env->GetFieldID(rfCls, "hasCursorColor", "Z");
            g_rf.isDirty = env->GetFieldID(rfCls, "isDirty", "Z");
            g_rf.altScreenActive = env->GetFieldID(rfCls, "altScreenActive", "Z");
            g_rf.kittyKeyboardFlags = env->GetFieldID(rfCls, "kittyKeyboardFlags", "I");
            g_rf.scrollTotal = env->GetFieldID(rfCls, "scrollTotal", "J");
            g_rf.scrollOffset = env->GetFieldID(rfCls, "scrollOffset", "J");
            g_rf.scrollLen = env->GetFieldID(rfCls, "scrollLen", "J");
            g_rf.palette = env->GetFieldID(rfCls, "palette", "[I");
            g_rf.kittyPlacementCount = env->GetFieldID(rfCls, "kittyPlacementCount", "I");
            g_rf.kittyBitmaps = env->GetFieldID(rfCls, "kittyBitmaps", "[Landroid/graphics/Bitmap;");
            const char* kittyNames[10] = {
                "kittyImageIds", "kittyDstLeft", "kittyDstTop", "kittyDstWidth",
                "kittyDstHeight", "kittySrcLeft", "kittySrcTop", "kittySrcWidth",
                "kittySrcHeight", "kittyZ"
            };
            bool ok = g_rf.ownerSessionPtr && g_rf.cols && g_rf.rows && g_rf.cursorX && g_rf.cursorY &&
                      g_rf.cursorStyle && g_rf.cursorVisible && g_rf.cursorBlinking && g_rf.defaultBgColor &&
                      g_rf.defaultFgColor && g_rf.cursorColor && g_rf.hasCursorColor && g_rf.isDirty &&
                      g_rf.altScreenActive && g_rf.kittyKeyboardFlags && g_rf.scrollTotal &&
                      g_rf.scrollOffset && g_rf.scrollLen && g_rf.palette && g_rf.kittyPlacementCount &&
                      g_rf.kittyBitmaps;
            for (int i = 0; i < 10; i++) {
                g_rf.kittyArrays[i] = env->GetFieldID(rfCls, kittyNames[i], "[I");
                ok = ok && g_rf.kittyArrays[i];
            }
            if (env->ExceptionCheck()) {
                env->ExceptionClear();
                ok = false;
            }
            g_rf.valid = ok;
            env->DeleteLocalRef(rfCls);
        } else {
            env->ExceptionClear();
        }

        jclass cbCls = env->FindClass("com/tinyhack/ssh/terminal/SessionCallback");
        if (cbCls) {
            g_cb.onDataAvailable = env->GetMethodID(cbCls, "onDataAvailable", "()V");
            g_cb.onTitleChanged = env->GetMethodID(cbCls, "onTitleChanged", "(Ljava/lang/String;)V");
            g_cb.onBell = env->GetMethodID(cbCls, "onBell", "()V");
            g_cb.onClipboardWrite = env->GetMethodID(cbCls, "onClipboardWrite", "(Ljava/lang/String;)V");
            g_cb.onKittyNotification = env->GetMethodID(cbCls, "onKittyNotification", "([B[B)[B");
            if (env->ExceptionCheck()) {
                env->ExceptionClear();
            } else {
                g_cb.valid = true;
            }
            env->DeleteLocalRef(cbCls);
        } else {
            env->ExceptionClear();
        }
    }
    LOGI("Ghostty JNI loaded successfully");
    return JNI_VERSION_1_6;
}

JNIEXPORT jlong JNICALL
Java_com_tinyhack_ssh_terminal_NativeBridge_nativeCreateSession(
    JNIEnv* env, jclass clazz,
    jstring jfiles_dir, jstring jcmd, jstring jcwd,
    jobjectArray jargv, jobjectArray jenvp,
    jint rows, jint cols,
    jint cell_width, jint cell_height,
    jboolean jkitty_graphics_enabled,
    jobject jcallback)
{
    (void)clazz;
    const char* files_chars = env->GetStringUTFChars(jfiles_dir, nullptr);
    if (!files_chars) return 0;
    const std::string files_dir(files_chars);
    env->ReleaseStringUTFChars(jfiles_dir, files_chars);
    auto* session = new NativeSession();
    session->rows = static_cast<uint16_t>(rows > 0 ? rows : 24);
    session->cols = static_cast<uint16_t>(cols > 0 ? cols : 80);
    session->cell_width = static_cast<uint32_t>(cell_width > 0 ? cell_width : 10);
    session->cell_height = static_cast<uint32_t>(cell_height > 0 ? cell_height : 20);

    if (jcallback) {
        session->java_callback = env->NewGlobalRef(jcallback);
    }

    // Initialize Ghostty terminal
    GhosttyResult res = ghostty_terminal_new(nullptr, &session->terminal, session->cols, session->rows);
    if (res != GHOSTTY_SUCCESS) {
        LOGE("Failed to create Ghostty terminal: %d", res);
        destroy_session_resources(env, session);
        delete session;
        throw_exception(env, "Failed to create Ghostty terminal");
        return 0;
    }

    const bool kitty_graphics_enabled = jkitty_graphics_enabled == JNI_TRUE;
    // A zero budget leaves Kitty graphics disabled in the VT core. When the
    // profile explicitly enables it, use a modest per-session budget to keep
    // hostile terminal output from exhausting the app process.
    if (kitty_graphics_enabled) {
        uint64_t kitty_image_storage_limit = 32ULL * 1024ULL * 1024ULL;
        ghostty_terminal_set(
            session->terminal, GHOSTTY_TERMINAL_OPT_KITTY_IMAGE_STORAGE_LIMIT,
            &kitty_image_storage_limit);
    }

    // Configure terminal effects & callbacks
    ghostty_terminal_set(session->terminal, GHOSTTY_TERMINAL_OPT_USERDATA, session);
    GhosttyTerminalWritePtyFn write_fn = on_write_pty;
    ghostty_terminal_set(session->terminal, GHOSTTY_TERMINAL_OPT_WRITE_PTY, reinterpret_cast<const void*>(write_fn));
    GhosttyTerminalTitleChangedFn title_fn = on_title_changed;
    ghostty_terminal_set(session->terminal, GHOSTTY_TERMINAL_OPT_TITLE_CHANGED, reinterpret_cast<const void*>(title_fn));
    GhosttyTerminalBellFn bell_fn = on_bell;
    ghostty_terminal_set(session->terminal, GHOSTTY_TERMINAL_OPT_BELL, reinterpret_cast<const void*>(bell_fn));
    GhosttyTerminalClipboardWriteFn clip_fn = on_clipboard_write;
    ghostty_terminal_set(session->terminal, GHOSTTY_TERMINAL_OPT_CLIPBOARD_WRITE, reinterpret_cast<const void*>(clip_fn));
    GhosttyTerminalDesktopNotificationFn notify_fn = on_desktop_notification;
    ghostty_terminal_set(session->terminal, GHOSTTY_TERMINAL_OPT_DESKTOP_NOTIFICATION, reinterpret_cast<const void*>(notify_fn));

    GhosttyTerminalKittyNotificationFn kitty_notify_fn = on_kitty_notification;
    ghostty_terminal_set(session->terminal, GHOSTTY_TERMINAL_OPT_KITTY_NOTIFICATION, reinterpret_cast<const void*>(kitty_notify_fn));

    // Initialize Render State
    ghostty_render_state_new(nullptr, &session->render_state);
    ghostty_render_state_row_iterator_new(nullptr, &session->row_it);
    ghostty_render_state_row_cells_new(nullptr, &session->row_cells);

    // Initialize Key Encoder
    ghostty_key_encoder_new(nullptr, &session->key_encoder);
    ghostty_key_event_new(nullptr, &session->key_event);

    // Initialize Mouse Encoder
    ghostty_mouse_encoder_new(nullptr, &session->mouse_encoder);
    ghostty_mouse_event_new(nullptr, &session->mouse_event);

    // Create PTY master
    session->ptm_fd = open("/dev/ptmx", O_RDWR | O_CLOEXEC | O_NOCTTY);
    if (session->ptm_fd < 0) {
        LOGE("Failed to open /dev/ptmx");
        destroy_session_resources(env, session);
        delete session;
        throw_exception(env, "Cannot open /dev/ptmx");
        return 0;
    }

    session->wake_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);

    char devname[64];
    if (grantpt(session->ptm_fd) || unlockpt(session->ptm_fd) || ptsname_r(session->ptm_fd, devname, sizeof(devname)) != 0) {
        LOGE("Failed to grantpt/unlockpt/ptsname_r");
        destroy_session_resources(env, session);
        delete session;
        throw_exception(env, "Cannot setup pty permissions");
        return 0;
    }

    // Configure termios
    struct termios tios;
    tcgetattr(session->ptm_fd, &tios);
    tios.c_iflag |= IUTF8;
    tios.c_iflag &= ~(IXON | IXOFF);
    tcsetattr(session->ptm_fd, TCSANOW, &tios);

    // Set initial winsize
    struct winsize sz;
    memset(&sz, 0, sizeof(sz));
    sz.ws_row = session->rows;
    sz.ws_col = session->cols;
    sz.ws_xpixel = session->cols * cell_width;
    sz.ws_ypixel = session->rows * cell_height;
    ioctl(session->ptm_fd, TIOCSWINSZ, &sz);

    // Prepare command and cwd strings
    const std::string home_dir = files_dir + "/home";
    const std::string prefix = files_dir + "/usr";
    const std::string bash_path = prefix + "/bin/bash";
    std::string default_shell = "/system/bin/sh";
    bool is_default_bash = false;
    if (!jcmd && access(bash_path.c_str(), X_OK) == 0) {
        default_shell = bash_path;
        is_default_bash = true;
    }
    const char* cmd_str = jcmd ? env->GetStringUTFChars(jcmd, nullptr) : default_shell.c_str();
    const char* cwd_str = jcwd ? env->GetStringUTFChars(jcwd, nullptr) : home_dir.c_str();

    // Prepare argv
    std::vector<char*> argv_list;
    if (jargv) {
        jsize argc = env->GetArrayLength(jargv);
        for (jsize i = 0; i < argc; ++i) {
            jstring js = (jstring)env->GetObjectArrayElement(jargv, i);
            if (js) {
                const char* s = env->GetStringUTFChars(js, nullptr);
                argv_list.push_back(strdup(s));
                env->ReleaseStringUTFChars(js, s);
                env->DeleteLocalRef(js);
            }
        }
    }
    if (argv_list.empty()) {
        if (is_default_bash) {
            argv_list.push_back(strdup("bash"));
            argv_list.push_back(strdup("-l"));
        } else {
            argv_list.push_back(strdup(cmd_str));
        }
    }
    argv_list.push_back(nullptr);

    // Prepare envp
    std::vector<char*> envp_list;
    if (jenvp) {
        jsize envc = env->GetArrayLength(jenvp);
        for (jsize i = 0; i < envc; ++i) {
            jstring js = (jstring)env->GetObjectArrayElement(jenvp, i);
            if (js) {
                const char* s = env->GetStringUTFChars(js, nullptr);
                envp_list.push_back(strdup(s));
                env->ReleaseStringUTFChars(js, s);
                env->DeleteLocalRef(js);
            }
        }
    }
    // Only advertise the Kitty protocol for profiles that opted into its
    // memory and remote-output surface. Standard profiles use ubiquitous
    // xterm-256color capabilities.
    envp_list.push_back(strdup(kitty_graphics_enabled ? "TERM=xterm-kitty" : "TERM=xterm-256color"));
    envp_list.push_back(strdup("TERM_PROGRAM=ghostty"));
    envp_list.push_back(strdup(("GHOSTTY_BIN_DIR=" + prefix + "/bin").c_str()));
    envp_list.push_back(strdup(("TERMINFO=" + prefix + "/share/terminfo").c_str()));
    envp_list.push_back(strdup("COLORTERM=truecolor"));
    envp_list.push_back(strdup("LANG=en_US.UTF-8"));
    envp_list.push_back(strdup(("SHELL=" + bash_path).c_str()));
    envp_list.push_back(strdup(("PATH=" + prefix + "/bin:/system/bin:/system/xbin").c_str()));
    envp_list.push_back(strdup(("HOME=" + home_dir).c_str()));
    envp_list.push_back(strdup(("PREFIX=" + prefix).c_str()));
    envp_list.push_back(strdup(("TMPDIR=" + prefix + "/tmp").c_str()));
    envp_list.push_back(nullptr);

    pid_t pid = fork();
    if (pid < 0) {
        LOGE("fork() failed");
        for (char* s : argv_list) free(s);
        for (char* s : envp_list) free(s);
        if (jcmd) env->ReleaseStringUTFChars(jcmd, cmd_str);
        if (jcwd) env->ReleaseStringUTFChars(jcwd, cwd_str);
        destroy_session_resources(env, session);
        delete session;
        throw_exception(env, "fork failed");
        return 0;
    } else if (pid == 0) {
        // In Child Process (strictly async-signal-safe calls only)
        sigset_t signals_to_unblock;
        sigfillset(&signals_to_unblock);
        sigprocmask(SIG_UNBLOCK, &signals_to_unblock, nullptr);

        close(session->ptm_fd);
        if (session->wake_fd >= 0) close(session->wake_fd);
        setsid();

        int pts = open(devname, O_RDWR);
        if (pts < 0) {
            _exit(127);
        }

        dup2(pts, 0);
        dup2(pts, 1);
        dup2(pts, 2);
        if (pts > 2) close(pts);

        // Close inherited fds above stderr using async-signal-safe syscall
#ifdef __NR_close_range
        if (syscall(__NR_close_range, 3U, ~0U, 0U) != 0)
#endif
        {
            long max_fd = sysconf(_SC_OPEN_MAX);
            if (max_fd < 0 || max_fd > 4096) max_fd = 1024;
            for (int fd = 3; fd < static_cast<int>(max_fd); fd++) {
                close(fd);
            }
        }

        if (cwd_str && chdir(cwd_str) != 0) {
            if (chdir(home_dir.c_str()) != 0) { /* ignore */ }
        }

        execve(cmd_str, argv_list.data(), envp_list.data());
        // Fallback to /system/bin/sh if execve failed
        const char* sh_argv[] = {"/system/bin/sh", nullptr};
        execve("/system/bin/sh", const_cast<char* const*>(sh_argv), envp_list.data());
        _exit(127);
    }

    // In Parent Process
    session->child_pid = pid;

    // Free temporary string lists
    for (char* s : argv_list) free(s);
    for (char* s : envp_list) free(s);
    if (jcmd) env->ReleaseStringUTFChars(jcmd, cmd_str);
    if (jcwd) env->ReleaseStringUTFChars(jcwd, cwd_str);

    // Start background reader thread in C++
    if (pthread_create(&session->read_thread, nullptr, pty_read_loop, session) != 0) {
        session->read_thread = 0;
        kill(session->child_pid, SIGHUP);
        destroy_session_resources(env, session);
        delete session;
        throw_exception(env, "Failed to start PTY reader thread");
        return 0;
    }

    LOGI("Spawned terminal process pid=%d ptm_fd=%d", session->child_pid, session->ptm_fd);
    return reinterpret_cast<jlong>(session);
}

JNIEXPORT jint JNICALL
Java_com_tinyhack_ssh_terminal_NativeBridge_nativeGetPtmFd(
    JNIEnv* env, jclass clazz, jlong sessionPtr)
{
    (void)env; (void)clazz;
    auto* session = reinterpret_cast<NativeSession*>(sessionPtr);
    return session ? session->ptm_fd : -1;
}

JNIEXPORT jint JNICALL
Java_com_tinyhack_ssh_terminal_NativeBridge_nativeGetChildPid(
    JNIEnv* env, jclass clazz, jlong sessionPtr)
{
    (void)env; (void)clazz;
    auto* session = reinterpret_cast<NativeSession*>(sessionPtr);
    return session ? session->child_pid : -1;
}

JNIEXPORT void JNICALL
Java_com_tinyhack_ssh_terminal_NativeBridge_nativeWritePty(
    JNIEnv* env, jclass clazz, jlong sessionPtr,
    jbyteArray jdata, jint offset, jint length)
{
    (void)clazz;
    auto* session = reinterpret_cast<NativeSession*>(sessionPtr);
    if (!session || session->is_closed.load() || session->ptm_fd < 0 || !jdata || length <= 0) return;
    const jsize array_length = env->GetArrayLength(jdata);
    if (offset < 0 || length > array_length || offset > array_length - length) return;

    jbyte* bytes = env->GetByteArrayElements(jdata, nullptr);
    if (bytes) {
        write(session->ptm_fd, bytes + offset, length);
        env->ReleaseByteArrayElements(jdata, bytes, JNI_ABORT);
    }
}

JNIEXPORT void JNICALL
Java_com_tinyhack_ssh_terminal_NativeBridge_nativeFeedVt(
    JNIEnv* env, jclass clazz, jlong sessionPtr,
    jbyteArray jdata, jint offset, jint length)
{
    (void)clazz;
    auto* session = reinterpret_cast<NativeSession*>(sessionPtr);
    if (!session || session->is_closed.load() || !session->terminal || !jdata || length <= 0) return;
    const jsize array_length = env->GetArrayLength(jdata);
    if (offset < 0 || length > array_length || offset > array_length - length) return;

    jbyte* bytes = env->GetByteArrayElements(jdata, nullptr);
    if (bytes) {
        std::lock_guard<std::mutex> lock(session->session_mutex);
        ghostty_terminal_vt_write(session->terminal, reinterpret_cast<const uint8_t*>(bytes + offset), length);
        env->ReleaseByteArrayElements(jdata, bytes, JNI_ABORT);
    }
}

JNIEXPORT void JNICALL
Java_com_tinyhack_ssh_terminal_NativeBridge_nativeResize(
    JNIEnv* env, jclass clazz, jlong sessionPtr,
    jint rows, jint cols, jint cell_width, jint cell_height)
{
    (void)env; (void)clazz;
    auto* session = reinterpret_cast<NativeSession*>(sessionPtr);
    if (!session || session->is_closed.load()) return;

    std::lock_guard<std::mutex> lock(session->session_mutex);
    session->rows = static_cast<uint16_t>(rows > 0 ? rows : 24);
    session->cols = static_cast<uint16_t>(cols > 0 ? cols : 80);
    session->cell_width = static_cast<uint32_t>(cell_width > 0 ? cell_width : 10);
    session->cell_height = static_cast<uint32_t>(cell_height > 0 ? cell_height : 20);

    if (session->ptm_fd >= 0) {
        struct winsize sz;
        memset(&sz, 0, sizeof(sz));
        sz.ws_row = session->rows;
        sz.ws_col = session->cols;
        sz.ws_xpixel = session->cols * session->cell_width;
        sz.ws_ypixel = session->rows * session->cell_height;
        ioctl(session->ptm_fd, TIOCSWINSZ, &sz);
    }

    if (session->terminal) {
        ghostty_terminal_resize(session->terminal, session->cols, session->rows, session->cell_width, session->cell_height);
    }
}

JNIEXPORT void JNICALL
Java_com_tinyhack_ssh_terminal_NativeBridge_nativeScroll(
    JNIEnv* env, jclass clazz, jlong sessionPtr,
    jint type, jint deltaOrRow)
{
    (void)env; (void)clazz;
    auto* session = reinterpret_cast<NativeSession*>(sessionPtr);
    if (!session || session->is_closed.load() || !session->terminal) return;

    std::lock_guard<std::mutex> lock(session->session_mutex);
    GhosttyTerminalScrollViewport vp;
    memset(&vp, 0, sizeof(vp));
    switch (type) {
        case 0: // TOP
            vp.tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_TOP;
            break;
        case 1: // BOTTOM
            vp.tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_BOTTOM;
            break;
        case 2: // DELTA
            vp.tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_DELTA;
            vp.value.delta = deltaOrRow;
            break;
        case 3: // ROW
            vp.tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_ROW;
            vp.value.row = static_cast<size_t>(deltaOrRow >= 0 ? deltaOrRow : 0);
            break;
        default:
            vp.tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_BOTTOM;
            break;
    }
    ghostty_terminal_scroll_viewport(session->terminal, vp);
}

JNIEXPORT void JNICALL
Java_com_tinyhack_ssh_terminal_NativeBridge_nativeWriteKey(
    JNIEnv* env, jclass clazz, jlong sessionPtr,
    jint ghosttyKey, jint action, jint mods, jstring jtext)
{
    (void)clazz;
    auto* session = reinterpret_cast<NativeSession*>(sessionPtr);
    if (!session || session->is_closed.load() || session->ptm_fd < 0) return;

    const char* utf8_text = jtext ? env->GetStringUTFChars(jtext, nullptr) : nullptr;
    size_t utf8_len = utf8_text ? strlen(utf8_text) : 0;


    std::lock_guard<std::mutex> lock(session->session_mutex);
    if (ghosttyKey == GHOSTTY_KEY_BACKSPACE && mods == 0) {
        char del = 0x7f;
        write_all(session->ptm_fd, &del, 1);
        if (utf8_text) env->ReleaseStringUTFChars(jtext, utf8_text);
        return;
    }

    // Direct legacy write for CTRL/ALT + single character. The vendored key
    // encoder is text-passthrough and would either emit the plain letter or
    // a kitty CSI-u sequence, neither of which legacy programs understand.
    // Terminals send Ctrl+<char> as the C0 control byte (ESC-prefixed when
    // ALT is also held), so write that straight to the pty.
    if (utf8_text && utf8_len == 1 &&
        ((mods & (GHOSTTY_MODS_CTRL | GHOSTTY_MODS_ALT)) != 0)) {
        bool alt = (mods & GHOSTTY_MODS_ALT) != 0;
        bool ctrl = (mods & GHOSTTY_MODS_CTRL) != 0;
        int code = -1;
        char c = utf8_text[0];
        if (ctrl) {
            if (c >= '@' && c <= '_') code = c - '@';
            else if (c >= 'a' && c <= 'z') code = c - 'a' + 1;
            else if (c == ' ') code = 0;
            else if (c == '?') code = 127;
            else if (c == '/') code = 31;
        }
        if (code >= 0 || (alt && !ctrl)) {
            char seq[2];
            size_t seq_len = 0;
            if (alt) seq[seq_len++] = 0x1b;
            seq[seq_len++] = (code >= 0) ? static_cast<char>(code) : c;
            write_all(session->ptm_fd, seq, seq_len);
            if (utf8_text) env->ReleaseStringUTFChars(jtext, utf8_text);
            return;
        }
        // Unmapped ctrl char (e.g. digit): fall through to encoder as-is
    }

    if (session->key_encoder && session->key_event && session->terminal) {
        ghostty_key_encoder_set_from_terminal(session->key_encoder, session->terminal);

        ghostty_key_event_set_key(session->key_event, static_cast<GhosttyKey>(ghosttyKey));
        ghostty_key_event_set_action(session->key_event, static_cast<GhosttyKeyAction>(action));
        ghostty_key_event_set_mods(session->key_event, static_cast<GhosttyMods>(mods));
        // The event borrows the text; it is cleared again after encoding,
        // before utf8_text is released.
        GhosttyString utf8 = {reinterpret_cast<const uint8_t*>(utf8_text),
                              utf8_text ? static_cast<size_t>(utf8_len) : 0};
        ghostty_key_event_set_utf8(session->key_event, utf8);

        uint8_t buf[128];
        size_t written = 0;
        GhosttyResult res = ghostty_key_encoder_encode(session->key_encoder, session->key_event, buf, sizeof(buf), &written);
        ghostty_key_event_set_utf8(session->key_event, GhosttyString{});

        if (res == GHOSTTY_SUCCESS && written > 0) {
            write_all(session->ptm_fd, buf, written);
        } else if (utf8_text && utf8_len > 0) {
            // Direct text fallback
            write_all(session->ptm_fd, utf8_text, utf8_len);
        }
    } else if (utf8_text && utf8_len > 0) {
        write_all(session->ptm_fd, utf8_text, utf8_len);
    }

    if (utf8_text) {
        env->ReleaseStringUTFChars(jtext, utf8_text);
    }
}

JNIEXPORT void JNICALL
Java_com_tinyhack_ssh_terminal_NativeBridge_nativeWritePaste(
    JNIEnv* env, jclass clazz, jlong sessionPtr, jbyteArray jtext)
{
    (void)clazz;
    auto* session = reinterpret_cast<NativeSession*>(sessionPtr);
    if (!session || session->is_closed.load() || session->ptm_fd < 0 || !jtext) return;

    const size_t len = static_cast<size_t>(env->GetArrayLength(jtext));
    if (len == 0) return;
    std::vector<char> text(len);
    env->GetByteArrayRegion(jtext, 0, static_cast<jsize>(len),
                           reinterpret_cast<jbyte*>(text.data()));
    if (env->ExceptionCheck()) return;
    std::lock_guard<std::mutex> lock(session->session_mutex);
    GhosttyTerminalModeConfig mode{GHOSTTY_MODE_BRACKETED_PASTE, false};
    ghostty_terminal_get(session->terminal, GHOSTTY_TERMINAL_DATA_MODE, &mode);
    std::vector<uint8_t> encoded(len + 12); // bracketed paste prefix and suffix
    size_t written = 0;
    GhosttyResult res = ghostty_paste_encode(text.data(), len, mode.value, encoded.data(),
                                             encoded.size(), &written);
    if (res == GHOSTTY_OUT_OF_SPACE && written > encoded.size()) {
        // The encoder reports the size it needs; encoding the (already
        // sanitized) data again gives the same result.
        encoded.resize(written);
        res = ghostty_paste_encode(text.data(), len, mode.value, encoded.data(),
                                   encoded.size(), &written);
    }
    if (res == GHOSTTY_SUCCESS) {
        size_t offset = 0;
        while (offset < written) {
            const ssize_t count = write(session->ptm_fd, encoded.data() + offset, written - offset);
            if (count < 0 && errno == EINTR) continue;
            if (count <= 0) break;
            offset += static_cast<size_t>(count);
        }
    }
}

static jobject create_argb_bitmap(JNIEnv* env, uint32_t width, uint32_t height) {
    jclass bitmap_cls = env->FindClass("android/graphics/Bitmap");
    jclass config_cls = env->FindClass("android/graphics/Bitmap$Config");
    if (!bitmap_cls || !config_cls) return nullptr;

    jfieldID argb_field = env->GetStaticFieldID(
        config_cls, "ARGB_8888", "Landroid/graphics/Bitmap$Config;");
    jmethodID create_method = env->GetStaticMethodID(
        bitmap_cls, "createBitmap",
        "(IILandroid/graphics/Bitmap$Config;)Landroid/graphics/Bitmap;");
    if (!argb_field || !create_method) {
        env->DeleteLocalRef(config_cls);
        env->DeleteLocalRef(bitmap_cls);
        return nullptr;
    }

    jobject config = env->GetStaticObjectField(config_cls, argb_field);
    jobject bitmap = env->CallStaticObjectMethod(
        bitmap_cls, create_method, static_cast<jint>(width),
        static_cast<jint>(height), config);
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        bitmap = nullptr;
    }
    if (config) env->DeleteLocalRef(config);
    env->DeleteLocalRef(config_cls);
    env->DeleteLocalRef(bitmap_cls);
    return bitmap;
}

static bool copy_kitty_pixels_to_bitmap(
    JNIEnv* env, jobject bitmap, const uint8_t* source, size_t source_len,
    uint32_t width, uint32_t height, GhosttyKittyImageFormat format)
{
    if (!bitmap || !source || width == 0 || height == 0) return false;

    size_t source_bpp = 0;
    switch (format) {
        case GHOSTTY_KITTY_IMAGE_FORMAT_RGBA: source_bpp = 4; break;
        case GHOSTTY_KITTY_IMAGE_FORMAT_RGB: source_bpp = 3; break;
        case GHOSTTY_KITTY_IMAGE_FORMAT_GRAY_ALPHA: source_bpp = 2; break;
        case GHOSTTY_KITTY_IMAGE_FORMAT_GRAY: source_bpp = 1; break;
        default: return false;
    }
    const size_t source_stride = static_cast<size_t>(width) * source_bpp;
    if (height > 0 && source_stride > source_len / height) return false;

    AndroidBitmapInfo info{};
    if (AndroidBitmap_getInfo(env, bitmap, &info) != ANDROID_BITMAP_RESULT_SUCCESS ||
        info.format != ANDROID_BITMAP_FORMAT_RGBA_8888 ||
        info.width != width || info.height != height) {
        return false;
    }

    void* raw_pixels = nullptr;
    if (AndroidBitmap_lockPixels(env, bitmap, &raw_pixels) != ANDROID_BITMAP_RESULT_SUCCESS) {
        return false;
    }

    auto* destination = static_cast<uint8_t*>(raw_pixels);
    for (uint32_t y = 0; y < height; y++) {
        const uint8_t* src = source + static_cast<size_t>(y) * source_stride;
        uint8_t* dst = destination + static_cast<size_t>(y) * info.stride;
        if (format == GHOSTTY_KITTY_IMAGE_FORMAT_RGBA) {
            memcpy(dst, src, static_cast<size_t>(width) * 4);
            continue;
        }
        for (uint32_t x = 0; x < width; x++) {
            if (format == GHOSTTY_KITTY_IMAGE_FORMAT_RGB) {
                dst[x * 4] = src[x * 3];
                dst[x * 4 + 1] = src[x * 3 + 1];
                dst[x * 4 + 2] = src[x * 3 + 2];
                dst[x * 4 + 3] = 0xFF;
            } else if (format == GHOSTTY_KITTY_IMAGE_FORMAT_GRAY_ALPHA) {
                dst[x * 4] = dst[x * 4 + 1] = dst[x * 4 + 2] = src[x * 2];
                dst[x * 4 + 3] = src[x * 2 + 1];
            } else {
                dst[x * 4] = dst[x * 4 + 1] = dst[x * 4 + 2] = src[x];
                dst[x * 4 + 3] = 0xFF;
            }
        }
    }
    AndroidBitmap_unlockPixels(env, bitmap);
    return true;
}

static KittyBitmapCache* bitmap_cache_for(
    JNIEnv* env, NativeSession* session, uint32_t image_id,
    uint32_t width, uint32_t height)
{
    constexpr uint64_t MAX_BITMAP_BYTES = 16ULL * 1024ULL * 1024ULL;
    constexpr uint32_t MAX_BITMAP_DIMENSION = 8192;
    const uint64_t bitmap_bytes = static_cast<uint64_t>(width) * height * 4ULL;
    if (width == 0 || height == 0 || width > MAX_BITMAP_DIMENSION
            || height > MAX_BITMAP_DIMENSION || bitmap_bytes > MAX_BITMAP_BYTES) {
        return nullptr;
    }
    KittyBitmapCache* cache = nullptr;
    for (auto& candidate : session->kitty_bitmap_cache) {
        if (candidate.image_id == image_id) {
            cache = &candidate;
            break;
        }
    }
    if (!cache) {
        // Two bounded bitmaps plus the 32 MiB VT store cap total Kitty memory
        // without allowing a stream of changing image IDs to retain old frames.
        if (session->kitty_bitmap_cache.size() >= 2) {
            if (session->kitty_bitmap_cache.front().bitmap) {
                env->DeleteGlobalRef(session->kitty_bitmap_cache.front().bitmap);
            }
            session->kitty_bitmap_cache.erase(session->kitty_bitmap_cache.begin());
        }
        session->kitty_bitmap_cache.emplace_back();
        cache = &session->kitty_bitmap_cache.back();
        cache->image_id = image_id;
    }
    if (cache->bitmap && (cache->width != width || cache->height != height)) {
        env->DeleteGlobalRef(cache->bitmap);
        cache->bitmap = nullptr;
        cache->generation = 0;
    }
    if (!cache->bitmap) {
        jobject local_bitmap = create_argb_bitmap(env, width, height);
        if (!local_bitmap) return nullptr;
        cache->bitmap = env->NewGlobalRef(local_bitmap);
        env->DeleteLocalRef(local_bitmap);
        if (!cache->bitmap) return nullptr;
        cache->width = width;
        cache->height = height;
    }
    return cache;
}

static void update_kitty_graphics(JNIEnv* env, NativeSession* session, jobject jFrame) {
    jclass frame_cls = g_rf.valid ? nullptr : env->GetObjectClass(jFrame);
    jfieldID count_field = g_rf.valid ? g_rf.kittyPlacementCount : env->GetFieldID(frame_cls, "kittyPlacementCount", "I");

    GhosttyKittyGraphics graphics = nullptr;
    GhosttyResult terminal_graphics_result = ghostty_terminal_get(
        session->terminal, GHOSTTY_TERMINAL_DATA_KITTY_GRAPHICS, &graphics);
    if (terminal_graphics_result != GHOSTTY_SUCCESS || !graphics) {
        if (frame_cls) env->DeleteLocalRef(frame_cls);
        return;
    }
    if (!session->kitty_placement_it &&
        ghostty_kitty_graphics_placement_iterator_new(
            nullptr, &session->kitty_placement_it) != GHOSTTY_SUCCESS) {
        if (frame_cls) env->DeleteLocalRef(frame_cls);
        return;
    }
    GhosttyResult iterator_result = ghostty_kitty_graphics_get(
            graphics, GHOSTTY_KITTY_GRAPHICS_DATA_PLACEMENT_ITERATOR,
            &session->kitty_placement_it);
    if (iterator_result != GHOSTTY_SUCCESS) {
        if (frame_cls) env->DeleteLocalRef(frame_cls);
        return;
    }

    jfieldID bitmaps_field = g_rf.valid ? g_rf.kittyBitmaps : env->GetFieldID(frame_cls, "kittyBitmaps", "[Landroid/graphics/Bitmap;");
    jobjectArray bitmaps = static_cast<jobjectArray>(env->GetObjectField(jFrame, bitmaps_field));
    const jsize capacity = bitmaps ? env->GetArrayLength(bitmaps) : 0;
    if (capacity <= 0) {
        if (bitmaps) env->DeleteLocalRef(bitmaps);
        if (frame_cls) env->DeleteLocalRef(frame_cls);
        return;
    }

    const char* names[] = {
        "kittyImageIds", "kittyDstLeft", "kittyDstTop", "kittyDstWidth",
        "kittyDstHeight", "kittySrcLeft", "kittySrcTop", "kittySrcWidth",
        "kittySrcHeight", "kittyZ"
    };
    jint values[10][16]{};
    jobject placement_bitmaps[16]{};
    bool incomplete_frame = false;
    int count = 0;
    while (count < capacity && count < 16 &&
           ghostty_kitty_graphics_placement_next(session->kitty_placement_it)) {
        uint32_t image_id = 0, x_offset = 0, y_offset = 0;
        int32_t z = 0;
        ghostty_kitty_graphics_placement_get(
            session->kitty_placement_it, GHOSTTY_KITTY_GRAPHICS_PLACEMENT_DATA_IMAGE_ID,
            &image_id);
        ghostty_kitty_graphics_placement_get(
            session->kitty_placement_it, GHOSTTY_KITTY_GRAPHICS_PLACEMENT_DATA_X_OFFSET,
            &x_offset);
        ghostty_kitty_graphics_placement_get(
            session->kitty_placement_it, GHOSTTY_KITTY_GRAPHICS_PLACEMENT_DATA_Y_OFFSET,
            &y_offset);
        ghostty_kitty_graphics_placement_get(
            session->kitty_placement_it, GHOSTTY_KITTY_GRAPHICS_PLACEMENT_DATA_Z, &z);

        GhosttyKittyGraphicsImage image = ghostty_kitty_graphics_image(graphics, image_id);
        if (!image) continue;
        GhosttyKittyGraphicsPlacementRenderInfo render_info =
            GHOSTTY_INIT_SIZED(GhosttyKittyGraphicsPlacementRenderInfo);
        GhosttyResult render_result = ghostty_kitty_graphics_placement_render_info(
                session->kitty_placement_it, image, session->terminal,
                &render_info);
        if (render_result != GHOSTTY_SUCCESS || !render_info.viewport_visible) {
            continue;
        }

        uint32_t width = 0, height = 0;
        uint64_t generation = 0;
        GhosttyString pixels = {};
        GhosttyKittyImageFormat format = GHOSTTY_KITTY_IMAGE_FORMAT_RGBA;
        ghostty_kitty_graphics_image_get(image, GHOSTTY_KITTY_GRAPHICS_IMAGE_DATA_WIDTH, &width);
        ghostty_kitty_graphics_image_get(image, GHOSTTY_KITTY_GRAPHICS_IMAGE_DATA_HEIGHT, &height);
        ghostty_kitty_graphics_image_get(image, GHOSTTY_KITTY_GRAPHICS_IMAGE_DATA_FORMAT, &format);
        ghostty_kitty_graphics_image_get(image, GHOSTTY_KITTY_GRAPHICS_IMAGE_DATA_GENERATION, &generation);
        if (ghostty_kitty_graphics_image_get(
                image, GHOSTTY_KITTY_GRAPHICS_IMAGE_DATA_PIXELS, &pixels) != GHOSTTY_SUCCESS ||
            !pixels.ptr || width == 0 || height == 0) {
            // A streamed image is visible in placement metadata before its
            // final chunk has arrived. Keep drawing the previous complete
            // frame instead of flashing to black between every update.
            incomplete_frame = true;
            continue;
        }

        KittyBitmapCache* cache = bitmap_cache_for(env, session, image_id, width, height);
        if (!cache) {
            incomplete_frame = true;
            continue;
        }
        if (cache->generation != generation) {
            if (!copy_kitty_pixels_to_bitmap(
                    env, cache->bitmap, pixels.ptr, pixels.len, width, height, format)) {
                incomplete_frame = true;
                continue;
            }
            cache->generation = generation;
        }

        // Hold a local ref so later cache evictions in this loop cannot UAF it.
        placement_bitmaps[count] = env->NewLocalRef(cache->bitmap);
        values[0][count] = static_cast<jint>(image_id);
        values[1][count] = render_info.viewport_col * static_cast<int32_t>(session->cell_width) +
                           static_cast<int32_t>(x_offset);
        values[2][count] = render_info.viewport_row * static_cast<int32_t>(session->cell_height) +
                           static_cast<int32_t>(y_offset);
        values[3][count] = static_cast<jint>(render_info.pixel_width);
        values[4][count] = static_cast<jint>(render_info.pixel_height);
        values[5][count] = static_cast<jint>(render_info.source_x);
        values[6][count] = static_cast<jint>(render_info.source_y);
        values[7][count] = static_cast<jint>(render_info.source_width);
        values[8][count] = static_cast<jint>(render_info.source_height);
        values[9][count] = static_cast<jint>(z);
        count++;
    }

    auto release_placement_refs = [&]() {
        for (int i = 0; i < count; i++) {
            if (placement_bitmaps[i]) {
                env->DeleteLocalRef(placement_bitmaps[i]);
                placement_bitmaps[i] = nullptr;
            }
        }
    };

    if (incomplete_frame) {
        release_placement_refs();
        env->DeleteLocalRef(bitmaps);
        if (frame_cls) env->DeleteLocalRef(frame_cls);
        return;
    }

    // Some producers remove the old placement before streaming the next
    // multi-megabyte frame. Retain the last complete bitmap while PTY bytes
    // are actively arriving, then allow a real delete/exit to clear shortly
    // after the stream goes quiet.
    jint previous_count = env->GetIntField(jFrame, count_field);
    if (count == 0 && previous_count > 0 &&
        monotonic_millis() - session->last_pty_activity_ms.load() < 1500) {
        release_placement_refs();
        env->DeleteLocalRef(bitmaps);
        if (frame_cls) env->DeleteLocalRef(frame_cls);
        return;
    }

    for (int i = 0; i < count; i++) {
        env->SetObjectArrayElement(bitmaps, i, placement_bitmaps[i]);
    }
    release_placement_refs();
    for (int i = count; i < capacity; i++) {
        env->SetObjectArrayElement(bitmaps, i, nullptr);
    }

    for (int i = 0; i < 10; i++) {
        jfieldID fid = g_rf.valid ? g_rf.kittyArrays[i] : env->GetFieldID(frame_cls, names[i], "[I");
        jintArray array = static_cast<jintArray>(env->GetObjectField(jFrame, fid));
        if (array) {
            if (count > 0) env->SetIntArrayRegion(array, 0, count, values[i]);
            env->DeleteLocalRef(array);
        }
    }
    env->SetIntField(jFrame, count_field, count);
    env->DeleteLocalRef(bitmaps);
    if (frame_cls) env->DeleteLocalRef(frame_cls);
}

JNIEXPORT jboolean JNICALL
Java_com_tinyhack_ssh_terminal_NativeBridge_nativeUpdateRender(
    JNIEnv* env, jclass clazz, jlong sessionPtr,
    jobject jFrame, jcharArray jChars, jintArray jFg, jintArray jBg, jintArray jStyle,
    jintArray jUnderlineStyle, jintArray jUnderlineColor, jintArray jCellSemantic, jintArray jRowSemantic, jbooleanArray jDirty)
{
    (void)clazz;
    auto* session = reinterpret_cast<NativeSession*>(sessionPtr);
    if (!session || session->is_closed.load() || !session->terminal || !session->render_state) {
        return JNI_FALSE;
    }

    std::lock_guard<std::mutex> lock(session->session_mutex);
    // Synchronized Output (DEC 2026): suspend rendering while mode is active
    {
        GhosttyTerminalModeConfig cfg = {};
        cfg.mode = GHOSTTY_MODE_SYNCHRONIZED_OUTPUT;
        GhosttyResult modeRes = ghostty_terminal_get(session->terminal, GHOSTTY_TERMINAL_DATA_MODE, &cfg);
        if (modeRes == GHOSTTY_SUCCESS && cfg.value) {
            return JNI_FALSE;
        }
    }
    GhosttyResult update_res = ghostty_render_state_update(session->render_state, session->terminal);
    if (update_res != GHOSTTY_SUCCESS) {
        return JNI_FALSE;
    }

    GhosttyRenderStateDirty dirty_state = GHOSTTY_RENDER_STATE_DIRTY_FALSE;
    ghostty_render_state_get(session->render_state, GHOSTTY_RENDER_STATE_DATA_DIRTY, &dirty_state);

    uint16_t cols = 0, rows = 0;
    ghostty_render_state_get(session->render_state, GHOSTTY_RENDER_STATE_DATA_COLS, &cols);
    ghostty_render_state_get(session->render_state, GHOSTTY_RENDER_STATE_DATA_ROWS, &rows);

    bool cursor_has_val = false;
    uint16_t cx = 0, cy = 0;
    ghostty_render_state_get(session->render_state, GHOSTTY_RENDER_STATE_DATA_CURSOR_VIEWPORT_HAS_VALUE, &cursor_has_val);
    if (cursor_has_val) {
        ghostty_render_state_get(session->render_state, GHOSTTY_RENDER_STATE_DATA_CURSOR_VIEWPORT_X, &cx);
        ghostty_render_state_get(session->render_state, GHOSTTY_RENDER_STATE_DATA_CURSOR_VIEWPORT_Y, &cy);
    }

    GhosttyCursorStyle cstyle = GHOSTTY_CURSOR_STYLE_BLOCK;
    ghostty_render_state_get(session->render_state, GHOSTTY_RENDER_STATE_DATA_CURSOR_VISUAL_STYLE, &cstyle);

    bool cvisible = true, cblink = false;
    ghostty_render_state_get(session->render_state, GHOSTTY_RENDER_STATE_DATA_CURSOR_VISIBLE, &cvisible);
    ghostty_render_state_get(session->render_state, GHOSTTY_RENDER_STATE_DATA_CURSOR_BLINKING, &cblink);

    GhosttyRenderStateColors colors = GHOSTTY_INIT_SIZED(GhosttyRenderStateColors);
    ghostty_render_state_get(session->render_state, GHOSTTY_RENDER_STATE_DATA_COLORS, &colors);

    int default_bg = 0xFF000000 | (colors.background.r << 16) | (colors.background.g << 8) | colors.background.b;
    int default_fg = 0xFF000000 | (colors.foreground.r << 16) | (colors.foreground.g << 8) | colors.foreground.b;

    if (default_fg == default_bg || (colors.foreground.r == 0 && colors.foreground.g == 0 && colors.foreground.b == 0)) {
        default_fg = 0xFFE0E0E0;
        default_bg = 0xFF181818;
    }
    int cursor_color = colors.cursor_has_value ? (0xFF000000 | (colors.cursor.r << 16) | (colors.cursor.g << 8) | colors.cursor.b) : default_fg;

    // Update fields in jFrame
    jclass frameCls = g_rf.valid ? nullptr : env->GetObjectClass(jFrame);
    auto rfField = [&](jfieldID cached, const char* name, const char* sig) -> jfieldID {
        return g_rf.valid ? cached : env->GetFieldID(frameCls, name, sig);
    };

    const jlong prevOwner = env->GetLongField(jFrame, rfField(g_rf.ownerSessionPtr, "ownerSessionPtr", "J"));
    const jint prevCols = env->GetIntField(jFrame, rfField(g_rf.cols, "cols", "I"));
    const jint prevRows = env->GetIntField(jFrame, rfField(g_rf.rows, "rows", "I"));
    const bool sameFrame = (prevOwner == sessionPtr && prevCols == static_cast<jint>(cols) && prevRows == static_cast<jint>(rows));

    env->SetIntField(jFrame, rfField(g_rf.cols, "cols", "I"), cols);
    env->SetIntField(jFrame, rfField(g_rf.rows, "rows", "I"), rows);
    env->SetIntField(jFrame, rfField(g_rf.cursorX, "cursorX", "I"), cx);
    env->SetIntField(jFrame, rfField(g_rf.cursorY, "cursorY", "I"), cy);
    env->SetIntField(jFrame, rfField(g_rf.cursorStyle, "cursorStyle", "I"), static_cast<int>(cstyle));
    env->SetBooleanField(jFrame, rfField(g_rf.cursorVisible, "cursorVisible", "Z"), cvisible);
    env->SetBooleanField(jFrame, rfField(g_rf.cursorBlinking, "cursorBlinking", "Z"), cblink);
    env->SetIntField(jFrame, rfField(g_rf.defaultBgColor, "defaultBgColor", "I"), default_bg);
    env->SetIntField(jFrame, rfField(g_rf.defaultFgColor, "defaultFgColor", "I"), default_fg);
    env->SetIntField(jFrame, rfField(g_rf.cursorColor, "cursorColor", "I"), cursor_color);
    env->SetBooleanField(jFrame, rfField(g_rf.hasCursorColor, "hasCursorColor", "Z"), colors.cursor_has_value);
    env->SetBooleanField(jFrame, rfField(g_rf.isDirty, "isDirty", "Z"), dirty_state != GHOSTTY_RENDER_STATE_DIRTY_FALSE);

    // Expose terminal interaction state so Java can react to alt-screen exits
    // (the kitty keyboard spec requires resetting keyboard flags then; some
    // TUIs forget to pop them, leaving the terminal in CSI-u mode).
    GhosttyTerminalScreen scr = GHOSTTY_TERMINAL_SCREEN_PRIMARY;
    ghostty_terminal_get(session->terminal, GHOSTTY_TERMINAL_DATA_ACTIVE_SCREEN, &scr);
    uint8_t kitty_flags = 0;
    ghostty_terminal_get(session->terminal, GHOSTTY_TERMINAL_DATA_KITTY_KEYBOARD_FLAGS, &kitty_flags);
    env->SetBooleanField(jFrame, rfField(g_rf.altScreenActive, "altScreenActive", "Z"),
                         scr == GHOSTTY_TERMINAL_SCREEN_ALTERNATE);
    env->SetIntField(jFrame, rfField(g_rf.kittyKeyboardFlags, "kittyKeyboardFlags", "I"), kitty_flags);

    // Viewport scrollbar state: lets the Java side detect viewport movement
    // (pin the view while a text selection is active) and position handles.
    GhosttyTerminalScrollbar scrollbar = {};
    ghostty_terminal_get(session->terminal, GHOSTTY_TERMINAL_DATA_SCROLLBAR, &scrollbar);
    env->SetLongField(jFrame, rfField(g_rf.scrollTotal, "scrollTotal", "J"), (jlong)scrollbar.total);
    env->SetLongField(jFrame, rfField(g_rf.scrollOffset, "scrollOffset", "J"), (jlong)scrollbar.offset);
    env->SetLongField(jFrame, rfField(g_rf.scrollLen, "scrollLen", "J"), (jlong)scrollbar.len);

    // Populate palette array only when dirty or first frame
    if (!sameFrame || dirty_state != GHOSTTY_RENDER_STATE_DIRTY_FALSE) {
        jintArray jPal = (jintArray)env->GetObjectField(jFrame, rfField(g_rf.palette, "palette", "[I"));
        if (jPal) {
            jint palBuf[256];
            for (int i = 0; i < 256; i++) {
                palBuf[i] = 0xFF000000 | (colors.palette[i].r << 16) | (colors.palette[i].g << 8) | colors.palette[i].b;
            }
            env->SetIntArrayRegion(jPal, 0, 256, palBuf);
            env->DeleteLocalRef(jPal);
        }
    }

    // Populate cell arrays (skip entirely if frame is clean and already owned by this session)
    const bool needCellCopy = !sameFrame || dirty_state != GHOSTTY_RENDER_STATE_DIRTY_FALSE;
    const jsize neededCells = static_cast<jsize>(rows) * static_cast<jsize>(cols);
    const jsize neededRows = static_cast<jsize>(rows);
    if (needCellCopy && jChars && jFg && jBg && jStyle && jDirty &&
        env->GetArrayLength(jChars) >= neededCells &&
        env->GetArrayLength(jFg) >= neededCells &&
        env->GetArrayLength(jBg) >= neededCells &&
        env->GetArrayLength(jStyle) >= neededCells &&
        env->GetArrayLength(jDirty) >= neededRows &&
        (!jUnderlineStyle || env->GetArrayLength(jUnderlineStyle) >= neededCells) &&
        (!jUnderlineColor || env->GetArrayLength(jUnderlineColor) >= neededCells) &&
        (!jCellSemantic || env->GetArrayLength(jCellSemantic) >= neededCells) &&
        (!jRowSemantic || env->GetArrayLength(jRowSemantic) >= neededRows)) {
        const bool partialSkipAllowed = sameFrame && dirty_state == GHOSTTY_RENDER_STATE_DIRTY_PARTIAL;
        jchar* charsPtr = (jchar*)env->GetPrimitiveArrayCritical(jChars, nullptr);
        jint* fgPtr = (jint*)env->GetPrimitiveArrayCritical(jFg, nullptr);
        jint* bgPtr = (jint*)env->GetPrimitiveArrayCritical(jBg, nullptr);
        jint* stylePtr = (jint*)env->GetPrimitiveArrayCritical(jStyle, nullptr);
        jint* ulStylePtr = jUnderlineStyle ? (jint*)env->GetPrimitiveArrayCritical(jUnderlineStyle, nullptr) : nullptr;
        jint* ulColorPtr = jUnderlineColor ? (jint*)env->GetPrimitiveArrayCritical(jUnderlineColor, nullptr) : nullptr;
        jint* cellSemPtr = jCellSemantic ? (jint*)env->GetPrimitiveArrayCritical(jCellSemantic, nullptr) : nullptr;
        jint* rowSemPtr = jRowSemantic ? (jint*)env->GetPrimitiveArrayCritical(jRowSemantic, nullptr) : nullptr;
        jboolean* dirtyPtr = (jboolean*)env->GetPrimitiveArrayCritical(jDirty, nullptr);

        if (charsPtr && fgPtr && bgPtr && stylePtr && dirtyPtr) {
            ghostty_render_state_get(session->render_state, GHOSTTY_RENDER_STATE_DATA_ROW_ITERATOR, &session->row_it);

            uint16_t r = 0;
            while (ghostty_render_state_row_iterator_next(session->row_it) && r < rows) {
                bool row_dirty = true;
                ghostty_render_state_row_get(session->row_it, GHOSTTY_RENDER_STATE_ROW_DATA_DIRTY, &row_dirty);
                dirtyPtr[r] = row_dirty ? JNI_TRUE : JNI_FALSE;
                if (partialSkipAllowed && !row_dirty) {
                    r++;
                    continue;
                }
                if (rowSemPtr) {
                    GhosttyRow rawRow = 0;
                    GhosttyRowSemanticPrompt rowPrompt = GHOSTTY_ROW_SEMANTIC_NONE;
                    if (ghostty_render_state_row_get(session->row_it, GHOSTTY_RENDER_STATE_ROW_DATA_RAW, &rawRow) == GHOSTTY_SUCCESS) {
                        ghostty_row_get(rawRow, GHOSTTY_ROW_DATA_SEMANTIC_PROMPT, &rowPrompt);
                    }
                    rowSemPtr[r] = (jint)rowPrompt;
                }

                ghostty_render_state_row_get(session->row_it, GHOSTTY_RENDER_STATE_ROW_DATA_CELLS, &session->row_cells);

                uint16_t c = 0;
                while (ghostty_render_state_row_cells_next(session->row_cells) && c < cols) {
                    size_t idx = static_cast<size_t>(r) * cols + c;

                    // Codepoint
                    uint32_t graphemes_len = 0;
                    ghostty_render_state_row_cells_get(session->row_cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_GRAPHEMES_LEN, &graphemes_len);
                    uint32_t cp = ' ';
                    if (graphemes_len > 0) {
                        // Only the base codepoint is drawn; OUT_OF_SPACE still
                        // fills the buffer, so a cap of 1 is enough.
                        uint32_t base = 0;
                        GhosttyCodepointBuffer graphemes = {&base, 1, 0};
                        GhosttyResult gres = ghostty_render_state_row_cells_get(
                            session->row_cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_GRAPHEMES_BUF, &graphemes);
                        if ((gres == GHOSTTY_SUCCESS || gres == GHOSTTY_OUT_OF_SPACE) && graphemes.len > 0) {
                            cp = base;
                        }
                    }
                    charsPtr[idx] = (cp <= 0xFFFF) ? static_cast<jchar>(cp) : static_cast<jchar>('?');
                    if (cp != ' ' && cp != 0 && r < 5 && c < 20) {
                        LOGD("Cell (%d,%d): cp=%u char='%c' fg=0x%08X bg=0x%08X", r, c, cp, (char)cp, (unsigned int)fgPtr[idx], (unsigned int)bgPtr[idx]);
                    }

                    // FG / BG
                    GhosttyColorRgb fg_rgb, bg_rgb;
                    bool has_fg = (ghostty_render_state_row_cells_get(session->row_cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_FG_COLOR, &fg_rgb) == GHOSTTY_SUCCESS);
                    bool has_bg = (ghostty_render_state_row_cells_get(session->row_cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_BG_COLOR, &bg_rgb) == GHOSTTY_SUCCESS);

                    fgPtr[idx] = has_fg ? (0xFF000000 | (fg_rgb.r << 16) | (fg_rgb.g << 8) | fg_rgb.b) : default_fg;
                    bgPtr[idx] = has_bg ? (0xFF000000 | (bg_rgb.r << 16) | (bg_rgb.g << 8) | bg_rgb.b) : default_bg;

                    // Style
                    int flags = 0;
                    int ulStyle = 0;
                    int ulColor = 0;
                    bool has_style = false;
                    ghostty_render_state_row_cells_get(session->row_cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_HAS_STYLING, &has_style);
                    if (has_style) {
                        GhosttyStyle st;
                        ghostty_style_default(&st);
                        ghostty_render_state_row_cells_get(session->row_cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_STYLE, &st);
                        // Java's flag bits differ from GhosttyStyleFlags; map them.
                        const int underline = GHOSTTY_STYLE_UNDERLINE(st);
                        if (st.flags & GHOSTTY_STYLE_FLAG_BOLD) flags |= (1 << 0);
                        if (st.flags & GHOSTTY_STYLE_FLAG_ITALIC) flags |= (1 << 1);
                        if (underline != GHOSTTY_SGR_UNDERLINE_NONE) flags |= (1 << 2);
                        if (st.flags & GHOSTTY_STYLE_FLAG_STRIKETHROUGH) flags |= (1 << 3);
                        if (st.flags & GHOSTTY_STYLE_FLAG_FAINT) flags |= (1 << 4);
                        if (st.flags & GHOSTTY_STYLE_FLAG_INVERSE) flags |= (1 << 5);
                        if (st.flags & GHOSTTY_STYLE_FLAG_BLINK) flags |= (1 << 6);
                        if (st.flags & GHOSTTY_STYLE_FLAG_INVISIBLE) flags |= (1 << 7);
                        ulStyle = underline;
                        if (st.underline_color.tag == GHOSTTY_STYLE_COLOR_PALETTE) {
                            GhosttyColorPaletteIndex pIdx = st.underline_color.value.palette;
                            GhosttyColorRgb rgb = colors.palette[pIdx];
                            ulColor = 0xFF000000 | (rgb.r << 16) | (rgb.g << 8) | rgb.b;
                        } else if (st.underline_color.tag == GHOSTTY_STYLE_COLOR_RGB) {
                            GhosttyColorRgb rgb = st.underline_color.value.rgb;
                            ulColor = 0xFF000000 | (rgb.r << 16) | (rgb.g << 8) | rgb.b;
                        }
                    }
                    bool selected = false;
                    ghostty_render_state_row_cells_get(session->row_cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_SELECTED, &selected);
                    if (selected) flags |= (1 << 8);

                    // OSC 8 hyperlink: expose as style bit 9 so Java can underline and handle taps
                    // and semantic content (OSC 133) for prompt navigation / copy output
                    GhosttyCell rawCell = 0;
                    bool hasRawCell = (ghostty_render_state_row_cells_get(session->row_cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_RAW, &rawCell) == GHOSTTY_SUCCESS);
                    bool hasHyperlink = false;
                    if (hasRawCell) {
                        ghostty_cell_get(rawCell, GHOSTTY_CELL_DATA_HAS_HYPERLINK, &hasHyperlink);
                        if (hasHyperlink) flags |= (1 << 9);
                    }
                    if (cellSemPtr) {
                        GhosttyCellSemanticContent sem = GHOSTTY_CELL_SEMANTIC_OUTPUT;
                        if (hasRawCell) {
                            ghostty_cell_get(rawCell, GHOSTTY_CELL_DATA_SEMANTIC_CONTENT, &sem);
                        }
                        cellSemPtr[idx] = (jint)sem;
                    }

                    stylePtr[idx] = flags;
                    if (ulStylePtr) ulStylePtr[idx] = ulStyle;
                    if (ulColorPtr) ulColorPtr[idx] = ulColor;
                    c++;
                }

                // Fill remainder of row if any
                for (; c < cols; c++) {
                    size_t idx = static_cast<size_t>(r) * cols + c;
                    charsPtr[idx] = ' ';
                    fgPtr[idx] = default_fg;
                    bgPtr[idx] = default_bg;
                    stylePtr[idx] = 0;
                    if (ulStylePtr) ulStylePtr[idx] = 0;
                    if (ulColorPtr) ulColorPtr[idx] = 0;
                    if (cellSemPtr) cellSemPtr[idx] = GHOSTTY_CELL_SEMANTIC_OUTPUT;
                }
                r++;
            }

            // Fill remainder of screen if any
            for (; r < rows; r++) {
                dirtyPtr[r] = JNI_FALSE;
                if (rowSemPtr) rowSemPtr[r] = GHOSTTY_ROW_SEMANTIC_NONE;
                for (uint16_t c = 0; c < cols; c++) {
                    size_t idx = static_cast<size_t>(r) * cols + c;
                    charsPtr[idx] = ' ';
                    fgPtr[idx] = default_fg;
                    bgPtr[idx] = default_bg;
                    stylePtr[idx] = 0;
                    if (ulStylePtr) ulStylePtr[idx] = 0;
                    if (ulColorPtr) ulColorPtr[idx] = 0;
                    if (cellSemPtr) cellSemPtr[idx] = GHOSTTY_CELL_SEMANTIC_OUTPUT;
                }
            }
        }

        if (dirtyPtr) env->ReleasePrimitiveArrayCritical(jDirty, dirtyPtr, 0);
        if (rowSemPtr) env->ReleasePrimitiveArrayCritical(jRowSemantic, rowSemPtr, 0);
        if (cellSemPtr) env->ReleasePrimitiveArrayCritical(jCellSemantic, cellSemPtr, 0);
        if (ulColorPtr) env->ReleasePrimitiveArrayCritical(jUnderlineColor, ulColorPtr, 0);
        if (ulStylePtr) env->ReleasePrimitiveArrayCritical(jUnderlineStyle, ulStylePtr, 0);
        if (stylePtr) env->ReleasePrimitiveArrayCritical(jStyle, stylePtr, 0);
        if (bgPtr) env->ReleasePrimitiveArrayCritical(jBg, bgPtr, 0);
        if (fgPtr) env->ReleasePrimitiveArrayCritical(jFg, fgPtr, 0);
        if (charsPtr) env->ReleasePrimitiveArrayCritical(jChars, charsPtr, 0);

        env->SetLongField(jFrame, rfField(g_rf.ownerSessionPtr, "ownerSessionPtr", "J"), sessionPtr);
    }
    if (frameCls) env->DeleteLocalRef(frameCls);

    // Kitty graphics are terminal state rather than text cells, so export
    // their bitmaps and placement geometry separately for the Canvas renderer.
    update_kitty_graphics(env, session, jFrame);

    // Mark render state clean
    ghostty_render_state_clean(session->render_state);
    return JNI_TRUE;
}

JNIEXPORT void JNICALL
Java_com_tinyhack_ssh_terminal_NativeBridge_nativeClose(
    JNIEnv* env, jclass clazz, jlong sessionPtr)
{
    (void)clazz;
    auto* session = reinterpret_cast<NativeSession*>(sessionPtr);
    if (!session) return;

    pthread_t thread_to_join = 0;
    {
        std::lock_guard<std::mutex> lock(session->session_mutex);
        if (session->is_closed.exchange(true)) return;

        if (session->wake_fd >= 0) {
            uint64_t one = 1;
            ssize_t ignored = write(session->wake_fd, &one, sizeof(one));
            (void)ignored;
        }
        if (session->child_pid > 0) {
            kill(session->child_pid, SIGHUP);
        }
        thread_to_join = session->read_thread;
        session->read_thread = 0;
    }

    // Join reader thread OUTSIDE session_mutex to prevent AB-BA deadlock.
    if (thread_to_join) {
        pthread_join(thread_to_join, nullptr);
    }

    {
        std::lock_guard<std::mutex> lock(session->session_mutex);
        destroy_session_resources(env, session);
    }

    delete session;
    LOGI("Terminal session closed and destroyed");
}

JNIEXPORT jint JNICALL
Java_com_tinyhack_ssh_terminal_NativeBridge_nativeWaitChild(
    JNIEnv* env, jclass clazz, jint childPid)
{
    (void)env; (void)clazz;
    if (childPid <= 0) return -1;

    int status = 0;
    while (waitpid(static_cast<pid_t>(childPid), &status, 0) < 0) {
        if (errno == EINTR) continue;
        return -1;
    }
    return status;
}

static const GhosttyFormatterExtras kNoFormatterExtras = GHOSTTY_FORMATTER_EXTRAS_NONE;

// Formats the active screen, or only `selection` when it is non-null, into
// `out`. libghostty-vt 1.0 configures formatters with ghostty_formatter_set().
static bool format_terminal_text(GhosttyTerminal terminal, GhosttyFormatterFormat emit,
                                 bool unwrap, bool trim, const GhosttySelection* selection,
                                 std::string& out) {
    out.clear();
    GhosttyFormatter fmt = nullptr;
    if (ghostty_formatter_terminal_new(nullptr, &fmt, terminal) != GHOSTTY_SUCCESS || !fmt) {
        return false;
    }
    bool ok = ghostty_formatter_set(fmt, GHOSTTY_FORMATTER_OPT_EMIT, &emit) == GHOSTTY_SUCCESS &&
              ghostty_formatter_set(fmt, GHOSTTY_FORMATTER_OPT_UNWRAP, &unwrap) == GHOSTTY_SUCCESS &&
              ghostty_formatter_set(fmt, GHOSTTY_FORMATTER_OPT_TRIM, &trim) == GHOSTTY_SUCCESS &&
              // 1.0 defaults VT output to palette/style/hyperlink extras; the
              // pre-1.0 options struct emitted none, so keep that output.
              ghostty_formatter_set(fmt, GHOSTTY_FORMATTER_OPT_EXTRAS, &kNoFormatterExtras) == GHOSTTY_SUCCESS &&
              (!selection ||
               ghostty_formatter_set(fmt, GHOSTTY_FORMATTER_OPT_SELECTION, selection) == GHOSTTY_SUCCESS);
    uint8_t* out_ptr = nullptr;
    size_t out_len = 0;
    if (ok) ok = ghostty_formatter_format_alloc(fmt, nullptr, &out_ptr, &out_len) == GHOSTTY_SUCCESS;
    ghostty_formatter_free(fmt);
    if (!ok) return false;
    if (out_ptr) {
        out.assign(reinterpret_cast<const char*>(out_ptr), out_len);
        ghostty_free(nullptr, out_ptr, out_len);
    }
    return true;
}

JNIEXPORT jstring JNICALL
Java_com_tinyhack_ssh_terminal_NativeBridge_nativeFormatTerminal(
    JNIEnv* env, jclass clazz, jlong sessionPtr, jint format)
{
    (void)clazz;
    auto* session = reinterpret_cast<NativeSession*>(sessionPtr);
    if (!session || session->is_closed.load() || !session->terminal) {
        return env->NewStringUTF("");
    }

    std::lock_guard<std::mutex> lock(session->session_mutex);
    std::string text;
    format_terminal_text(session->terminal, static_cast<GhosttyFormatterFormat>(format),
                         false, true, nullptr, text);
    return utf8_to_jstring(env, text.data(), text.size());
}

JNIEXPORT void JNICALL
Java_com_tinyhack_ssh_terminal_NativeBridge_nativeSendMouseEvent(
    JNIEnv* env, jclass clazz, jlong sessionPtr,
    jint action, jint button, jint mods,
    jfloat x, jfloat y,
    jint cellWidth, jint cellHeight,
    jint screenWidth, jint screenHeight)
{
    (void)env; (void)clazz;
    auto* session = reinterpret_cast<NativeSession*>(sessionPtr);
    if (!session || session->is_closed.load() || !session->terminal || session->ptm_fd < 0) return;

    std::lock_guard<std::mutex> lock(session->session_mutex);
    if (!session->mouse_encoder || !session->mouse_event) {
        if (!session->mouse_encoder) ghostty_mouse_encoder_new(nullptr, &session->mouse_encoder);
        if (!session->mouse_event) ghostty_mouse_event_new(nullptr, &session->mouse_event);
        if (!session->mouse_encoder || !session->mouse_event) return;
    }

    ghostty_mouse_encoder_set_from_terminal(session->mouse_encoder, session->terminal);

    GhosttyMouseEncoderSize sz = GHOSTTY_INIT_SIZED(GhosttyMouseEncoderSize);
    sz.screen_width = screenWidth > 0 ? (uint32_t)screenWidth : (uint32_t)session->cols * (cellWidth > 0 ? cellWidth : 10);
    sz.screen_height = screenHeight > 0 ? (uint32_t)screenHeight : (uint32_t)session->rows * (cellHeight > 0 ? cellHeight : 20);
    sz.cell_width = cellWidth > 0 ? (uint32_t)cellWidth : 10;
    sz.cell_height = cellHeight > 0 ? (uint32_t)cellHeight : 20;
    sz.padding_top = 0;
    sz.padding_bottom = 0;
    sz.padding_left = 0;
    sz.padding_right = 0;
    ghostty_mouse_encoder_set(session->mouse_encoder, GHOSTTY_MOUSE_ENCODER_OPT_SIZE, &sz);

    GhosttyMouseAction gAction = GHOSTTY_MOUSE_ACTION_PRESS;
    if (action == 1) gAction = GHOSTTY_MOUSE_ACTION_RELEASE;
    else if (action == 2) gAction = GHOSTTY_MOUSE_ACTION_MOTION;
    ghostty_mouse_event_set_action(session->mouse_event, gAction);

    if (button == 0) {
        ghostty_mouse_event_clear_button(session->mouse_event);
    } else {
        GhosttyMouseButton gButton = GHOSTTY_MOUSE_BUTTON_LEFT;
        switch (button) {
            case 1: gButton = GHOSTTY_MOUSE_BUTTON_LEFT; break;
            case 2: gButton = GHOSTTY_MOUSE_BUTTON_RIGHT; break;
            case 3: gButton = GHOSTTY_MOUSE_BUTTON_MIDDLE; break;
            case 4: gButton = GHOSTTY_MOUSE_BUTTON_FOUR; break;
            case 5: gButton = GHOSTTY_MOUSE_BUTTON_FIVE; break;
            case 6: gButton = GHOSTTY_MOUSE_BUTTON_SIX; break;
            case 7: gButton = GHOSTTY_MOUSE_BUTTON_SEVEN; break;
            case 8: gButton = GHOSTTY_MOUSE_BUTTON_EIGHT; break;
            default: gButton = GHOSTTY_MOUSE_BUTTON_LEFT; break;
        }
        ghostty_mouse_event_set_button(session->mouse_event, gButton);
    }
    ghostty_mouse_event_set_mods(session->mouse_event, static_cast<GhosttyMods>(mods));
    GhosttyMousePosition pos;
    pos.x = x;
    pos.y = y;
    ghostty_mouse_event_set_position(session->mouse_event, pos);

    uint8_t buf[256];
    size_t written = 0;
    GhosttyResult res = ghostty_mouse_encoder_encode(session->mouse_encoder, session->mouse_event, buf, sizeof(buf), &written);
    if (res == GHOSTTY_SUCCESS && written > 0) {
        write(session->ptm_fd, buf, written);
    }
}

JNIEXPORT void JNICALL
Java_com_tinyhack_ssh_terminal_NativeBridge_nativeSetSelection(
    JNIEnv* env, jclass clazz, jlong sessionPtr,
    jint startCol, jint startRow, jint endCol, jint endRow, jboolean isRectangle)
{
    (void)env; (void)clazz;
    auto* session = reinterpret_cast<NativeSession*>(sessionPtr);
    if (!session || session->is_closed.load() || !session->terminal) return;

    std::lock_guard<std::mutex> lock(session->session_mutex);

    // Clamp cols/rows to valid range
    auto clampCoord = [&](int col, int row) -> GhosttyPoint {
        GhosttyPoint p;
        p.tag = GHOSTTY_POINT_TAG_VIEWPORT;
        p.value.coordinate.x = (uint16_t)(col < 0 ? 0 : col);
        p.value.coordinate.y = (uint32_t)(row < 0 ? 0 : row);
        return p;
    };

    GhosttyPoint sp = clampCoord(startCol, startRow);
    GhosttyPoint ep = clampCoord(endCol, endRow);

    GhosttyGridRef sRef = {};
    GhosttyGridRef eRef = {};

    GhosttyResult r1 = ghostty_terminal_grid_ref(session->terminal, sp, &sRef);
    GhosttyResult r2 = ghostty_terminal_grid_ref(session->terminal, ep, &eRef);
    if (r1 != GHOSTTY_SUCCESS || r2 != GHOSTTY_SUCCESS) {
        // Try active tag as fallback
        sp.tag = GHOSTTY_POINT_TAG_ACTIVE;
        ep.tag = GHOSTTY_POINT_TAG_ACTIVE;
        r1 = ghostty_terminal_grid_ref(session->terminal, sp, &sRef);
        r2 = ghostty_terminal_grid_ref(session->terminal, ep, &eRef);
        if (r1 != GHOSTTY_SUCCESS || r2 != GHOSTTY_SUCCESS) return;
    }

    GhosttySelection sel = {};
    sel.start = sRef;
    sel.end = eRef;
    sel.rectangle = isRectangle ? true : false;

    ghostty_terminal_set(session->terminal, GHOSTTY_TERMINAL_OPT_SELECTION, &sel);
}

JNIEXPORT void JNICALL
Java_com_tinyhack_ssh_terminal_NativeBridge_nativeClearSelection(
    JNIEnv* env, jclass clazz, jlong sessionPtr)
{
    (void)env; (void)clazz;
    auto* session = reinterpret_cast<NativeSession*>(sessionPtr);
    if (!session || session->is_closed.load() || !session->terminal) return;
    std::lock_guard<std::mutex> lock(session->session_mutex);
    ghostty_terminal_set(session->terminal, GHOSTTY_TERMINAL_OPT_SELECTION, nullptr);
}

// Long-press selection: select the word under the given viewport cell and
// install it as the terminal's active (text-anchored, tracked) selection.
// Returns the bounds in viewport coordinates as
// {startCol, startRow, endCol, endRow} (ordered), or nullptr when the cell
// cannot be resolved.
JNIEXPORT jintArray JNICALL
Java_com_tinyhack_ssh_terminal_NativeBridge_nativeSelectWord(
    JNIEnv* env, jclass clazz, jlong sessionPtr, jint col, jint row)
{
    (void)clazz;
    auto* session = reinterpret_cast<NativeSession*>(sessionPtr);
    if (!session || session->is_closed.load() || !session->terminal) return nullptr;

    std::lock_guard<std::mutex> lock(session->session_mutex);

    GhosttyPoint p = {};
    p.tag = GHOSTTY_POINT_TAG_VIEWPORT;
    p.value.coordinate.x = static_cast<uint16_t>(col < 0 ? 0 : col);
    p.value.coordinate.y = static_cast<uint32_t>(row < 0 ? 0 : row);

    GhosttyGridRef ref = {};
    if (ghostty_terminal_grid_ref(session->terminal, p, &ref) != GHOSTTY_SUCCESS) return nullptr;

    GhosttySelection sel = {};
    GhosttyTerminalSelectWordOptions opts = GHOSTTY_INIT_SIZED(GhosttyTerminalSelectWordOptions);
    opts.ref = ref;
    if (ghostty_terminal_select_word(session->terminal, &opts, &sel) != GHOSTTY_SUCCESS) {
        // Whitespace / nothing selectable: anchor an empty selection on the cell
        sel.start = ref;
        sel.end = ref;
        sel.rectangle = false;
    }

    // Normalize to forward order so the returned bounds are top-left/bottom-right
    GhosttySelection ordered = {};
    if (ghostty_terminal_selection_ordered(session->terminal, &sel,
                                           GHOSTTY_SELECTION_ORDER_FORWARD, &ordered) == GHOSTTY_SUCCESS) {
        sel = ordered;
    }

    GhosttyPointCoordinate c1 = {}, c2 = {};
    if (ghostty_terminal_point_from_grid_ref(session->terminal, &sel.start,
                                             GHOSTTY_POINT_TAG_VIEWPORT, &c1) != GHOSTTY_SUCCESS ||
        ghostty_terminal_point_from_grid_ref(session->terminal, &sel.end,
                                             GHOSTTY_POINT_TAG_VIEWPORT, &c2) != GHOSTTY_SUCCESS) {
        // Should not happen for an in-viewport word; fall back to the press cell
        c1.x = p.value.coordinate.x;
        c1.y = p.value.coordinate.y;
        c2 = c1;
        sel.start = ref;
        sel.end = ref;
    }

    ghostty_terminal_set(session->terminal, GHOSTTY_TERMINAL_OPT_SELECTION, &sel);

    jint out[4] = {(jint)c1.x, (jint)c1.y, (jint)c2.x, (jint)c2.y};
    jintArray arr = env->NewIntArray(4);
    if (!arr) return nullptr;
    env->SetIntArrayRegion(arr, 0, 4, out);
    return arr;
}

// Read the active selection's endpoints as ordered viewport coordinates.
// Returns {startCol, startRow, endCol, endRow, visFlags}; visFlags bit0/bit1
// say whether the start/end endpoint is inside the viewport (rows are clamped
// to the viewport when not). Returns nullptr when there is no active selection.
JNIEXPORT jintArray JNICALL
Java_com_tinyhack_ssh_terminal_NativeBridge_nativeGetSelectionViewport(
    JNIEnv* env, jclass clazz, jlong sessionPtr)
{
    (void)clazz;
    auto* session = reinterpret_cast<NativeSession*>(sessionPtr);
    if (!session || session->is_closed.load() || !session->terminal) return nullptr;

    std::lock_guard<std::mutex> lock(session->session_mutex);

    GhosttySelection sel = {};
    if (ghostty_terminal_get(session->terminal, GHOSTTY_TERMINAL_DATA_SELECTION, &sel) != GHOSTTY_SUCCESS) {
        return nullptr;
    }

    GhosttySelection ordered = {};
    if (ghostty_terminal_selection_ordered(session->terminal, &sel,
                                           GHOSTTY_SELECTION_ORDER_FORWARD, &ordered) == GHOSTTY_SUCCESS) {
        sel = ordered;
    }

    GhosttyTerminalScrollbar bar = {};
    ghostty_terminal_get(session->terminal, GHOSTTY_TERMINAL_DATA_SCROLLBAR, &bar);

    const GhosttyGridRef* refs[2] = {&sel.start, &sel.end};
    jint out[5] = {0, 0, 0, 0, 0};
    for (int k = 0; k < 2; k++) {
        GhosttyPointCoordinate c = {};
        if (ghostty_terminal_point_from_grid_ref(session->terminal, refs[k],
                                                 GHOSTTY_POINT_TAG_SCREEN, &c) != GHOSTTY_SUCCESS) {
            return nullptr;
        }
        int64_t vp_y = (int64_t)c.y - (int64_t)bar.offset;
        int rows = session->rows > 0 ? session->rows : 1;
        bool visible = vp_y >= 0 && vp_y < rows;
        out[k * 2] = (jint)c.x;
        out[k * 2 + 1] = (jint)(visible ? vp_y : (vp_y < 0 ? 0 : rows - 1));
        if (visible) out[4] |= (1 << k);
    }

    jintArray arr = env->NewIntArray(5);
    if (!arr) return nullptr;
    env->SetIntArrayRegion(arr, 0, 5, out);
    return arr;
}

JNIEXPORT jboolean JNICALL
Java_com_tinyhack_ssh_terminal_NativeBridge_nativeHasSelection(
    JNIEnv* env, jclass clazz, jlong sessionPtr)
{
    (void)env; (void)clazz;
    auto* session = reinterpret_cast<NativeSession*>(sessionPtr);
    if (!session || session->is_closed.load() || !session->terminal) return JNI_FALSE;
    std::lock_guard<std::mutex> lock(session->session_mutex);
    GhosttySelection sel = {};
    GhosttyResult res = ghostty_terminal_get(session->terminal, GHOSTTY_TERMINAL_DATA_SELECTION, &sel);
    return res == GHOSTTY_SUCCESS ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jstring JNICALL
Java_com_tinyhack_ssh_terminal_NativeBridge_nativeGetSelectionText(
    JNIEnv* env, jclass clazz, jlong sessionPtr)
{
    (void)clazz;
    auto* session = reinterpret_cast<NativeSession*>(sessionPtr);
    if (!session || session->is_closed.load() || !session->terminal) {
        return env->NewStringUTF("");
    }
    std::lock_guard<std::mutex> lock(session->session_mutex);
    // Plain, unwrapped and trimmed: the text Ghostty copies to the clipboard.
    GhosttySelection active = {};
    std::string text;
    if (ghostty_terminal_get(session->terminal, GHOSTTY_TERMINAL_DATA_SELECTION, &active) != GHOSTTY_SUCCESS ||
        !format_terminal_text(session->terminal, GHOSTTY_FORMATTER_FORMAT_PLAIN, true, true, &active, text) ||
        text.empty()) {
        return env->NewStringUTF("");
    }
    return utf8_to_jstring(env, text.data(), text.size());
}

// A TUI can put independent panes on one terminal grid. A linear selection
// crosses the other pane on intermediate rows, so format each selected row
// with the pane's column bounds instead.
JNIEXPORT jstring JNICALL
Java_com_tinyhack_ssh_terminal_NativeBridge_nativeGetPaneSelectionText(
    JNIEnv* env, jclass clazz, jlong sessionPtr, jint startCol, jint startRow,
    jint endCol, jint endRow, jint paneLeft, jint paneRight)
{
    (void)clazz;
    auto* session = reinterpret_cast<NativeSession*>(sessionPtr);
    if (!session || session->is_closed.load() || !session->terminal) return env->NewStringUTF("");
    std::lock_guard<std::mutex> lock(session->session_mutex);

    int rows = session->rows;
    int cols = session->cols;
    if (rows <= 0 || cols <= 0 || startRow < 0 || endRow >= rows ||
        startRow > endRow || paneLeft < 0 || paneRight >= cols || paneLeft > paneRight) {
        return env->NewStringUTF("");
    }

    std::string result;
    for (int row = startRow; row <= endRow; row++) {
        int first = row == startRow ? startCol : paneLeft;
        int last = row == endRow ? endCol : paneRight;
        first = std::max(paneLeft, std::min(first, paneRight));
        last = std::max(paneLeft, std::min(last, paneRight));
        if (first > last) continue;

        GhosttyPoint a = {}, b = {};
        a.tag = b.tag = GHOSTTY_POINT_TAG_VIEWPORT;
        a.value.coordinate.x = static_cast<uint16_t>(first);
        a.value.coordinate.y = static_cast<uint32_t>(row);
        b.value.coordinate.x = static_cast<uint16_t>(last);
        b.value.coordinate.y = static_cast<uint32_t>(row);
        GhosttySelection lineSelection = {};
        if (ghostty_terminal_grid_ref(session->terminal, a, &lineSelection.start) != GHOSTTY_SUCCESS ||
            ghostty_terminal_grid_ref(session->terminal, b, &lineSelection.end) != GHOSTTY_SUCCESS) {
            continue;
        }
        std::string line;
        if (!format_terminal_text(session->terminal, GHOSTTY_FORMATTER_FORMAT_PLAIN,
                                  false, true, &lineSelection, line)) continue;
        while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
        if (row > startRow) result.push_back('\n');
        result += line;
    }

    jbyteArray bytes = env->NewByteArray(static_cast<jsize>(result.size()));
    if (!bytes) return env->NewStringUTF("");
    if (!result.empty()) env->SetByteArrayRegion(bytes, 0, static_cast<jsize>(result.size()),
                                                  reinterpret_cast<const jbyte*>(result.data()));
    jclass stringClass = env->FindClass("java/lang/String");
    jmethodID constructor = env->GetMethodID(stringClass, "<init>", "([BLjava/lang/String;)V");
    jstring charset = env->NewStringUTF("UTF-8");
    jstring output = static_cast<jstring>(env->NewObject(stringClass, constructor, bytes, charset));
    env->DeleteLocalRef(bytes);
    env->DeleteLocalRef(charset);
    env->DeleteLocalRef(stringClass);
    return output;
}

JNIEXPORT jstring JNICALL
Java_com_tinyhack_ssh_terminal_NativeBridge_nativeGetHyperlinkUri(
    JNIEnv* env, jclass clazz, jlong sessionPtr, jint col, jint row)
{
    (void)clazz;
    auto* session = reinterpret_cast<NativeSession*>(sessionPtr);
    if (!session || session->is_closed.load() || !session->terminal) return nullptr;

    std::lock_guard<std::mutex> lock(session->session_mutex);

    GhosttyPoint p = {};
    p.tag = GHOSTTY_POINT_TAG_VIEWPORT;
    p.value.coordinate.x = static_cast<uint16_t>(col < 0 ? 0 : col);
    p.value.coordinate.y = static_cast<uint32_t>(row < 0 ? 0 : row);

    GhosttyGridRef ref = {};
    GhosttyResult res = ghostty_terminal_grid_ref(session->terminal, p, &ref);
    if (res != GHOSTTY_SUCCESS) return nullptr;

    size_t out_len = 0;
    res = ghostty_grid_ref_hyperlink_uri(&ref, nullptr, 0, &out_len);
    if (res == GHOSTTY_SUCCESS && out_len == 0) {
        return nullptr; // no hyperlink at this cell
    }
    if (res != GHOSTTY_OUT_OF_SPACE || out_len == 0) {
        return nullptr;
    }

    // out_len is required bytes; allocate and fetch
    std::vector<uint8_t> buf(out_len + 1);
    size_t actual_len = 0;
    res = ghostty_grid_ref_hyperlink_uri(&ref, buf.data(), out_len, &actual_len);
    if (res != GHOSTTY_SUCCESS || actual_len == 0) return nullptr;

    // Ensure valid UTF-8 string; copy to std::string
    std::string url(reinterpret_cast<char*>(buf.data()), actual_len);
    // Basic sanity: must look like a URI
    if (url.empty()) return nullptr;
    return utf8_to_jstring(env, url.data(), url.size());
}

JNIEXPORT jboolean JNICALL
Java_com_tinyhack_ssh_terminal_NativeBridge_nativeIsSyncOutputActive(
    JNIEnv* env, jclass clazz, jlong sessionPtr)
{
    (void)env; (void)clazz;
    auto* session = reinterpret_cast<NativeSession*>(sessionPtr);
    if (!session || session->is_closed.load() || !session->terminal) return JNI_FALSE;
    std::lock_guard<std::mutex> lock(session->session_mutex);
    GhosttyTerminalModeConfig cfg = {};
    cfg.mode = GHOSTTY_MODE_SYNCHRONIZED_OUTPUT;
    GhosttyResult res = ghostty_terminal_get(session->terminal, GHOSTTY_TERMINAL_DATA_MODE, &cfg);
    if (res != GHOSTTY_SUCCESS) return JNI_FALSE;
    return cfg.value ? JNI_TRUE : JNI_FALSE;
}

/**
 * Terminal interaction-state bitfield for input routing:
 *   bit0 = alternate screen active, bit1 = mouse tracking enabled.
 * The Java side uses this to decide whether touch scrolling should move the
 * scrollback viewport, send arrow keys (fullscreen TUIs), or wheel events
 * (mouse-reporting apps).
 */
JNIEXPORT jint JNICALL
Java_com_tinyhack_ssh_terminal_NativeBridge_nativeGetScreenState(
    JNIEnv* env, jclass clazz, jlong sessionPtr)
{
    (void)env; (void)clazz;
    auto* session = reinterpret_cast<NativeSession*>(sessionPtr);
    if (!session || session->is_closed.load() || !session->terminal) return 0;
    std::lock_guard<std::mutex> lock(session->session_mutex);

    jint state = 0;
    GhosttyTerminalScreen screen = GHOSTTY_TERMINAL_SCREEN_PRIMARY;
    if (ghostty_terminal_get(session->terminal, GHOSTTY_TERMINAL_DATA_ACTIVE_SCREEN, &screen) == GHOSTTY_SUCCESS
            && screen == GHOSTTY_TERMINAL_SCREEN_ALTERNATE) {
        state |= 1;
    }
    bool mouse = false;
    if (ghostty_terminal_get(session->terminal, GHOSTTY_TERMINAL_DATA_MOUSE_TRACKING, &mouse) == GHOSTTY_SUCCESS
            && mouse) {
        state |= 2;
    }
    return state;
}

static std::vector<uint64_t> collectPromptRows(GhosttyTerminal term) {
    uint64_t total = 0;
    if (ghostty_terminal_get(term, GHOSTTY_TERMINAL_DATA_TOTAL_ROWS, &total) != GHOSTTY_SUCCESS || total == 0) {
        return {};
    }
    // If in alt screen, no scrollback prompts are meaningful
    GhosttyTerminalScreen screen = GHOSTTY_TERMINAL_SCREEN_PRIMARY;
    ghostty_terminal_get(term, GHOSTTY_TERMINAL_DATA_ACTIVE_SCREEN, &screen);
    if (screen == GHOSTTY_TERMINAL_SCREEN_ALTERNATE) return {};

    std::vector<uint64_t> prompts;
    prompts.reserve(64);
    for (uint64_t y = 0; y < total; ++y) {
        GhosttyPoint p = {};
        p.tag = GHOSTTY_POINT_TAG_SCREEN;
        p.value.coordinate.x = 0;
        p.value.coordinate.y = (uint32_t)y;
        GhosttyGridRef ref = {};
        if (ghostty_terminal_grid_ref(term, p, &ref) != GHOSTTY_SUCCESS) continue;
        GhosttyRow row;
        if (ghostty_grid_ref_row(&ref, &row) != GHOSTTY_SUCCESS) continue;
        GhosttyRowSemanticPrompt sem = GHOSTTY_ROW_SEMANTIC_NONE;
        if (ghostty_row_get(row, GHOSTTY_ROW_DATA_SEMANTIC_PROMPT, &sem) != GHOSTTY_SUCCESS) continue;
        if (sem == GHOSTTY_ROW_SEMANTIC_PROMPT) prompts.push_back(y);
    }
    LOGI("collectPromptRows total=%llu prompts=%zu", (unsigned long long)total, prompts.size());
    for (size_t i=0;i<prompts.size() && i<10; ++i) LOGI(" prompt[%zu]=%llu", i, (unsigned long long)prompts[i]);
    return prompts;
}

JNIEXPORT jboolean JNICALL
Java_com_tinyhack_ssh_terminal_NativeBridge_nativeScrollToPreviousPrompt(
    JNIEnv* env, jclass clazz, jlong sessionPtr)
{
    (void)env; (void)clazz;
    auto* session = reinterpret_cast<NativeSession*>(sessionPtr);
    if (!session || session->is_closed.load() || !session->terminal) return JNI_FALSE;
    std::lock_guard<std::mutex> lock(session->session_mutex);
    auto prompts = collectPromptRows(session->terminal);
    if (prompts.empty()) return JNI_FALSE;
    GhosttyTerminalScrollbar sb = {};
    if (ghostty_terminal_get(session->terminal, GHOSTTY_TERMINAL_DATA_SCROLLBAR, &sb) != GHOSTTY_SUCCESS) return JNI_FALSE;
    uint64_t curTop = sb.offset;
    LOGI("scrollPrev curTop=%llu total=%llu len=%llu prompts=%zu", (unsigned long long)curTop, (unsigned long long)sb.total, (unsigned long long)sb.len, prompts.size());
    uint64_t target = 0;
    bool found = false;
    for (int i = (int)prompts.size() - 1; i >= 0; --i) {
        if (prompts[i] < curTop) { target = prompts[i]; found = true; break; }
    }
    if (!found) {
        // At bottom: jump to previous prompt before last
        if (prompts.size() >= 2) { target = prompts[prompts.size() - 2]; found = true; }
        else if (curTop > 0) { target = prompts[0]; found = true; }
    }
    if (!found) return JNI_FALSE;
    LOGI("scrollPrev target=%llu", (unsigned long long)target);
    GhosttyTerminalScrollViewport vp = {};
    vp.tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_ROW;
    vp.value.row = (size_t)target;
    ghostty_terminal_scroll_viewport(session->terminal, vp);
    return JNI_TRUE;
}

JNIEXPORT jboolean JNICALL
Java_com_tinyhack_ssh_terminal_NativeBridge_nativeScrollToNextPrompt(
    JNIEnv* env, jclass clazz, jlong sessionPtr)
{
    (void)env; (void)clazz;
    auto* session = reinterpret_cast<NativeSession*>(sessionPtr);
    if (!session || session->is_closed.load() || !session->terminal) return JNI_FALSE;
    std::lock_guard<std::mutex> lock(session->session_mutex);
    auto prompts = collectPromptRows(session->terminal);
    if (prompts.empty()) return JNI_FALSE;
    GhosttyTerminalScrollbar sb = {};
    if (ghostty_terminal_get(session->terminal, GHOSTTY_TERMINAL_DATA_SCROLLBAR, &sb) != GHOSTTY_SUCCESS) return JNI_FALSE;
    uint64_t curTop = sb.offset;
    LOGI("scrollNext curTop=%llu total=%llu len=%llu prompts=%zu", (unsigned long long)curTop, (unsigned long long)sb.total, (unsigned long long)sb.len, prompts.size());
    uint64_t target = 0;
    bool found = false;
    for (size_t i = 0; i < prompts.size(); ++i) {
        if (prompts[i] > curTop) { target = prompts[i]; found = true; break; }
    }
    if (!found) return JNI_FALSE;
    LOGI("scrollNext target=%llu", (unsigned long long)target);
    GhosttyTerminalScrollViewport vp = {};
    vp.tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_ROW;
    vp.value.row = (size_t)target;
    ghostty_terminal_scroll_viewport(session->terminal, vp);
    return JNI_TRUE;
}

JNIEXPORT jstring JNICALL
Java_com_tinyhack_ssh_terminal_NativeBridge_nativeGetLastCommandOutput(
    JNIEnv* env, jclass clazz, jlong sessionPtr)
{
    (void)clazz;
    auto* session = reinterpret_cast<NativeSession*>(sessionPtr);
    if (!session || session->is_closed.load() || !session->terminal) return env->NewStringUTF("");
    std::lock_guard<std::mutex> lock(session->session_mutex);
    auto prompts = collectPromptRows(session->terminal);
    if (prompts.size() < 2) return env->NewStringUTF("");
    uint64_t startPrompt = prompts[prompts.size() - 2];
    uint64_t endPrompt = prompts[prompts.size() - 1];
    // Expand start prompt block to include continuation rows
    uint64_t total = 0;
    ghostty_terminal_get(session->terminal, GHOSTTY_TERMINAL_DATA_TOTAL_ROWS, &total);
    // Find end of start prompt block (include CONTINUATION)
    uint64_t promptEnd = startPrompt;
    for (uint64_t y = startPrompt + 1; y < total && y < endPrompt; ++y) {
        GhosttyPoint p = {};
        p.tag = GHOSTTY_POINT_TAG_SCREEN;
        p.value.coordinate.y = (uint32_t)y;
        GhosttyGridRef ref = {};
        if (ghostty_terminal_grid_ref(session->terminal, p, &ref) != GHOSTTY_SUCCESS) break;
        GhosttyRow row;
        if (ghostty_grid_ref_row(&ref, &row) != GHOSTTY_SUCCESS) break;
        GhosttyRowSemanticPrompt sem = GHOSTTY_ROW_SEMANTIC_NONE;
        ghostty_row_get(row, GHOSTTY_ROW_DATA_SEMANTIC_PROMPT, &sem);
        if (sem == GHOSTTY_ROW_SEMANTIC_PROMPT_CONTINUATION) promptEnd = y;
        else break;
    }
    uint64_t outStart = promptEnd + 1;
    uint64_t outEnd = endPrompt > 0 ? endPrompt - 1 : 0;
    if (outStart > outEnd || outStart >= total) return env->NewStringUTF("");

    uint16_t cols = session->cols;
    std::string result;
    result.reserve(4096);
    for (uint64_t y = outStart; y <= outEnd && y < total; ++y) {
        GhosttyPoint pRow = {};
        pRow.tag = GHOSTTY_POINT_TAG_SCREEN;
        pRow.value.coordinate.y = (uint32_t)y;
        GhosttyGridRef refRow = {};
        if (ghostty_terminal_grid_ref(session->terminal, pRow, &refRow) != GHOSTTY_SUCCESS) continue;
        GhosttyRow row;
        if (ghostty_grid_ref_row(&refRow, &row) != GHOSTTY_SUCCESS) continue;
        // Skip prompt rows (should not happen in range, but be safe)
        GhosttyRowSemanticPrompt rowSem = GHOSTTY_ROW_SEMANTIC_NONE;
        ghostty_row_get(row, GHOSTTY_ROW_DATA_SEMANTIC_PROMPT, &rowSem);
        if (rowSem != GHOSTTY_ROW_SEMANTIC_NONE) continue;

        std::string line;
        line.reserve(cols * 2);
        for (uint16_t x = 0; x < cols; ++x) {
            GhosttyPoint p = {};
            p.tag = GHOSTTY_POINT_TAG_SCREEN;
            p.value.coordinate.x = x;
            p.value.coordinate.y = (uint32_t)y;
            GhosttyGridRef ref = {};
            if (ghostty_terminal_grid_ref(session->terminal, p, &ref) != GHOSTTY_SUCCESS) continue;
            GhosttyCell cell;
            if (ghostty_grid_ref_cell(&ref, &cell) != GHOSTTY_SUCCESS) continue;
            GhosttyCellSemanticContent sem = GHOSTTY_CELL_SEMANTIC_OUTPUT;
            ghostty_cell_get(cell, GHOSTTY_CELL_DATA_SEMANTIC_CONTENT, &sem);
            // Only collect OUTPUT cells for pure output copy
            if (sem != GHOSTTY_CELL_SEMANTIC_OUTPUT) {
                // If line has no output cells at all, we will skip entire line later
                // For now, treat non-output as space to keep alignment, but we need to know if line is purely output
                // To avoid gaps, we collect all cells but will trim: simplest is to collect the whole line's graphemes and later the caller can trim.
                // For now, collect cell's text regardless, but ideally only output.
                // Let's collect only if the row is considered output row (has any OUTPUT). Check first: we need to know if row has output.
                // Instead, we collect all graphemes for rows that have at least one OUTPUT cell.
                continue;
            }
            size_t len = 0;
            ghostty_grid_ref_graphemes(&ref, nullptr, 0, &len);
            if (len == 0) {
                line.push_back(' ');
                continue;
            }
            uint32_t buf[4] = {0};
            size_t outLen = 0;
            if (ghostty_grid_ref_graphemes(&ref, buf, 4, &outLen) == GHOSTTY_SUCCESS && outLen > 0) {
                // Encode buf[0] as UTF-8 (simple for ASCII)
                uint32_t cp = buf[0];
                if (cp < 0x80) line.push_back((char)cp);
                else if (cp < 0x800) { line.push_back((char)(0xC0 | (cp >> 6))); line.push_back((char)(0x80 | (cp & 0x3F))); }
                else if (cp < 0x10000) { line.push_back((char)(0xE0 | (cp >> 12))); line.push_back((char)(0x80 | ((cp >> 6) & 0x3F))); line.push_back((char)(0x80 | (cp & 0x3F))); }
                else { line.push_back('?'); }
                // Append combining marks as separate? For now ignore extra len>1
                for (size_t k = 1; k < outLen; ++k) {
                    uint32_t c2 = buf[k];
                    if (c2 < 0x80) line.push_back((char)c2);
                }
            } else {
                line.push_back(' ');
            }
        }
        // If line had no OUTPUT cells, it would be all spaces - skip? But we already filtered per cell, so line may be empty.
        // Trim trailing spaces
        size_t end = line.find_last_not_of(' ');
        if (end != std::string::npos) line = line.substr(0, end + 1);
        else line.clear();
        if (!line.empty()) {
            if (!result.empty()) {
                // Check if previous row was wrapped: if row is wrap continuation, don't add newline
                bool isCont = false;
                ghostty_row_get(row, GHOSTTY_ROW_DATA_WRAP_CONTINUATION, &isCont);
                if (!isCont) result.push_back('\n');
            }
            result += line;
        }
    }
    // Fallback: if we collected nothing (maybe semantic not set for output), try formatting the range as plain text via selection
    if (result.empty() && outStart <= outEnd) {
        GhosttyPoint pStart = {};
        pStart.tag = GHOSTTY_POINT_TAG_SCREEN;
        pStart.value.coordinate.x = 0;
        pStart.value.coordinate.y = (uint32_t)outStart;
        GhosttyPoint pEnd = {};
        pEnd.tag = GHOSTTY_POINT_TAG_SCREEN;
        pEnd.value.coordinate.x = (uint16_t)(cols > 0 ? cols - 1 : 0);
        pEnd.value.coordinate.y = (uint32_t)outEnd;
        GhosttyGridRef sRef = {};
        GhosttyGridRef eRef = {};
        if (ghostty_terminal_grid_ref(session->terminal, pStart, &sRef) == GHOSTTY_SUCCESS &&
            ghostty_terminal_grid_ref(session->terminal, pEnd, &eRef) == GHOSTTY_SUCCESS) {
            GhosttySelection sel = {};
            sel.start = sRef;
            sel.end = eRef;
            sel.rectangle = false;
            // The formatter takes the range directly, so the user's own
            // selection is left untouched.
            format_terminal_text(session->terminal, GHOSTTY_FORMATTER_FORMAT_PLAIN,
                                 true, true, &sel, result);
        }
    }
    return utf8_to_jstring(env, result.data(), result.size());
}

JNIEXPORT jintArray JNICALL
Java_com_tinyhack_ssh_terminal_NativeBridge_nativeGetPromptRows(
    JNIEnv* env, jclass clazz, jlong sessionPtr)
{
    (void)clazz;
    auto* session = reinterpret_cast<NativeSession*>(sessionPtr);
    if (!session || session->is_closed.load() || !session->terminal) return env->NewIntArray(0);
    std::lock_guard<std::mutex> lock(session->session_mutex);
    auto prompts = collectPromptRows(session->terminal);
    jintArray arr = env->NewIntArray(prompts.size());
    if (arr && !prompts.empty()) {
        std::vector<jint> jprompts;
        jprompts.reserve(prompts.size());
        for (auto v : prompts) jprompts.push_back((jint)v);
        env->SetIntArrayRegion(arr, 0, prompts.size(), jprompts.data());
    }
    return arr;
}

} // extern "C"
