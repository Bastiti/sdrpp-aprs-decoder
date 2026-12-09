// APRS decoder module for SDR++: 1200 bd AFSK on a narrow FM channel -> AX.25 -> APRS, with a station map,
// packet log, messages, a KISS TCP server for other APRS software and an optional log file.
#include <utils/net.h>   // first: winsock2.h must come before anything that pulls in windows.h
#include <imgui.h>
#include <config.h>
#include <core.h>
#include <gui/gui.h>
#include <gui/style.h>
#include <module.h>
#include <signal_path/signal_path.h>
#include <dsp/sink/handler_sink.h>
#include <utils/flog.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <thread>
#include "../core/decoder.h"
#include "store.h"
#include "ui.h"

SDRPP_MOD_INFO{
    /* Name:            */ "aprs_decoder",
    /* Description:     */ "APRS (1200 bd AFSK) decoder with station map",
    /* Author:          */ "on4bcy",
    /* Version:         */ 0, 1, 0,
    /* Max instances    */ -1
};

ConfigManager config;

// Serves decoded frames as KISS over TCP (receive only), e.g. for Xastir, YAAC or APRSdroid
class KissServer {
public:
    ~KissServer() { stop(); }

    bool start(int port, std::string& err) {
        stop();
        try {
            listener = net::listen("0.0.0.0", port);
        }
        catch (const std::exception& e) {
            err = std::string("KISS: ") + e.what();
            return false;
        }
        running = true;
        thread = std::thread([this]() {
            while (running) {
                std::shared_ptr<net::Socket> s;
                try {
                    s = listener->accept(nullptr, 500);
                }
                catch (...) { break; }
                if (!s) { continue; }
                std::lock_guard<std::mutex> lk(mtx);
                clients.push_back(s);
            }
        });
        return true;
    }

    void stop() {
        running = false;
        if (listener) { listener->stop(); }
        if (thread.joinable()) { thread.join(); }
        listener.reset();
        std::lock_guard<std::mutex> lk(mtx);
        for (auto& c : clients) { c->close(); }
        clients.clear();
    }

    void send(const std::vector<uint8_t>& frame) {
        auto k = aprs::kissEncode(frame);
        std::lock_guard<std::mutex> lk(mtx);
        for (auto& c : clients) {
            if (c->isOpen()) { c->send(k.data(), k.size()); }
        }
        clients.erase(std::remove_if(clients.begin(), clients.end(), [](auto& c) { return !c->isOpen(); }), clients.end());
    }

    int count() {
        std::lock_guard<std::mutex> lk(mtx);
        return (int)clients.size();
    }

    bool active() const { return running; }

private:
    std::shared_ptr<net::Listener> listener;
    std::vector<std::shared_ptr<net::Socket>> clients;
    std::mutex mtx;
    std::thread thread;
    std::atomic<bool> running{ false };
};

class AprsModule : public ModuleManager::Instance {
public:
    AprsModule(std::string name) : name(name), ui(name, store, (std::filesystem::u8path(core::args["root"].s()) / "aprs_tiles").u8string()) {
        config.acquire();
        if (!config.conf.contains(name) || !config.conf[name].is_object()) { config.conf[name] = json::object(); }
        auto& c = config.conf[name];
        if (c.contains("window")) { ui.showWindow = c["window"]; }
        if (c.contains("locator")) { snprintf(ui.locator, sizeof(ui.locator), "%s", ((std::string)c["locator"]).c_str()); }
        if (c.contains("tilesOnline")) { ui.tilesOnline = c["tilesOnline"]; }
        if (c.contains("tileUrl")) { snprintf(ui.tileUrl, sizeof(ui.tileUrl), "%s", ((std::string)c["tileUrl"]).c_str()); }
        if (c.contains("kiss")) { ui.kissEnabled = c["kiss"]; }
        if (c.contains("kissPort")) { ui.kissPort = c["kissPort"]; }
        if (c.contains("log")) { ui.logToFile = c["log"]; }
        config.release();
        saveConfig();   // writes the defaults on first use
        ui.logPath = (std::filesystem::u8path(core::args["root"].s()) / ("aprs_" + name + ".log")).u8string();
        ui.applyMapSource();
        applyServices();

        decoder.onFrame = [this](const std::vector<uint8_t>& f) { onFrame(f); };
        vfo = sigpath::vfoManager.createVFO(name, ImGui::WaterfallVFO::REF_CENTER, 0, BANDWIDTH, aprs::Decoder::SAMPLE_RATE, BANDWIDTH, BANDWIDTH, true);
        vfo->setSnapInterval(1);
        sink.init(vfo->output, handler, this);
        sink.start();

        redrawHandler.ctx = this;
        redrawHandler.handler = fftRedraw;
        gui::waterfall.onFFTRedraw.bindHandler(&redrawHandler);
        inputHandler.ctx = this;
        inputHandler.handler = waterfallInput;
        gui::waterfall.onInputProcess.bindHandler(&inputHandler);
        gui::menu.registerEntry(name, menuHandler, this, this);
    }

    ~AprsModule() {
        gui::menu.removeEntry(name);
        gui::waterfall.onFFTRedraw.unbindHandler(&redrawHandler);
        gui::waterfall.onInputProcess.unbindHandler(&inputHandler);
        if (enabled) {
            sink.stop();
            sigpath::vfoManager.deleteVFO(vfo);
        }
        kiss.stop();
        if (logFile) { fclose(logFile); }
    }

    void postInit() {}

    void enable() {
        double bw = gui::waterfall.getBandwidth();
        vfo = sigpath::vfoManager.createVFO(name, ImGui::WaterfallVFO::REF_CENTER, std::clamp<double>(0, -bw / 2.0, bw / 2.0), BANDWIDTH,
                                            aprs::Decoder::SAMPLE_RATE, BANDWIDTH, BANDWIDTH, true);
        vfo->setSnapInterval(1);
        sink.setInput(vfo->output);
        sink.start();
        enabled = true;
    }

    void disable() {
        sink.stop();
        sigpath::vfoManager.deleteVFO(vfo);
        enabled = false;
    }

    bool isEnabled() { return enabled; }

private:
    static constexpr double BANDWIDTH = 12500;

    static void handler(dsp::complex_t* data, int count, void* ctx) {
        auto* _this = (AprsModule*)ctx;
        _this->decoder.processIq(reinterpret_cast<const aprs::cf*>(data), count);
        _this->dcd = _this->decoder.afsk.dcd();
        _this->level = _this->decoder.afsk.level();
    }

    void onFrame(const std::vector<uint8_t>& f) {
        aprs::Ax25Frame ax;
        if (!aprs::parseAx25(f, ax)) { return; }
        aprs::Packet p;
        aprs::parseAprs(ax, p);
        time_t now = time(nullptr);
        store.add(p, now);
        kiss.send(f);
        std::lock_guard<std::mutex> lk(logMtx);
        if (logFile) {
            char ts[32];
            struct tm tm;
#ifdef _WIN32
            localtime_s(&tm, &now);
#else
            localtime_r(&now, &tm);
#endif
            strftime(ts, sizeof ts, "%Y-%m-%d %H:%M:%S", &tm);
            fprintf(logFile, "%s %s\n", ts, ax.tnc2().c_str());
            fflush(logFile);
        }
    }

    // Start/stop the KISS server and the log file to match the settings
    void applyServices() {
        if (ui.kissEnabled && (!kiss.active() || kissPort != ui.kissPort)) {
            ui.kissError.clear();
            if (kiss.start(ui.kissPort, ui.kissError)) { kissPort = ui.kissPort; }
            else { flog::error("{}", ui.kissError); }
        }
        else if (!ui.kissEnabled && kiss.active()) {
            kiss.stop();
            ui.kissError.clear();
        }
        std::lock_guard<std::mutex> lk(logMtx);
        if (ui.logToFile && !logFile) {
            logFile = fopen(ui.logPath.c_str(), "a");
            if (!logFile) { flog::error("APRS: cannot open {}", ui.logPath); }
        }
        else if (!ui.logToFile && logFile) {
            fclose(logFile);
            logFile = nullptr;
        }
    }

    static void menuHandler(void* ctx) {
        auto* _this = (AprsModule*)ctx;
        if (!_this->enabled) { style::beginDisabled(); }
        _this->ui.dcd = _this->dcd;
        _this->ui.kissClients = _this->kiss.count();
        if (_this->ui.drawMenu()) {
            _this->applyServices();
            _this->saveConfig();
        }
        if (!_this->enabled) { style::endDisabled(); }
    }

    static void fftRedraw(ImGui::WaterFall::FFTRedrawArgs args, void* ctx) {
        auto* _this = (AprsModule*)ctx;
        if (!_this->enabled) { return; }
        _this->ui.dcd = _this->dcd;
        _this->ui.level = _this->level;
        if (_this->ui.drawWindow()) { _this->saveConfig(); }
    }

    // Runs before the waterfall handles the mouse: clicks and drags on the window must not tune the waterfall
    static void waterfallInput(ImGui::WaterFall::InputHandlerArgs args, void* ctx) {
        auto* _this = (AprsModule*)ctx;
        if (_this->enabled && _this->ui.wantsInput()) { gui::waterfall.inputHandled = true; }
    }

    void saveConfig() {
        config.acquire();
        auto& c = config.conf[name];
        c["window"] = ui.showWindow;
        c["locator"] = std::string(ui.locator);
        c["tilesOnline"] = ui.tilesOnline;
        c["tileUrl"] = std::string(ui.tileUrl);
        c["kiss"] = ui.kissEnabled;
        c["kissPort"] = ui.kissPort;
        c["log"] = ui.logToFile;
        config.release(true);
    }

    std::string name;
    bool enabled = true;
    aprs::Decoder decoder;
    Store store;
    AprsUi ui;
    KissServer kiss;
    int kissPort = 0;
    std::mutex logMtx;
    FILE* logFile = nullptr;
    std::atomic<bool> dcd{ false };
    std::atomic<float> level{ 0 };

    VFOManager::VFO* vfo;
    dsp::sink::Handler<dsp::complex_t> sink;
    EventHandler<ImGui::WaterFall::FFTRedrawArgs> redrawHandler;
    EventHandler<ImGui::WaterFall::InputHandlerArgs> inputHandler;
};

MOD_EXPORT void _INIT_() {
    json def = json({});
    config.setPath(core::args["root"].s() + "/aprs_decoder_config.json");
    config.load(def);
    config.enableAutoSave();
}

MOD_EXPORT ModuleManager::Instance* _CREATE_INSTANCE_(std::string name) { return new AprsModule(name); }

MOD_EXPORT void _DELETE_INSTANCE_(void* instance) { delete (AprsModule*)instance; }

MOD_EXPORT void _END_() {
    config.disableAutoSave();
    config.save();
}
