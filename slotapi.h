#pragma once
// JSON API (REMOTE_API.md) - the parts that don't need the window: reading a slot from JSON, checking it the
// way the Timeslot Configuration box does, times in the station's time base, "every N minutes" runs, and
// slots back to JSON. MainWindow (mainwindow_api.cpp) does the database writes and the screen updates.
#include "slotrecord.h"
#include "slotstore.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVector>
#include <optional>

namespace SlotApi {

// What the checks need to know about the station (taken from the window when a request comes in)
struct Station
{
    QStringList frequencies;         // the Freq&Ant list, e.g. "14.0956"
    QVector<AntennaInfo> antennas;
    QString callsign, locator;
    bool longLocator = false;        // "use 6-character locator"
    bool allowType2 = false;         // TX Configuration: type 2/3 messages allowed
    bool oneMsg = false;             // "send type 2/3 as one transmission"
    bool localTime = false;          // slots are kept in local time (else UTC)
    QString defaultAntenna;
    double defaultMHz = 14.0956;
    int defaultOffset = 50;
    int defaultdBm = 23;
};

constexpr int kMaxSlotsPerRequest = 2000;   // one "every" request
constexpr int kMaxListDays = 31;            // GET /slots range

// Slot times: "2026-12-21T11:38" (station time base), or with Z / +01:00 (converted to the station's base).
// Must be on an even minute. Returns an invalid QDateTime and sets *error if not.
// evenMinute false: any minute (range ends for GET/DELETE). A date alone means 00:00.
QDateTime parseSlotTime(const QString &text, bool localTime, QString *error, bool evenMinute = true);
QString timeText(const QDate &d, const QTime &t);          // "2026-12-21T11:38"
QString timeBase(bool localTime);                          // "UTC" or "local"

// C#: checkCall without the message boxes. 1, 2 (type 2 + 3 as two slots) or 3 (one), 0 = not a valid call.
int messageTypeFor(const QString &call, const QString &locator, bool longLocator, bool oneMsg, QString *why = nullptr);

const AntennaInfo *findAntenna(const QVector<AntennaInfo> &ants, const QJsonValue &v);   // number, "2", "Windom" or "2: Windom"
QJsonObject antennaToJson(const AntennaInfo &a);

// The slot settings in a PUT/POST body. Missing fields take the TX Configuration defaults, or, if base is
// given (editing a slot), that slot's values. Fills switch / port / tuner from the antenna, as the editor.
struct Parsed
{
    SlotRecord slot;                 // date/time not set
    bool pair = false;               // type 2/3 as two transmissions: also the slot 2 minutes later
    QStringList warnings;            // e.g. "22 m and 8 m are receive only - saved as RX"
};
std::optional<Parsed> parseSlot(const QJsonObject &body, const Station &st, QString *error,
                                const std::optional<SlotRecord> &base = std::nullopt);

// "every" runs: from start, every N minutes (even, 2..1440), until an end time (inclusive) or count slots.
// A type 2/3 pair needs every >= 4. Returns the slot start times, or empty with *error.
QVector<QDateTime> planEvery(const QDateTime &start, int everyMinutes, const QDateTime &until, int count, bool pair,
                             QString *error);

// The rows to write for one slot (two for a pair), all with the given group (stored as the slot's parent)
QVector<SlotRecord> rowsFor(const Parsed &p, const QDateTime &at, const QString &group);

QJsonObject slotToJson(const SlotRecord &s);
QJsonArray slotsToJson(const QVector<SlotRecord> &rows);
QJsonObject hardwareToJson(const HardwareInfo &h);

} // namespace SlotApi
