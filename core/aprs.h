#pragma once
// APRS information-field parser (APRS Protocol Reference 1.0.1 with the 1.1/1.2 additions):
// positions (plain, compressed, Mic-E, NMEA), objects, items, messages, status, weather, telemetry.
#include "ax25.h"
#include <cmath>
#include <string>

namespace aprs {

enum class PacketType { Position, MicE, Object, Item, Message, Status, Weather, Telemetry, Query, Capabilities, Nmea, Other };
const char* typeName(PacketType t);

struct Weather {
    bool valid = false;
    int windDir = -1;                    // degrees
    double windKmh = NAN, gustKmh = NAN;
    double tempC = NAN;
    double rain1hMm = NAN, rain24hMm = NAN, rainMidnightMm = NAN;
    int humidity = -1;                   // %
    double pressureHpa = NAN;
    int luminosity = -1;                 // W/m2
    std::string str() const;
};

struct Packet {
    Ax25Frame frame;
    PacketType type = PacketType::Other;
    std::string source;    // who the report is about: the sender, or the object/item name
    std::string sender;    // AX.25 source (differs from source for objects, items and third-party traffic)
    std::string thirdPartyPath;   // "SRC>DST,PATH" of a third-party packet's inner header

    bool hasPos = false;
    double lat = 0, lon = 0;       // degrees, north/east positive
    int ambiguity = 0;             // digits blanked
    char symTable = '/', symCode = ' ';
    int course = -1;               // degrees, -1 unknown
    double speedKmh = NAN;
    double altitudeM = NAN;
    std::string timestamp;         // as sent (DDHHMMz, HHMMSSh, ...)
    bool killed = false;           // object/item removed
    bool messaging = false;        // station accepts messages ('=' / '@')

    std::string addressee, text, msgId;   // messages
    bool isAck = false, isRej = false;

    std::string micEStatus;        // Mic-E position comment ("En route", ...)
    std::string device;            // radio identified from the Mic-E or destination tocall
    Weather wx;
    std::string phg;               // power/height/gain, raw "PHGphgd"
    std::string comment;           // free text after the structured fields
    std::string error;             // why a field could not be parsed (packet still shown)

    // One-line human summary (no source): "51.0123 N 4.2345 E  Car  45 km/h 270°  comment"
    std::string summary() const;
};

// Parses the APRS information field of an AX.25 UI frame. Always fills frame/source/type; returns false if
// the frame is not APRS (not a UI frame or empty information field).
bool parseAprs(const Ax25Frame& f, Packet& p);

// Symbol name for an APRS symbol table/code pair ("Car", "Digipeater", ...)
std::string symbolName(char table, char code);

// Maidenhead locator <-> degrees
bool locatorToLatLon(const std::string& loc, double& lat, double& lon);
std::string latLonToLocator(double lat, double lon, int pairs = 3);
// Great-circle distance (km) and initial bearing (degrees)
double distanceKm(double lat1, double lon1, double lat2, double lon2);
double bearingDeg(double lat1, double lon1, double lat2, double lon2);

} // namespace aprs
