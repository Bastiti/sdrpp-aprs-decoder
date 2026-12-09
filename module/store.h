#pragma once
// What the UI shows: the packet log and one entry per station, object or item heard. Written from the DSP
// thread, read by the UI thread; everything goes through `mtx`.
#include "../core/aprs.h"
#include <ctime>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <vector>

struct LogEntry {
    uint64_t serial;
    time_t t;
    aprs::Packet p;
    std::string tnc2;
    bool direct;   // heard straight from the sender, not through a digipeater
};

struct Station {
    std::string name, sender;
    bool isObject = false;
    char symTable = '/', symCode = ' ';
    bool hasPos = false;
    double lat = 0, lon = 0;
    int course = -1;
    double speedKmh = NAN, altitudeM = NAN;
    time_t first = 0, last = 0;
    int packets = 0;
    bool direct = false;   // last packet heard direct
    bool killed = false;
    std::string comment, status, device, path;
    aprs::Weather wx;
    struct Fix {
        double lat, lon;
        time_t t;
    };
    std::vector<Fix> track;   // earlier positions, oldest first
};

class Store {
public:
    static constexpr size_t MAX_LOG = 5000;
    static constexpr size_t MAX_TRACK = 300;

    void add(const aprs::Packet& p, time_t now) {
        std::lock_guard<std::mutex> lk(mtx);
        LogEntry e;
        e.serial = ++serial;
        e.t = now;
        e.p = p;
        e.tnc2 = p.frame.tnc2();
        e.direct = true;
        for (auto& d : p.frame.digis) {
            if (d.hbit) { e.direct = false; }
        }
        if (!p.thirdPartyPath.empty()) { e.direct = false; }
        log.push_back(e);
        if (log.size() > MAX_LOG) { log.pop_front(); }
        packets++;
        if (p.type == aprs::PacketType::Message) {
            messages++;
            return;   // messages are about the addressee, not a place
        }

        Station& s = stations[p.source];
        bool fresh = s.packets == 0;
        s.name = p.source;
        s.sender = p.sender;
        s.isObject = p.type == aprs::PacketType::Object || p.type == aprs::PacketType::Item;
        if (fresh) { s.first = now; }
        s.last = now;
        s.packets++;
        s.direct = e.direct;
        s.path = p.frame.path();
        s.killed = p.killed;
        if (!p.device.empty()) { s.device = p.device; }
        if (p.type == aprs::PacketType::Status) { s.status = p.comment; }
        else if (!p.comment.empty()) { s.comment = p.comment; }
        if (p.wx.valid) { s.wx = p.wx; }
        if (p.hasPos) {
            if (s.hasPos && aprs::distanceKm(s.lat, s.lon, p.lat, p.lon) > 0.03) {
                s.track.push_back({ s.lat, s.lon, s.last });
                if (s.track.size() > MAX_TRACK) { s.track.erase(s.track.begin()); }
            }
            s.hasPos = true;
            s.lat = p.lat;
            s.lon = p.lon;
            s.symTable = p.symTable;
            s.symCode = p.symCode;
            s.course = p.course;
            s.speedKmh = p.speedKmh;
            if (!std::isnan(p.altitudeM)) { s.altitudeM = p.altitudeM; }
        }
    }

    void clear() {
        std::lock_guard<std::mutex> lk(mtx);
        log.clear();
        stations.clear();
        packets = messages = 0;
    }

    std::mutex mtx;
    std::deque<LogEntry> log;
    std::map<std::string, Station> stations;
    uint64_t serial = 0;
    uint64_t packets = 0, messages = 0;
};
