// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// How the engines talk to the app: one JSON object per line on stdout.
//
//   {"type":"progress","fraction":0.42,"stage":"Transcribing meeting audio"}
//   {"type":"done"}
//   {"type":"error","message":"..."}
//
// Diagnostics go to stderr. SIGTERM/SIGINT request a clean, prompt stop:
// partial results already written stay valid and processing can resume.
#pragma once

#include <QJsonObject>
#include <QString>

#include <atomic>

namespace engine {

extern std::atomic<bool> g_abort;

void installSignalHandlers();
// Lowers CPU and I/O priority so a call running at the same time keeps
// priority over transcription. `idle`: the lowest there is, so the engine
// only uses what nothing else wants (the live transcript during a meeting:
// when the computer is busy it falls behind and catches up later).
void lowerPriority(bool idle = false);
void emitEvent(const QJsonObject &event);
void progress(double fraction, const QString &stage);
void fail(const QString &message);  // emits an error event and exits(1)
QString executableDir();
// Writes JSON atomically (temporary file + rename).
bool writeJsonFile(const QString &path, const QJsonObject &object, QString *error);
// Physical cores minus one, at least one: leaves room for the call itself.
int defaultThreads();

// The graphics card the engines use (after ggml has loaded its backends).
struct Gpu {
    void *device = nullptr;  // ggml_backend_dev_t
    int index = -1;          // among ggml's GPU devices, in ggml's order (whisper's gpu_device)
    QString name;
    size_t freeBytes = 0, totalBytes = 0;
    bool valid() const { return device != nullptr; }
};
// The graphics card to use: a dedicated card (NVIDIA, AMD, Intel Arc) if
// there is one, the one with the most memory; otherwise the graphics built
// into the processor. Invalid when there is none (or no Vulkan driver).
Gpu pickGpu();

// For testing the fallbacks without a broken card: AFTERLINE_GPU_FAIL=load
// makes loading the model on the card fail, =run makes the first piece of
// work on the card fail. True once for the matching stage, then false.
bool simulateGpuFailure(const char *stage);

}  // namespace engine
