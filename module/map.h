#pragma once
// Slippy map for ImGui: OpenStreetMap (or any XYZ) raster tiles, fetched in the background, cached on disk,
// decoded with SDR++'s bundled stb_image and drawn as OpenGL textures, with station markers and tracks on top.
#include <imgui.h>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

struct MapMarker {
    std::string id;          // returned when clicked or hovered
    std::string label;
    double lat, lon;
    ImU32 color;
    bool selected = false;
    bool stale = false;      // not heard for a while: drawn faded
    std::vector<std::pair<double, double>> track;   // earlier positions, oldest first
};

class TileMap {
public:
    TileMap(const std::string& cacheDir, const std::string& userAgent);
    ~TileMap();

    // XYZ URL template ({z}, {x}, {y}, optional {s}); offline = disk cache only
    void setSource(const std::string& urlTemplate, bool online);
    void centerOn(double lat, double lon, int zoom = -1);
    bool centered() const { return hasCenter; }
    void setHome(bool valid, double lat, double lon);

    // Draws the map filling `size` at the cursor. Returns the id of a clicked marker, or "".
    std::string draw(const char* id, ImVec2 size, const std::vector<MapMarker>& markers);
    // Marker under the mouse after the last draw, or ""
    std::string hovered;

    int zoom = 9;

private:
    struct Shared;
    unsigned int texture(int z, int x, int y, bool request);
    static void worker(std::shared_ptr<Shared> s);

    std::shared_ptr<Shared> sh;   // shared with the fetch threads, which may outlive this object by one download
    std::vector<std::thread> workers;
    double cx = 0.5, cy = 0.5;    // view centre in normalised Web Mercator (0..1)
    bool hasCenter = false;
    bool homeValid = false;
    double homeLat = 0, homeLon = 0;
};
