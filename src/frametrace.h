/* frametrace.h: frame_trace (scion.h), the diagnostics of a running renderer. Included once by each host (host.cpp, host_linux.cpp). */
#pragma once
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <deque>
#include <mutex>
#include <string>
#ifndef _WIN32
#include <system_error>
#include <thread>
#endif
/* Redirected stderr can block for hundreds of milliseconds. Keep frame
   diagnostics ordered and bounded without making the renderer wait for I/O.
   One drain runs at a time, on a worker, and only when tracing is enabled. */
static std::mutex frame_log_mu;
static std::condition_variable frame_log_idle;
static std::deque<std::string> frame_log;
static bool frame_log_active;
static unsigned frame_log_dropped;
static void drain_frame_log() {
    std::unique_lock lock(frame_log_mu);
    while (!frame_log.empty()) {
        std::string line = std::move(frame_log.front());
        frame_log.pop_front();
        unsigned dropped = frame_log_dropped;
        frame_log_dropped = 0;
        lock.unlock();
        if (dropped) fprintf(stderr, "scion: dropped %u frame diagnostics\n", dropped);
        auto start = std::chrono::steady_clock::now();
        fwrite(line.data(), 1, line.size(), stderr);
        auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
        if (elapsed >= 32 && getenv("SCION_PROFILE_FRAMES"))
            fprintf(stderr, "scion: frame diagnostic write blocked for %lld ms\n", (long long)elapsed);
        lock.lock();
    }
    frame_log_active = false;
    frame_log_idle.notify_all();
}
/* true: a worker will drain the queue */
static bool start_frame_log() {
#ifdef _WIN32
    return TrySubmitThreadpoolCallback([](PTP_CALLBACK_INSTANCE, void *) { drain_frame_log(); }, nullptr, nullptr);
#else
    try { std::thread(drain_frame_log).detach(); } catch (const std::system_error &) { return false; }
    return true;
#endif
}
void frame_trace(const char *format, ...) {
    char line[1024];
    va_list args;
    va_start(args, format);
    int n = vsnprintf(line, sizeof line, format, args);
    va_end(args);
    if (n <= 0) return;
    if ((size_t)n >= sizeof line) line[sizeof line - 2] = '\n';
    std::lock_guard lock(frame_log_mu);
    if (frame_log.size() >= 128) { ++frame_log_dropped; return; }
    if (!frame_log_active) {
        if (!start_frame_log()) { ++frame_log_dropped; return; }
        frame_log_active = true;
    }
    frame_log.emplace_back(line);
}
/* before the process exits: what is queued, for up to two seconds */
static void frame_trace_finish() {
    std::unique_lock lock(frame_log_mu);
    frame_log_idle.wait_for(lock, std::chrono::seconds(2), [] { return !frame_log_active; });
}
