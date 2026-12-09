#pragma once
#include "map.h"
#include "store.h"
#include <imgui.h>
#include <string>

class AprsUi {
public:
    AprsUi(const std::string& name, Store& store, const std::string& tileCacheDir);

    // Both return true when a persisted setting changed
    bool drawMenu();
    bool drawWindow();
    // True when mouse or keyboard input belongs to the window, so the waterfall behind it must ignore it
    bool wantsInput();

    // Settings (persisted by the module)
    bool showWindow = true;
    char locator[16] = "";
    bool tilesOnline = true;
    char tileUrl[256] = "https://tile.openstreetmap.org/{z}/{x}/{y}.png";
    bool kissEnabled = false;
    int kissPort = 8001;
    bool logToFile = false;

    // Live state pushed by the module every frame
    bool dcd = false;
    float level = 0;
    int kissClients = 0;
    std::string kissError;
    std::string logPath;

    void applyMapSource();

private:
    void header();
    void mapTab();
    void stationsTab();
    void packetsTab();
    void messagesTab();
    void stationDetails(const Station& s);
    bool home(double& lat, double& lon) const;

    std::string name;
    Store& st;
    TileMap map;
    std::string selected;
    char filter[64] = "";
    bool follow = true;
    uint64_t seenSerial = 0;
    bool centerPending = false;
    int tabRequest = -1;

    bool winVisible = false, typing = false, captured = false;
    ImVec2 winMin, winMax;
};
