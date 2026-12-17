// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// macOS implementation of the audio graph view (see PipeWireGraph.h): the
// playback and recording devices, the defaults, and which applications are
// playing or recording sound right now (Core Audio process objects, macOS
// 14.2+). A background thread looks every 1.5 s and reports what changed, as
// on Windows.
#include "audio/PipeWireGraph.h"
#include "audio/mac/MacCommon.h"

#include <unistd.h>

#include <atomic>
#include <cctype>
#include <condition_variable>
#include <map>
#include <thread>

namespace afterline::audio {

using namespace mac;

struct PipeWireGraph::Impl {
    std::thread thread;
    std::mutex wakeMutex;
    std::condition_variable wake;
    bool quit = false;
    std::atomic<bool> connected{false};

    mutable std::mutex mutex;  // guards the state below
    std::map<uint32_t, NodeInfo> nodes;
    std::map<std::string, uint32_t> ids;  // stable key -> node id
    uint32_t nextId = 1;
    std::string defaultSink, defaultSource;

    std::mutex listenerMutex;
    std::map<int, Listener> listeners;
    int nextListener = 1;

    uint32_t idFor(const std::string &key)
    {
        auto it = ids.find(key);
        if (it != ids.end())
            return it->second;
        ids[key] = nextId;
        return nextId++;
    }

    void emit(GraphEvent::Type type, uint32_t id = 0)
    {
        std::map<int, Listener> copy;
        {
            std::lock_guard<std::mutex> lock(listenerMutex);
            copy = listeners;
        }
        for (auto &[h, l] : copy)
            l(GraphEvent{type, id});
    }

    static bool scan(std::map<std::string, NodeInfo> &found, std::string &sink, std::string &source)
    {
        const auto devices = allDevices();
        if (devices.empty())
            return false;
        for (AudioDeviceID id : devices) {
            const std::string uid = deviceUID(id);
            if (uid.empty() || uid.rfind("afterline-", 0) == 0)
                continue;  // AfterLine's own capture devices
            for (bool input : {false, true}) {
                if (deviceChannels(id, input) <= 0)
                    continue;
                NodeInfo n;
                n.mediaClass = input ? "Audio/Source" : "Audio/Sink";
                n.name = uid;
                n.description = deviceName(id);
                found[std::string(input ? "src:" : "sink:") + uid] = n;
            }
        }
        sink = deviceUID(defaultDevice(false));
        source = deviceUID(defaultDevice(true));
        const int self = int(getpid());
        for (const auto &p : audioProcesses()) {
            for (bool input : {false, true}) {
                if (!(input ? p.input : p.output))
                    continue;
                NodeInfo n;
                n.mediaClass = input ? "Stream/Input/Audio" : "Stream/Output/Audio";
                n.pid = p.pid;
                n.ours = p.pid == self;
                n.appBinary = appForPid(p.pid);
                if (n.appBinary.empty())
                    continue;
                n.appName = n.appBinary;
                n.name = n.appBinary + "." + std::to_string(p.pid);
                n.description = n.appName;
                found[std::string(input ? "in:" : "out:") + n.name] = n;
            }
        }
        return true;
    }

    void run()
    {
        while (true) {
            std::map<std::string, NodeInfo> found;
            std::string sink, source;
            const bool ok = scan(found, sink, source);
            std::vector<std::pair<GraphEvent::Type, uint32_t>> events;
            {
                std::lock_guard<std::mutex> lock(mutex);
                std::map<uint32_t, NodeInfo> next;
                for (auto &[key, n] : found) {
                    n.id = idFor(key);
                    n.serial = n.id;
                    auto old = nodes.find(n.id);
                    if (old == nodes.end())
                        events.push_back({GraphEvent::NodeAdded, n.id});
                    else if (old->second.description != n.description)
                        events.push_back({GraphEvent::NodeChanged, n.id});
                    next[n.id] = n;
                }
                for (const auto &[id, n] : nodes)
                    if (!next.count(id))
                        events.push_back({GraphEvent::NodeRemoved, id});
                nodes.swap(next);
                if (sink != defaultSink || source != defaultSource)
                    events.push_back({GraphEvent::DefaultsChanged, 0});
                defaultSink = sink;
                defaultSource = source;
            }
            const bool was = connected.exchange(ok);
            if (was && !ok)
                events.push_back({GraphEvent::Disconnected, 0});
            for (const auto &[type, id] : events)
                emit(type, id);
            std::unique_lock<std::mutex> lock(wakeMutex);
            if (wake.wait_for(lock, std::chrono::milliseconds(1500), [this] { return quit; }))
                return;
        }
    }
};

PipeWireGraph::PipeWireGraph() = default;
PipeWireGraph::~PipeWireGraph() { stop(); }

bool PipeWireGraph::start(std::string *error)
{
    if (d)
        return true;
    d = std::make_unique<Impl>();
    std::map<std::string, NodeInfo> found;
    std::string sink, source;
    if (d->scan(found, sink, source)) {
        for (auto &[key, n] : found) {
            n.id = d->idFor(key);
            n.serial = n.id;
            d->nodes[n.id] = n;
        }
        d->defaultSink = sink;
        d->defaultSource = source;
        d->connected = true;
    } else if (error) {
        *error = "macOS reports no audio devices";
    }
    d->thread = std::thread([impl = d.get()] { impl->run(); });
    return true;
}

void PipeWireGraph::stop()
{
    if (!d)
        return;
    {
        std::lock_guard<std::mutex> lock(d->wakeMutex);
        d->quit = true;
    }
    d->wake.notify_all();
    if (d->thread.joinable())
        d->thread.join();
    d.reset();
}

bool PipeWireGraph::running() const { return d != nullptr; }
bool PipeWireGraph::connected() const { return d && d->connected.load(); }
pw_core *PipeWireGraph::core() const { return nullptr; }

void PipeWireGraph::sync()
{
    if (d)
        d->wake.notify_all();
}

std::vector<NodeInfo> PipeWireGraph::nodes() const
{
    std::vector<NodeInfo> out;
    if (!d)
        return out;
    std::lock_guard<std::mutex> lock(d->mutex);
    for (const auto &[id, n] : d->nodes)
        out.push_back(n);
    return out;
}

std::vector<PortInfo> PipeWireGraph::ports() const { return {}; }

bool PipeWireGraph::node(uint32_t id, NodeInfo *out) const
{
    if (!d)
        return false;
    std::lock_guard<std::mutex> lock(d->mutex);
    auto it = d->nodes.find(id);
    if (it == d->nodes.end())
        return false;
    if (out)
        *out = it->second;
    return true;
}

std::string PipeWireGraph::defaultSinkName() const
{
    if (!d)
        return {};
    std::lock_guard<std::mutex> lock(d->mutex);
    return d->defaultSink;
}

std::string PipeWireGraph::defaultSourceName() const
{
    if (!d)
        return {};
    std::lock_guard<std::mutex> lock(d->mutex);
    return d->defaultSource;
}

std::string PipeWireGraph::serverVersion() const { return d ? "macOS Core Audio" : std::string(); }

int PipeWireGraph::addListener(Listener listener)
{
    if (!d)
        return 0;
    std::lock_guard<std::mutex> lock(d->listenerMutex);
    const int h = d->nextListener++;
    d->listeners[h] = std::move(listener);
    return h;
}

void PipeWireGraph::removeListener(int handle)
{
    if (!d)
        return;
    std::lock_guard<std::mutex> lock(d->listenerMutex);
    d->listeners.erase(handle);
}

PipeWireGraph::Lock::Lock(const PipeWireGraph &) : m_loop(nullptr) {}
PipeWireGraph::Lock::~Lock() = default;

}  // namespace afterline::audio
