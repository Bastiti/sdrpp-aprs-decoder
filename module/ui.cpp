#include "ui.h"
#include <gui/style.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

using namespace aprs;

static const ImVec4 DIM(0.62f, 0.62f, 0.62f, 1.0f);

// Marker colours by what the station is; the legend under the map uses the same table
enum Category { CAT_MOBILE, CAT_FIXED, CAT_DIGI, CAT_WX, CAT_OBJECT, CAT_COUNT };
static const char* catName[CAT_COUNT] = { "Mobile", "Fixed", "Digi / iGate", "Weather", "Object" };
static const ImU32 catColor[CAT_COUNT] = { IM_COL32(232, 118, 20, 255), IM_COL32(52, 101, 196, 255), IM_COL32(36, 150, 70, 255),
                                          IM_COL32(20, 170, 190, 255), IM_COL32(150, 70, 180, 255) };

static Category category(const Station& s) {
    if (s.isObject) { return CAT_OBJECT; }
    char c = s.symCode;
    if (c == '_' || (s.symTable == '/' && c == 'W') || s.wx.valid) { return CAT_WX; }
    if (c == '#' || c == '&' || (s.symTable == '/' && (c == 'r' || c == 'n'))) { return CAT_DIGI; }
    static const char* mob = "><abfjkpsuvURXYO^'=CeP";
    if (strchr(mob, c) || (!std::isnan(s.speedKmh) && s.speedKmh > 3)) { return CAT_MOBILE; }
    return CAT_FIXED;
}

static std::string ago(time_t then, time_t now) {
    long d = (long)(now - then);
    char b[32];
    if (d < 60) { snprintf(b, sizeof b, "%ld s", std::max(0L, d)); }
    else if (d < 3600) { snprintf(b, sizeof b, "%ld min", d / 60); }
    else if (d < 86400) { snprintf(b, sizeof b, "%ld h %02ld", d / 3600, (d % 3600) / 60); }
    else { snprintf(b, sizeof b, "%ld d", d / 86400); }
    return b;
}

static std::string clockStr(time_t t) {
    char b[16];
    struct tm tm;
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    strftime(b, sizeof b, "%H:%M:%S", &tm);
    return b;
}

static bool matches(const std::string& hay, const char* needle) {
    if (!needle[0]) { return true; }
    std::string h = hay, n = needle;
    for (auto& c : h) { c = (char)tolower((unsigned char)c); }
    for (auto& c : n) { c = (char)tolower((unsigned char)c); }
    return h.find(n) != std::string::npos;
}

AprsUi::AprsUi(const std::string& name, Store& store, const std::string& tileCacheDir)
    : name(name), st(store), map(tileCacheDir, "SDRPP-APRS-Decoder/0.1 (SDR++ module; +https://github.com/Bastiti)") {}

void AprsUi::applyMapSource() {
    map.setSource(tileUrl, tilesOnline);
    double la, lo;
    bool h = home(la, lo);
    map.setHome(h, la, lo);
    if (h && !map.centered()) { map.centerOn(la, lo, 9); }
}

bool AprsUi::home(double& lat, double& lon) const { return locatorToLatLon(locator, lat, lon); }

bool AprsUi::drawMenu() {
    bool changed = false;
    float w = ImGui::GetContentRegionAvail().x;
    changed |= ImGui::Checkbox(("Show window##aprs_win_" + name).c_str(), &showWindow);

    ImGui::LeftLabel("Home locator");
    ImGui::SetNextItemWidth(w - ImGui::GetCursorPosX());
    if (ImGui::InputText(("##aprs_loc_" + name).c_str(), locator, sizeof(locator))) {
        applyMapSource();
        changed = true;
    }
    double la, lo;
    if (locator[0] && !home(la, lo)) { ImGui::TextColored(ImVec4(0.9f, 0.4f, 0.3f, 1), "Not a Maidenhead locator (e.g. JO20ow)"); }

    if (ImGui::Checkbox(("Download map tiles##aprs_tiles_" + name).c_str(), &tilesOnline)) {
        applyMapSource();
        changed = true;
    }
    if (ImGui::TreeNode(("Tile server##aprs_tsrv_" + name).c_str())) {
        ImGui::SetNextItemWidth(w - ImGui::GetCursorPosX());
        if (ImGui::InputText(("##aprs_url_" + name).c_str(), tileUrl, sizeof(tileUrl), ImGuiInputTextFlags_EnterReturnsTrue)) {
            applyMapSource();
            changed = true;
        }
        ImGui::TextColored(DIM, "XYZ template: {z} {x} {y}, Enter to apply");
        ImGui::TreePop();
    }

    if (ImGui::Checkbox(("KISS TCP server##aprs_kiss_" + name).c_str(), &kissEnabled)) { changed = true; }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(std::max(60.0f, w - ImGui::GetCursorPosX()));
    if (ImGui::InputInt(("##aprs_kissport_" + name).c_str(), &kissPort, 0, 0)) {
        kissPort = std::clamp(kissPort, 1, 65535);
        changed = true;
    }
    if (kissEnabled) {
        if (!kissError.empty()) { ImGui::TextColored(ImVec4(0.9f, 0.4f, 0.3f, 1), "%s", kissError.c_str()); }
        else { ImGui::TextColored(DIM, "Port %d, %d client%s", kissPort, kissClients, kissClients == 1 ? "" : "s"); }
    }
    if (ImGui::Checkbox(("Log packets to file##aprs_log_" + name).c_str(), &logToFile)) { changed = true; }
    if (logToFile && !logPath.empty()) {
        ImGui::TextColored(DIM, "%s", logPath.c_str());
        if (ImGui::IsItemHovered()) { ImGui::SetTooltip("%s", logPath.c_str()); }
    }

    uint64_t pk, ns;
    {
        std::lock_guard<std::mutex> lk(st.mtx);
        pk = st.packets;
        ns = st.stations.size();
    }
    ImGui::TextColored(dcd ? ImVec4(0.35f, 0.8f, 0.35f, 1) : DIM, dcd ? "DCD" : "idle");
    ImGui::SameLine();
    ImGui::Text("%llu packets, %llu stations", (unsigned long long)pk, (unsigned long long)ns);
    return changed;
}

bool AprsUi::wantsInput() {
    if (!winVisible) {
        captured = typing = false;
        return false;
    }
    ImVec2 mp = ImGui::GetMousePos();
    bool inside = mp.x >= winMin.x && mp.x < winMax.x && mp.y >= winMin.y && mp.y < winMax.y;
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsMouseClicked(ImGuiMouseButton_Right)) { captured = inside; }
    else if (!ImGui::IsMouseDown(ImGuiMouseButton_Left) && !ImGui::IsMouseDown(ImGuiMouseButton_Right)) { captured = false; }
    return inside || captured || typing;
}

bool AprsUi::drawWindow() {
    winVisible = false;
    typing = false;
    if (!showWindow) { return false; }
    bool changed = false;
    ImGui::SetNextWindowSize(ImVec2(1000, 660), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(ImVec2(340, 110), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowBgAlpha(1.0f);
    bool open = true;
    if (ImGui::Begin(("APRS##aprs_window_" + name).c_str(), &open, ImGuiWindowFlags_NoCollapse)) {
        winMin = ImGui::GetWindowPos();
        winMax = ImVec2(winMin.x + ImGui::GetWindowSize().x, winMin.y + ImGui::GetWindowSize().y);
        winVisible = true;
        header();
        if (ImGui::BeginTabBar(("##aprs_tabs_" + name).c_str())) {
            const char* tabs[4] = { "Map", "Stations", "Packets", "Messages" };
            for (int i = 0; i < 4; i++) {
                ImGuiTabItemFlags f = tabRequest == i ? ImGuiTabItemFlags_SetSelected : 0;
                if (ImGui::BeginTabItem((std::string(tabs[i]) + "##aprs_tab_" + name).c_str(), nullptr, f)) {
                    switch (i) {
                    case 0: mapTab(); break;
                    case 1: stationsTab(); break;
                    case 2: packetsTab(); break;
                    case 3: messagesTab(); break;
                    }
                    ImGui::EndTabItem();
                }
            }
            tabRequest = -1;
            ImGui::EndTabBar();
        }
        typing = ImGui::GetIO().WantTextInput && ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows);
    }
    ImGui::End();
    if (!open) {
        showWindow = false;
        changed = true;
    }
    return changed;
}

void AprsUi::header() {
    uint64_t pk, msg, ns;
    {
        std::lock_guard<std::mutex> lk(st.mtx);
        pk = st.packets;
        msg = st.messages;
        ns = st.stations.size();
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 p = ImGui::GetCursorScreenPos();
    float h = ImGui::GetTextLineHeight();
    dl->AddCircleFilled(ImVec2(p.x + h / 2, p.y + h / 2), h / 2 - 1, dcd ? IM_COL32(70, 200, 80, 255) : IM_COL32(90, 90, 90, 255));
    ImGui::Dummy(ImVec2(h, h));
    ImGui::SameLine();
    // audio level after the AFSK prefilter
    ImVec2 q = ImGui::GetCursorScreenPos();
    float lw = 90, lv = std::clamp(level * 4.0f, 0.0f, 1.0f);
    dl->AddRectFilled(ImVec2(q.x, q.y + 3), ImVec2(q.x + lw, q.y + h - 3), IM_COL32(60, 60, 60, 255));
    dl->AddRectFilled(ImVec2(q.x, q.y + 3), ImVec2(q.x + lw * lv, q.y + h - 3), IM_COL32(150, 190, 150, 255));
    ImGui::Dummy(ImVec2(lw, h));
    ImGui::SameLine(0, 14);
    ImGui::Text("%llu packets   %llu stations   %llu messages", (unsigned long long)pk, (unsigned long long)ns, (unsigned long long)msg);
    double la, lo;
    if (home(la, lo)) {
        ImGui::SameLine(0, 14);
        ImGui::TextColored(DIM, "home %s", locator);
    }
    ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - 60);
    if (ImGui::Button(("Clear##aprs_clear_" + name).c_str(), ImVec2(60, 0))) {
        st.clear();
        selected.clear();
    }
}

void AprsUi::mapTab() {
    time_t now = time(nullptr);
    std::vector<MapMarker> markers;
    Station sel;
    bool haveSel = false;
    {
        std::lock_guard<std::mutex> lk(st.mtx);
        for (auto& [k, s] : st.stations) {
            if (!s.hasPos || s.killed) { continue; }
            MapMarker m;
            m.id = k;
            m.label = k;
            m.lat = s.lat;
            m.lon = s.lon;
            m.color = catColor[category(s)];
            m.selected = k == selected;
            m.stale = now - s.last > 1800;
            for (auto& f : s.track) { m.track.push_back({ f.lat, f.lon }); }
            markers.push_back(std::move(m));
            if (k == selected) {
                sel = s;
                haveSel = true;
            }
        }
    }
    if (!map.centered() && !markers.empty()) {   // no home locator: start at the first station heard
        map.centerOn(markers.front().lat, markers.front().lon, 9);
    }
    if (haveSel && centerPending) {
        map.centerOn(sel.lat, sel.lon, std::max(map.zoom, 11));
        centerPending = false;
    }
    float side = haveSel ? 300.0f : 0.0f;
    float legendH = ImGui::GetTextLineHeightWithSpacing() + 4;
    ImVec2 avail = ImGui::GetContentRegionAvail();
    ImGui::BeginGroup();
    std::string c = map.draw(("##aprs_map_" + name).c_str(), ImVec2(avail.x - side - (side > 0 ? 8 : 0), avail.y - legendH), markers);
    if (!c.empty()) { selected = c; }
    if (!map.hovered.empty() && map.hovered != selected) {
        std::lock_guard<std::mutex> lk(st.mtx);
        auto it = st.stations.find(map.hovered);
        if (it != st.stations.end()) {
            const Station& s = it->second;
            ImGui::BeginTooltip();
            ImGui::Text("%s", s.name.c_str());
            ImGui::TextColored(DIM, "%s, %s ago, %d packet%s", symbolName(s.symTable, s.symCode).c_str(), ago(s.last, now).c_str(),
                               s.packets, s.packets == 1 ? "" : "s");
            if (!s.comment.empty()) { ImGui::TextUnformatted(s.comment.c_str()); }
            ImGui::EndTooltip();
        }
    }
    // legend
    ImDrawList* dl = ImGui::GetWindowDrawList();
    for (int i = 0; i < CAT_COUNT; i++) {
        ImVec2 p = ImGui::GetCursorScreenPos();
        float r = ImGui::GetTextLineHeight() / 2;
        dl->AddCircleFilled(ImVec2(p.x + r, p.y + r + 2), r - 2, catColor[i]);
        ImGui::Dummy(ImVec2(2 * r, 2 * r));
        ImGui::SameLine(0, 4);
        ImGui::TextColored(DIM, "%s", catName[i]);
        ImGui::SameLine(0, 16);
    }
    ImGui::TextColored(DIM, "faded: not heard for 30 min");
    ImGui::EndGroup();
    if (haveSel) {
        ImGui::SameLine(0, 8);
        ImGui::BeginChild(("##aprs_detail_" + name).c_str(), ImVec2(side, avail.y), false);
        stationDetails(sel);
        ImGui::EndChild();
    }
}

void AprsUi::stationDetails(const Station& s) {
    time_t now = time(nullptr);
    ImGui::Text("%s", s.name.c_str());
    if (s.isObject) {
        ImGui::SameLine();
        ImGui::TextColored(DIM, "object from %s", s.sender.c_str());
    }
    ImGui::TextColored(DIM, "%s", symbolName(s.symTable, s.symCode).c_str());
    ImGui::Separator();
    if (ImGui::BeginTable(("##aprs_det_" + name).c_str(), 2, 0)) {
        ImGui::TableSetupColumn("k", ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableSetupColumn("v", ImGuiTableColumnFlags_WidthStretch);
        auto row = [](const char* k, const std::string& v) {
            if (v.empty()) { return; }
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::TextColored(DIM, "%s", k);
            ImGui::TableSetColumnIndex(1);
            ImGui::TextWrapped("%s", v.c_str());
        };
        char b[96];
        if (s.hasPos) {
            snprintf(b, sizeof b, "%.5f, %.5f", s.lat, s.lon);
            row("Position", b);
            row("Locator", latLonToLocator(s.lat, s.lon));
            double la, lo;
            if (home(la, lo)) {
                snprintf(b, sizeof b, "%.1f km at %.0f°", distanceKm(la, lo, s.lat, s.lon), bearingDeg(la, lo, s.lat, s.lon));
                row("From home", b);
            }
        }
        if (!std::isnan(s.speedKmh) && s.speedKmh > 0) {
            snprintf(b, sizeof b, "%.0f km/h", s.speedKmh);
            std::string v = b;
            if (s.course > 0) { v += ", heading " + std::to_string(s.course) + "°"; }
            row("Speed", v);
        }
        if (!std::isnan(s.altitudeM)) {
            snprintf(b, sizeof b, "%.0f m", s.altitudeM);
            row("Altitude", b);
        }
        row("Last heard", clockStr(s.last) + " (" + ago(s.last, now) + " ago)");
        row("Packets", std::to_string(s.packets));
        row("Heard", s.direct ? "direct" : "via digipeater");
        row("Path", s.path);
        row("Device", s.device);
        if (s.wx.valid) { row("Weather", s.wx.str()); }
        row("Comment", s.comment);
        row("Status", s.status);
        if (!s.track.empty()) { row("Track", std::to_string(s.track.size() + 1) + " positions"); }
        ImGui::EndTable();
    }
    if (ImGui::Button(("Centre##aprs_ctr_" + name).c_str())) {
        map.centerOn(s.lat, s.lon);
    }
    ImGui::SameLine();
    if (ImGui::Button(("Packets##aprs_pk_" + name).c_str())) {
        snprintf(filter, sizeof filter, "%s", s.name.c_str());
        tabRequest = 2;
    }
    ImGui::SameLine();
    if (ImGui::Button(("Close##aprs_cl_" + name).c_str())) { selected.clear(); }
}

void AprsUi::stationsTab() {
    ImGui::SetNextItemWidth(220);
    ImGui::InputTextWithHint(("##aprs_sfilt_" + name).c_str(), "filter", filter, sizeof(filter));
    time_t now = time(nullptr);
    double la = 0, lo = 0;
    bool h = home(la, lo);
    std::vector<Station> rows;
    {
        std::lock_guard<std::mutex> lk(st.mtx);
        for (auto& [k, s] : st.stations) {
            if (matches(k + " " + s.comment + " " + s.status + " " + s.device + " " + symbolName(s.symTable, s.symCode), filter)) { rows.push_back(s); }
        }
    }
    ImGuiTableFlags f = ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable |
                        ImGuiTableFlags_Sortable | ImGuiTableFlags_SizingFixedFit;
    if (ImGui::BeginTable(("##aprs_st_" + name).c_str(), 8, f, ImVec2(0, ImGui::GetContentRegionAvail().y))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Station");
        ImGui::TableSetupColumn("Type");
        ImGui::TableSetupColumn("Last heard", ImGuiTableColumnFlags_DefaultSort | ImGuiTableColumnFlags_PreferSortAscending);
        ImGui::TableSetupColumn("Pkts", ImGuiTableColumnFlags_PreferSortDescending);
        ImGui::TableSetupColumn("Locator");
        ImGui::TableSetupColumn("km");
        ImGui::TableSetupColumn("Via");
        ImGui::TableSetupColumn("Comment / status", ImGuiTableColumnFlags_WidthStretch | ImGuiTableColumnFlags_NoSort);
        ImGui::TableHeadersRow();
        if (ImGuiTableSortSpecs* ss = ImGui::TableGetSortSpecs(); ss && ss->SpecsCount) {
            int col = ss->Specs[0].ColumnIndex;
            bool asc = ss->Specs[0].SortDirection == ImGuiSortDirection_Ascending;
            auto dist = [&](const Station& s) { return h && s.hasPos ? distanceKm(la, lo, s.lat, s.lon) : 1e9; };
            auto cmp = [](auto x, auto y) { return x < y ? -1 : y < x ? 1 : 0; };
            std::stable_sort(rows.begin(), rows.end(), [&](const Station& a, const Station& b) {
                int c;
                switch (col) {
                case 0: c = cmp(a.name, b.name); break;
                case 1: c = cmp(symbolName(a.symTable, a.symCode), symbolName(b.symTable, b.symCode)); break;
                case 2: c = cmp(b.last, a.last); break;   // ascending = most recent first
                case 3: c = cmp(a.packets, b.packets); break;
                case 4: c = cmp(a.hasPos ? latLonToLocator(a.lat, a.lon) : "~", b.hasPos ? latLonToLocator(b.lat, b.lon) : "~"); break;
                case 5: c = cmp(dist(a), dist(b)); break;
                default: c = cmp(b.direct, a.direct); break;
                }
                return asc ? c < 0 : c > 0;
            });
        }
        ImGuiListClipper clip;
        clip.Begin((int)rows.size());
        while (clip.Step()) {
            for (int i = clip.DisplayStart; i < clip.DisplayEnd; i++) {
                const Station& s = rows[i];
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                if (ImGui::Selectable((s.name + "##aprs_srow_" + name).c_str(), s.name == selected, ImGuiSelectableFlags_SpanAllColumns)) {
                    selected = s.name;
                    if (s.hasPos) {
                        centerPending = true;
                        tabRequest = 0;
                    }
                }
                ImGui::TableSetColumnIndex(1);
                if (s.hasPos) { ImGui::TextUnformatted(symbolName(s.symTable, s.symCode).c_str()); }
                ImGui::TableSetColumnIndex(2);
                ImGui::Text("%s", ago(s.last, now).c_str());
                ImGui::TableSetColumnIndex(3);
                ImGui::Text("%d", s.packets);
                ImGui::TableSetColumnIndex(4);
                if (s.hasPos) { ImGui::TextUnformatted(latLonToLocator(s.lat, s.lon).c_str()); }
                ImGui::TableSetColumnIndex(5);
                if (s.hasPos && h) { ImGui::Text("%.1f", distanceKm(la, lo, s.lat, s.lon)); }
                ImGui::TableSetColumnIndex(6);
                ImGui::TextColored(s.direct ? ImVec4(0.45f, 0.8f, 0.45f, 1) : DIM, s.direct ? "direct" : "digi");
                ImGui::TableSetColumnIndex(7);
                std::string c = s.comment;
                if (!s.status.empty()) { c += (c.empty() ? "" : "  ") + std::string("[") + s.status + "]"; }
                if (s.wx.valid) { c = s.wx.str() + (c.empty() ? "" : "  ") + c; }
                ImGui::TextUnformatted(c.c_str());
            }
        }
        ImGui::EndTable();
    }
}

void AprsUi::packetsTab() {
    ImGui::SetNextItemWidth(220);
    ImGui::InputTextWithHint(("##aprs_pfilt_" + name).c_str(), "filter", filter, sizeof(filter));
    ImGui::SameLine();
    ImGui::Checkbox(("Follow##aprs_follow_" + name).c_str(), &follow);
    std::vector<const LogEntry*> rows;
    std::lock_guard<std::mutex> lk(st.mtx);
    for (auto& e : st.log) {
        if (matches(e.tnc2, filter)) { rows.push_back(&e); }
    }
    ImGuiTableFlags f = ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable |
                        ImGuiTableFlags_SizingFixedFit;
    if (ImGui::BeginTable(("##aprs_pk_" + name).c_str(), 5, f, ImVec2(0, ImGui::GetContentRegionAvail().y))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Time");
        ImGui::TableSetupColumn("From");
        ImGui::TableSetupColumn("Path");
        ImGui::TableSetupColumn("Type");
        ImGui::TableSetupColumn("Content", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableHeadersRow();
        ImGuiListClipper clip;
        clip.Begin((int)rows.size());
        while (clip.Step()) {
            for (int i = clip.DisplayStart; i < clip.DisplayEnd; i++) {
                const LogEntry& e = *rows[i];
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::TextColored(DIM, "%s", clockStr(e.t).c_str());
                ImGui::TableSetColumnIndex(1);
                ImGui::TextUnformatted(e.p.source.c_str());
                if (e.p.source != e.p.sender) {
                    ImGui::SameLine();
                    ImGui::TextColored(DIM, "(%s)", e.p.sender.c_str());
                }
                ImGui::TableSetColumnIndex(2);
                ImGui::TextColored(e.direct ? ImVec4(0.45f, 0.8f, 0.45f, 1) : DIM, "%s", e.p.frame.path().c_str());
                ImGui::TableSetColumnIndex(3);
                ImGui::TextUnformatted(typeName(e.p.type));
                ImGui::TableSetColumnIndex(4);
                ImGui::TextUnformatted(e.p.summary().c_str());
                if (ImGui::IsItemHovered()) { ImGui::SetTooltip("%s", e.tnc2.c_str()); }
            }
        }
        if (follow && st.serial != seenSerial) {
            ImGui::SetScrollHereY(1.0f);
            seenSerial = st.serial;
        }
        ImGui::EndTable();
    }
}

void AprsUi::messagesTab() {
    std::lock_guard<std::mutex> lk(st.mtx);
    ImGuiTableFlags f = ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable |
                        ImGuiTableFlags_SizingFixedFit;
    if (ImGui::BeginTable(("##aprs_msg_" + name).c_str(), 5, f, ImVec2(0, ImGui::GetContentRegionAvail().y))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Time");
        ImGui::TableSetupColumn("From");
        ImGui::TableSetupColumn("To");
        ImGui::TableSetupColumn("Id");
        ImGui::TableSetupColumn("Message", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableHeadersRow();
        for (auto& e : st.log) {
            if (e.p.type != PacketType::Message) { continue; }
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::TextColored(DIM, "%s", clockStr(e.t).c_str());
            ImGui::TableSetColumnIndex(1);
            ImGui::TextUnformatted(e.p.source.c_str());
            ImGui::TableSetColumnIndex(2);
            ImGui::TextUnformatted(e.p.addressee.c_str());
            ImGui::TableSetColumnIndex(3);
            ImGui::TextUnformatted(e.p.msgId.c_str());
            ImGui::TableSetColumnIndex(4);
            if (e.p.isAck || e.p.isRej) { ImGui::TextColored(DIM, "%s", e.p.isAck ? "ack" : "rej"); }
            else { ImGui::TextWrapped("%s", e.p.text.c_str()); }
        }
        ImGui::EndTable();
    }
}
