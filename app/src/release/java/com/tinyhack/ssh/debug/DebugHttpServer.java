package com.tinyhack.ssh.debug;

import com.tinyhack.ssh.service.TerminalService;
import com.tinyhack.ssh.view.TerminalView;

import java.util.function.BooleanSupplier;

/** No-op stub for release builds so debug HTTP server code is never packaged. */
public class DebugHttpServer {
    public static volatile TerminalView debugTerminalView = null;
    public static volatile Runnable fullscreenToggle = null;
    public static volatile BooleanSupplier fullscreenState = null;

    public DebugHttpServer(TerminalService service, int port) {}

    public void start() {}

    public void stop() {}

    public boolean isRunning() {
        return false;
    }
}
