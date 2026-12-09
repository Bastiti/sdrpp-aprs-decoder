#include "map.h"
#include "http.h"
#include <utils/opengl_include_code.h>
#ifndef GL_CLAMP_TO_EDGE   // Windows gl.h stops at OpenGL 1.1
#define GL_CLAMP_TO_EDGE 0x812F
#endif
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cctype>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>

// SDR++ ships stb_image for its icons; compile a private copy (PNG/JPEG only) into this module
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#include <imgui/stb_image.h>

namespace fs = std::filesystem;
static constexpr double PI = 3.14159265358979323846;
static constexpr int MAX_TEXTURES = 384;
static constexpr int WORKERS = 2;   // the OSM tile usage policy allows two connections

static double mercX(double lon) { return (lon + 180.0) / 360.0; }
static double mercY(double lat) {
    lat = std::clamp(lat, -85.0511, 85.0511) * PI / 180;
    return (1 - std::log(std::tan(lat) + 1 / std::cos(lat)) / PI) / 2;
}
static double mercLat(double y) { return std::atan(std::sinh(PI * (1 - 2 * y))) * 180 / PI; }
static double nowSec() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

struct TileMap::Shared {
    struct Key {
        int z, x, y;
        bool operator<(const Key& o) const { return z != o.z ? z < o.z : x != o.x ? x < o.x : y < o.y; }
    };
    struct Tile {
        unsigned int tex = 0;
        int state = 0;   // 0 idle, 1 queued, 2 decoded (waiting for upload), 3 on the GPU, 4 failed
        int w = 0, h = 0;
        std::vector<uint8_t> rgba;
        uint64_t lastUsed = 0;
        double retryAt = 0;
    };

    std::mutex mtx;
    std::condition_variable cv;
    std::map<Key, Tile> tiles;
    std::deque<Key> queue;
    std::string url, cacheDir, userAgent, error;
    bool online = true;
    bool running = true;
    uint64_t frame = 0;
};

TileMap::TileMap(const std::string& cacheDir, const std::string& userAgent) : sh(std::make_shared<Shared>()) {
    sh->cacheDir = cacheDir;
    sh->userAgent = userAgent;
    for (int i = 0; i < WORKERS; i++) { workers.emplace_back(worker, sh); }
}

TileMap::~TileMap() {
    {
        std::lock_guard<std::mutex> lk(sh->mtx);
        sh->running = false;
        for (auto& [k, t] : sh->tiles) {
            if (t.tex) { glDeleteTextures(1, &t.tex); }
            t.tex = 0;
        }
    }
    sh->cv.notify_all();
    // A thread may be inside a download (up to its timeout); it only touches the shared state, so let it finish alone
    for (auto& w : workers) { w.detach(); }
}

void TileMap::setSource(const std::string& urlTemplate, bool online) {
    std::lock_guard<std::mutex> lk(sh->mtx);
    if (urlTemplate != sh->url) {
        // different tiles: forget everything (the disk cache is per URL host, see worker)
        for (auto& [k, t] : sh->tiles) {
            if (t.tex) { glDeleteTextures(1, &t.tex); }
        }
        sh->tiles.clear();
        sh->queue.clear();
        sh->error.clear();
    }
    if (online && !sh->online) {
        for (auto& [k, t] : sh->tiles) {
            if (t.state == 4) { t.state = 0; }
        }
        sh->error.clear();
    }
    sh->url = urlTemplate;
    sh->online = online;
}

void TileMap::centerOn(double lat, double lon, int z) {
    cx = mercX(lon);
    cy = mercY(lat);
    if (z > 0) { zoom = z; }
    hasCenter = true;
}

void TileMap::setHome(bool valid, double lat, double lon) {
    homeValid = valid;
    homeLat = lat;
    homeLon = lon;
}

// Disk cache directory per tile server, so switching servers never mixes tiles
static std::string cacheName(const std::string& url) {
    std::string h = url;
    size_t p = h.find("://");
    if (p != std::string::npos) { h = h.substr(p + 3); }
    h = h.substr(0, h.find('/'));
    for (char& c : h) {
        if (!isalnum((unsigned char)c) && c != '.' && c != '-') { c = '_'; }
    }
    return h.empty() ? "tiles" : h;
}

void TileMap::worker(std::shared_ptr<Shared> s) {
    std::unique_lock<std::mutex> lk(s->mtx);
    for (;;) {
        s->cv.wait(lk, [&] { return !s->running || !s->queue.empty(); });
        if (!s->running) { return; }
        Shared::Key k = s->queue.front();
        s->queue.pop_front();
        auto it = s->tiles.find(k);
        if (it == s->tiles.end()) { continue; }
        if (s->frame - it->second.lastUsed > 30) {   // scrolled out of view meanwhile
            it->second.state = 0;
            continue;
        }
        std::string url = s->url, ua = s->userAgent;
        bool online = s->online;
        fs::path file = fs::u8path(s->cacheDir) / cacheName(url) / std::to_string(k.z) / std::to_string(k.x) / (std::to_string(k.y) + ".png");
        lk.unlock();

        std::vector<uint8_t> data;
        std::string err;
        bool fresh = false;
        std::error_code ec;
        if (fs::exists(file, ec)) {
            auto age = fs::file_time_type::clock::now() - fs::last_write_time(file, ec);
            fresh = !ec && age < std::chrono::hours(24 * 30);
            std::ifstream in(file, std::ios::binary);
            data.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        }
        if ((!fresh || data.empty()) && online && !url.empty()) {
            std::string u = url;
            auto put = [&](const char* tag, const std::string& v) {
                size_t p = u.find(tag);
                if (p != std::string::npos) { u.replace(p, strlen(tag), v); }
            };
            put("{z}", std::to_string(k.z));
            put("{x}", std::to_string(k.x));
            put("{y}", std::to_string(k.y));
            put("{s}", std::string(1, "abc"[(k.x + k.y) % 3]));
            std::vector<uint8_t> got;
            if (http::get(u, ua, got, err)) {
                data.swap(got);
                fs::create_directories(file.parent_path(), ec);
                std::ofstream out(file, std::ios::binary);
                out.write((const char*)data.data(), (std::streamsize)data.size());
                err.clear();
            }
        }
        int w = 0, h = 0, n = 0;
        uint8_t* px = data.empty() ? nullptr : stbi_load_from_memory(data.data(), (int)data.size(), &w, &h, &n, 4);

        lk.lock();
        if (!s->running) {
            if (px) { stbi_image_free(px); }
            return;
        }
        it = s->tiles.find(k);
        if (it == s->tiles.end()) {
            if (px) { stbi_image_free(px); }
            continue;
        }
        if (px) {
            it->second.rgba.assign(px, px + (size_t)w * h * 4);
            it->second.w = w;
            it->second.h = h;
            it->second.state = 2;
            stbi_image_free(px);
        }
        else {
            it->second.state = 4;
            it->second.retryAt = nowSec() + 60;
            if (!err.empty()) { s->error = err; }
            else if (data.empty() && !online) { s->error = "offline: tile not in cache"; }
        }
    }
}

// Texture of a tile if it is on the GPU (uploading decoded pixels on the way); queues missing tiles if asked
unsigned int TileMap::texture(int z, int x, int y, bool request) {
    Shared::Key k{ z, x, y };
    auto it = sh->tiles.find(k);
    if (it == sh->tiles.end()) {
        if (!request) { return 0; }
        it = sh->tiles.emplace(k, Shared::Tile()).first;
    }
    Shared::Tile& t = it->second;
    t.lastUsed = sh->frame;
    if (t.state == 2) {
        glGenTextures(1, &t.tex);
        glBindTexture(GL_TEXTURE_2D, t.tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, t.w, t.h, 0, GL_RGBA, GL_UNSIGNED_BYTE, t.rgba.data());
        std::vector<uint8_t>().swap(t.rgba);
        t.state = 3;
    }
    if (request && (t.state == 0 || (t.state == 4 && nowSec() > t.retryAt))) {
        t.state = 1;
        sh->queue.push_front(k);   // newest first: what is on screen now matters most
        if (sh->queue.size() > 96) {
            auto old = sh->tiles.find(sh->queue.back());
            if (old != sh->tiles.end() && old->second.state == 1) { old->second.state = 0; }
            sh->queue.pop_back();
        }
        sh->cv.notify_one();
    }
    return t.state == 3 ? t.tex : 0;
}

std::string TileMap::draw(const char* id, ImVec2 size, const std::vector<MapMarker>& markers) {
    ImGuiIO& io = ImGui::GetIO();
    ImVec2 avail = ImGui::GetContentRegionAvail();
    if (size.x <= 0) { size.x = avail.x; }
    if (size.y <= 0) { size.y = avail.y; }
    size.x = std::max(size.x, 64.0f);
    size.y = std::max(size.y, 64.0f);
    ImVec2 p0 = ImGui::GetCursorScreenPos(), p1(p0.x + size.x, p0.y + size.y);
    ImGui::InvisibleButton(id, size, ImGuiButtonFlags_MouseButtonLeft);
    bool hover = ImGui::IsItemHovered(), active = ImGui::IsItemActive();
    std::string clicked;

    // pan and zoom
    double world = 256.0 * std::pow(2.0, zoom);
    if (active && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 2.0f)) {
        cx -= io.MouseDelta.x / world;
        cy -= io.MouseDelta.y / world;
    }
    ImVec2 c((p0.x + p1.x) / 2, (p0.y + p1.y) / 2);
    int dz = 0;
    if (hover && io.MouseWheel != 0) { dz = io.MouseWheel > 0 ? 1 : -1; }
    if (hover && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) { dz = 1; }
    // +/- buttons, top right
    ImVec2 bz(22, 22);
    ImVec2 bPlus(p1.x - bz.x - 6, p0.y + 6), bMinus(p1.x - bz.x - 6, p0.y + 6 + bz.y + 2);
    auto inBox = [&](ImVec2 a) { return io.MousePos.x >= a.x && io.MousePos.x < a.x + bz.x && io.MousePos.y >= a.y && io.MousePos.y < a.y + bz.y; };
    bool onButtons = inBox(bPlus) || inBox(bMinus);
    if (hover && ImGui::IsMouseReleased(ImGuiMouseButton_Left) && !ImGui::IsMouseDragging(ImGuiMouseButton_Left, 2.0f)) {
        if (inBox(bPlus)) { dz = 1; }
        if (inBox(bMinus)) { dz = -1; }
    }
    int nz = std::clamp(zoom + dz, 2, 19);
    if (nz != zoom) {
        // keep the point under the mouse (or the centre, for the buttons) in place
        ImVec2 anchor = onButtons || dz == 0 ? c : io.MousePos;
        double ax = cx + (anchor.x - c.x) / world, ay = cy + (anchor.y - c.y) / world;
        zoom = nz;
        world = 256.0 * std::pow(2.0, zoom);
        cx = ax - (anchor.x - c.x) / world;
        cy = ay - (anchor.y - c.y) / world;
    }
    cx -= std::floor(cx);
    cy = std::clamp(cy, 0.0, 1.0);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->PushClipRect(p0, p1, true);
    dl->AddRectFilled(p0, p1, IM_COL32(222, 226, 230, 255));

    std::string err;
    {
        std::lock_guard<std::mutex> lk(sh->mtx);
        sh->frame++;
        int n = 1 << zoom;
        int tx0 = (int)std::floor((cx * world - size.x / 2) / 256), tx1 = (int)std::floor((cx * world + size.x / 2) / 256);
        int ty0 = std::max(0, (int)std::floor((cy * world - size.y / 2) / 256)), ty1 = std::min(n - 1, (int)std::floor((cy * world + size.y / 2) / 256));
        for (int ty = ty0; ty <= ty1; ty++) {
            for (int tx = tx0; tx <= tx1; tx++) {
                int wx = ((tx % n) + n) % n;
                ImVec2 a((float)(c.x + tx * 256 - cx * world), (float)(c.y + ty * 256 - cy * world));
                ImVec2 b(a.x + 256, a.y + 256);
                unsigned int tex = texture(zoom, wx, ty, true);
                if (tex) {
                    dl->AddImage((ImTextureID)(intptr_t)tex, a, b);
                    continue;
                }
                // not here yet: stretch the nearest loaded ancestor
                for (int up = 1; up <= 6 && zoom - up >= 0; up++) {
                    unsigned int pt = texture(zoom - up, wx >> up, ty >> up, false);
                    if (!pt) { continue; }
                    float f = 1.0f / (1 << up);
                    ImVec2 uv0((wx & ((1 << up) - 1)) * f, (ty & ((1 << up) - 1)) * f);
                    dl->AddImage((ImTextureID)(intptr_t)pt, a, b, uv0, ImVec2(uv0.x + f, uv0.y + f));
                    break;
                }
            }
        }
        // drop the least recently used textures
        int onGpu = 0;
        for (auto& [k, t] : sh->tiles) { onGpu += t.state == 3; }
        if (onGpu > MAX_TEXTURES) {
            std::vector<std::pair<uint64_t, Shared::Key>> lru;
            for (auto& [k, t] : sh->tiles) {
                if (t.state == 3 && t.lastUsed + 2 < sh->frame) { lru.push_back({ t.lastUsed, k }); }
            }
            std::sort(lru.begin(), lru.end(), [](auto& a, auto& b) { return a.first < b.first; });
            for (size_t i = 0; i < lru.size() && onGpu > MAX_TEXTURES * 3 / 4; i++, onGpu--) {
                auto& t = sh->tiles[lru[i].second];
                glDeleteTextures(1, &t.tex);
                t.tex = 0;
                t.state = 0;
            }
        }
        err = sh->error;
    }

    auto toScreen = [&](double lat, double lon) {
        double dx = mercX(lon) - cx;
        dx -= std::round(dx);   // nearest copy of the world
        return ImVec2((float)(c.x + dx * world), (float)(c.y + (mercY(lat) - cy) * world));
    };

    // tracks, then markers, then labels (labels on top of everything)
    for (const MapMarker& m : markers) {
        if (m.track.size() < 1) { continue; }
        std::vector<ImVec2> pts;
        for (auto& p : m.track) { pts.push_back(toScreen(p.first, p.second)); }
        pts.push_back(toScreen(m.lat, m.lon));
        ImU32 col = (m.color & 0x00FFFFFF) | ((ImU32)(m.selected ? 230 : 140) << 24);
        dl->AddPolyline(pts.data(), (int)pts.size(), col, 0, m.selected ? 2.5f : 1.5f);
        for (size_t i = 0; i + 1 < pts.size(); i++) { dl->AddCircleFilled(pts[i], 2.0f, col); }
    }
    hovered.clear();
    float best = 9.0f;
    for (const MapMarker& m : markers) {
        ImVec2 s = toScreen(m.lat, m.lon);
        if (s.x < p0.x - 20 || s.x > p1.x + 20 || s.y < p0.y - 20 || s.y > p1.y + 20) { continue; }
        float d = std::hypot(io.MousePos.x - s.x, io.MousePos.y - s.y);
        if (hover && d < best) {
            best = d;
            hovered = m.id;
        }
    }
    // Markers first, then labels: current stations before faded ones, and a label that would overlap one
    // already placed is left out (the selected and hovered stations always get theirs, drawn last)
    std::vector<const MapMarker*> order;
    for (const MapMarker& m : markers) {
        ImVec2 s = toScreen(m.lat, m.lon);
        if (s.x < p0.x - 100 || s.x > p1.x + 20 || s.y < p0.y - 20 || s.y > p1.y + 20) { continue; }
        order.push_back(&m);
        ImU32 col = m.stale ? ((m.color & 0x00FFFFFF) | 0x90000000) : m.color;
        if (m.selected) {
            dl->AddCircle(s, 10.0f, IM_COL32(255, 255, 255, 255), 0, 3.0f);
            dl->AddCircle(s, 10.0f, IM_COL32(0, 0, 0, 255), 0, 1.0f);
        }
        dl->AddCircleFilled(s, 5.5f, col);
        dl->AddCircle(s, 5.5f, IM_COL32(20, 20, 20, m.stale ? 140 : 255), 0, 1.5f);
    }
    std::stable_sort(order.begin(), order.end(), [&](const MapMarker* a, const MapMarker* b) {
        auto rank = [&](const MapMarker* m) { return m->selected || m->id == hovered ? 2 : m->stale ? 0 : 1; };
        return rank(a) < rank(b);
    });
    std::vector<ImVec4> placed;
    auto rect = [&](const MapMarker& m) {
        ImVec2 s = toScreen(m.lat, m.lon);
        ImVec2 ts = ImGui::CalcTextSize(m.label.c_str());
        return ImVec4(s.x + 9, s.y - ts.y / 2 - 1, s.x + 15 + ts.x, s.y + ts.y / 2 + 1);
    };
    auto label = [&](const MapMarker& m, bool force) {
        ImVec4 r = rect(m);
        if (!force) {
            for (auto& q : placed) {
                if (r.x < q.z && q.x < r.z && r.y < q.w && q.y < r.w) { return; }
            }
        }
        if (!force) { placed.push_back(r); }
        dl->AddRectFilled(ImVec2(r.x, r.y), ImVec2(r.z, r.w), IM_COL32(255, 255, 255, m.stale ? 150 : 215), 2.0f);
        dl->AddText(ImVec2(r.x + 3, r.y + 1), IM_COL32(20, 20, 20, m.stale ? 170 : 255), m.label.c_str());
    };
    for (auto it = order.rbegin(); it != order.rend(); ++it) {   // claim space in priority order...
        if ((*it)->selected || (*it)->id == hovered) { placed.push_back(rect(**it)); }
        else { label(**it, false); }
    }
    for (const MapMarker* m : order) {   // ...then the selected/hovered labels on top
        if (m->selected || m->id == hovered) { label(*m, true); }
    }
    if (homeValid) {
        ImVec2 h = toScreen(homeLat, homeLon);
        ImU32 hc = IM_COL32(200, 30, 30, 255);
        dl->AddLine(ImVec2(h.x - 8, h.y), ImVec2(h.x + 8, h.y), hc, 2.0f);
        dl->AddLine(ImVec2(h.x, h.y - 8), ImVec2(h.x, h.y + 8), hc, 2.0f);
    }
    if (hover && ImGui::IsMouseReleased(ImGuiMouseButton_Left) && !onButtons && io.MouseDragMaxDistanceSqr[0] < 16) { clicked = hovered; }

    // zoom buttons
    for (int i = 0; i < 2; i++) {
        ImVec2 a = i ? bMinus : bPlus;
        dl->AddRectFilled(a, ImVec2(a.x + bz.x, a.y + bz.y), IM_COL32(255, 255, 255, inBox(a) ? 255 : 220), 3.0f);
        dl->AddRect(a, ImVec2(a.x + bz.x, a.y + bz.y), IM_COL32(120, 120, 120, 255), 3.0f);
        ImVec2 m(a.x + bz.x / 2, a.y + bz.y / 2);
        dl->AddLine(ImVec2(m.x - 5, m.y), ImVec2(m.x + 6, m.y), IM_COL32(40, 40, 40, 255), 2.0f);
        if (!i) { dl->AddLine(ImVec2(m.x, m.y - 5), ImVec2(m.x, m.y + 6), IM_COL32(40, 40, 40, 255), 2.0f); }
    }

    // scale bar, bottom left
    double mpp = 40075016.686 * std::cos(mercLat(cy) * PI / 180) / world;
    double target = mpp * 110, nice = 1;
    while (nice * 10 <= target) { nice *= 10; }
    if (nice * 5 <= target) { nice *= 5; }
    else if (nice * 2 <= target) { nice *= 2; }
    float px = (float)(nice / mpp);
    char sb[32];
    if (nice >= 1000) { snprintf(sb, sizeof sb, "%g km", nice / 1000); }
    else { snprintf(sb, sizeof sb, "%g m", nice); }
    ImVec2 s0(p0.x + 10, p1.y - 12);
    dl->AddRectFilled(ImVec2(s0.x - 4, s0.y - 18), ImVec2(s0.x + px + 4, s0.y + 5), IM_COL32(255, 255, 255, 190), 2.0f);
    dl->AddLine(s0, ImVec2(s0.x + px, s0.y), IM_COL32(30, 30, 30, 255), 2.0f);
    dl->AddLine(ImVec2(s0.x, s0.y - 5), s0, IM_COL32(30, 30, 30, 255), 2.0f);
    dl->AddLine(ImVec2(s0.x + px, s0.y - 5), ImVec2(s0.x + px, s0.y), IM_COL32(30, 30, 30, 255), 2.0f);
    dl->AddText(ImVec2(s0.x, s0.y - 18), IM_COL32(30, 30, 30, 255), sb);

    // attribution, bottom right (required by the OSM tile usage policy)
    std::string attrib;
    {
        std::lock_guard<std::mutex> lk(sh->mtx);
        attrib = sh->url.find("openstreetmap") != std::string::npos ? "\xC2\xA9 OpenStreetMap contributors" : "Tiles: " + cacheName(sh->url);
    }
    ImVec2 at = ImGui::CalcTextSize(attrib.c_str());
    ImVec2 aa(p1.x - at.x - 8, p1.y - at.y - 4);
    dl->AddRectFilled(ImVec2(aa.x - 4, aa.y - 2), p1, IM_COL32(255, 255, 255, 200));
    dl->AddText(aa, IM_COL32(40, 40, 40, 255), attrib.c_str());
    if (!err.empty()) {
        std::string e = "Map tiles: " + err;
        ImVec2 es = ImGui::CalcTextSize(e.c_str());
        dl->AddRectFilled(ImVec2(p0.x + 6, p0.y + 6), ImVec2(p0.x + es.x + 14, p0.y + es.y + 10), IM_COL32(255, 255, 255, 220), 2.0f);
        dl->AddText(ImVec2(p0.x + 10, p0.y + 8), IM_COL32(170, 30, 30, 255), e.c_str());
    }
    dl->PopClipRect();
    return clicked;
}
