// JSON API slot logic - see slotapi.h and REMOTE_API.md.
#include "slotapi.h"

#include "txplan.h"

#include <QJsonValue>
#include <QRegularExpression>
#include <QTimeZone>
#include <cmath>

namespace SlotApi {

namespace {

// Station-base wall-clock date/time, kept in a UTC QDateTime so adding minutes never meets a DST jump
QDateTime naive(const QDate &d, const QTime &t)
{
    return QDateTime(d, t, QTimeZone::utc());
}

bool sameMHz(double a, double b)
{
    return std::abs(a - b) < 0.5e-4;   // frequencies are kept to 4 decimal places
}

std::optional<double> mhzFrom(const QJsonValue &v)
{
    bool ok = v.isDouble();
    double f = v.toDouble();
    if (v.isString())
        f = v.toString().trimmed().toDouble(&ok);
    if (!ok || f <= 0.0)
        return std::nullopt;
    return std::round(f * 10000.0) / 10000.0;
}

std::optional<int> intFrom(const QJsonValue &v)
{
    if (v.isDouble()) {
        const double d = v.toDouble();
        if (d != std::floor(d))
            return std::nullopt;
        return int(d);
    }
    if (v.isString()) {
        bool ok = false;
        const int i = v.toString().trimmed().toInt(&ok);
        if (ok)
            return i;
    }
    return std::nullopt;
}

} // namespace

QString timeText(const QDate &d, const QTime &t)
{
    return d.toString("yyyy-MM-dd") + "T" + t.toString("HH:mm");
}

QString timeBase(bool localTime)
{
    return localTime ? "local" : "UTC";
}

QDateTime parseSlotTime(const QString &text, bool localTime, QString *error, bool evenMinute)
{
    QString in = text.trimmed();
    if (in.length() == 10)
        in += "T00:00";   // a date alone
    static const QRegularExpression re(
        QStringLiteral("^(\\d{4}-\\d{2}-\\d{2})[T ](\\d{2}):(\\d{2})(?::(\\d{2}))?(Z|[+-]\\d{2}:?\\d{2})?$"),
        QRegularExpression::CaseInsensitiveOption);
    const auto m = re.match(in);
    if (!m.hasMatch()) {
        *error = "Time \"" + in + "\" not understood - use e.g. 2026-12-21T11:38 (or 11:38Z for UTC)";
        return {};
    }
    const QDate d = QDate::fromString(m.captured(1), "yyyy-MM-dd");
    const QTime t(m.captured(2).toInt(), m.captured(3).toInt(), m.captured(4).isEmpty() ? 0 : m.captured(4).toInt());
    if (!d.isValid() || !t.isValid()) {
        *error = "Time \"" + in + "\" is not a real date and time";
        return {};
    }
    QDateTime at = naive(d, t);
    const QString zone = m.captured(5).toUpper();
    if (!zone.isEmpty()) {   // given in UTC or with an offset: change to the station's time base
        int offsetSecs = 0;
        if (zone != "Z") {
            const QString z = QString(zone).remove(':');
            offsetSecs = (z.mid(1, 2).toInt() * 60 + z.mid(3, 2).toInt()) * 60 * (z.startsWith('-') ? -1 : 1);
        }
        const QDateTime utc = QDateTime(d, t, QTimeZone(offsetSecs)).toUTC();
        const QDateTime base = localTime ? utc.toLocalTime() : utc;
        at = naive(base.date(), base.time());
    }
    if (evenMinute && (at.time().second() != 0 || at.time().minute() % 2 != 0)) {
        *error = "Slots start on an even minute (e.g. 11:38), not " + at.time().toString("HH:mm:ss");
        return {};
    }
    return at;
}

int messageTypeFor(const QString &call, const QString &locator, bool longLocator, bool oneMsg, QString *why)
{
    auto fail = [why](const QString &w) {
        if (why)
            *why = w;
        return 0;
    };
    const QString loc = longLocator ? locator.trimmed() : locator.trimmed().left(4);
    if (loc.length() > 4)
        return 3;
    const QString c = call.trimmed();
    if (c.isEmpty())
        return fail("No callsign set");
    bool hasDigit = false;
    for (const QChar ch : c)
        hasDigit = hasDigit || ch.isDigit();
    if (!hasDigit)
        return fail("Call should contain at least one number");
    if (c.length() > 10)
        return fail("Callsign over 10 characters");
    if (c.length() > 6)
        return oneMsg ? 3 : 2;
    return 1;
}

const AntennaInfo *findAntenna(const QVector<AntennaInfo> &ants, const QJsonValue &v)
{
    QString in = v.isDouble() ? QString::number(v.toInt()) : v.toString().trimmed();
    if (in.isEmpty())
        return nullptr;
    const int colon = in.indexOf(':');
    const QString num = colon > 0 ? in.left(colon).trimmed() : in;
    const QString name = colon > 0 ? in.mid(colon + 1).trimmed() : in;
    bool isNum = false;
    const int no = num.toInt(&isNum);
    for (const AntennaInfo &a : ants)   // exact name first: an antenna may be called "2"
        if (a.name.trimmed().compare(name, Qt::CaseInsensitive) == 0)
            return &a;
    if (isNum)
        for (const AntennaInfo &a : ants)
            if (a.antNo == no)
                return &a;
    return nullptr;
}

QJsonObject antennaToJson(const AntennaInfo &a)
{
    // ports as shown on the Freq&Ant tab and in the slot editor (1 = first port, 0 = no switch)
    return QJsonObject{{"antNo", a.antNo},
                       {"name", a.name.trimmed()},
                       {"description", a.description.trimmed()},
                       {"switch", a.sw},
                       {"switchPort", a.sw == 0 ? 0 : a.swPort + 1},
                       {"switch2", a.sw2},
                       {"switchPort2", a.sw2 == 0 ? 0 : a.swPort2 + 1},
                       {"tuner", a.tuner}};
}

std::optional<Parsed> parseSlot(const QJsonObject &body, const Station &st, QString *error,
                                const std::optional<SlotRecord> &base)
{
    static const QStringList known = {"time",  "freq", "offset", "dBm",   "antenna",   "tx",    "active",
                                      "msgType", "every", "until", "count", "overwrite", "group"};
    for (auto it = body.begin(); it != body.end(); ++it)
        if (!known.contains(it.key())) {
            *error = "Unknown field \"" + it.key() + "\" (fields: " + known.join(", ") + ")";
            return std::nullopt;
        }

    Parsed p;
    SlotRecord &r = p.slot;

    // frequency: one from the Freq&Ant list, so the TX audio level and band settings are known
    double f = base ? base->freq : st.defaultMHz;
    if (body.contains("freq")) {
        const auto v = mhzFrom(body.value("freq"));
        if (!v) {
            *error = "freq must be a frequency in MHz, e.g. 14.0956";
            return std::nullopt;
        }
        f = *v;
    }
    bool listed = false;
    for (const QString &s : st.frequencies)
        listed = listed || sameMHz(s.toDouble(), f);
    if (!listed) {
        *error = QString("%1 MHz is not in the frequency list (GET /api/v1/frequencies)").arg(f, 0, 'f', 4);
        return std::nullopt;
    }
    r.freq = f;

    r.offset = base ? base->offset : qBound(0, st.defaultOffset, 200);
    if (body.contains("offset")) {
        const auto v = intFrom(body.value("offset"));
        if (!v || *v < 0 || *v > 200) {
            *error = "offset must be a whole number of Hz, 0 to 200";
            return std::nullopt;
        }
        r.offset = *v;
    }

    r.powerdBm = base ? base->powerdBm : st.defaultdBm;
    if (body.contains("dBm")) {
        const auto v = intFrom(body.value("dBm"));
        if (!v || dBmToWatts(*v).isEmpty()) {
            *error = "dBm must be a WSPR power step: 0 3 7 10 13 17 20 23 27 30 33 37 40 43 47 50 53 57 60";
            return std::nullopt;
        }
        r.powerdBm = *v;
    }
    if (dBmToWatts(r.powerdBm).isEmpty())
        r.powerdBm = 23;
    r.powerW = dBmToWatts(r.powerdBm).toDouble();

    // antenna: decides the switch, port and tuner, as the slot editor does
    const AntennaInfo *ant = nullptr;
    if (body.contains("antenna")) {
        ant = findAntenna(st.antennas, body.value("antenna"));
        if (!ant) {
            *error = "Unknown antenna \"" + body.value("antenna").toVariant().toString()
                     + "\" - use a name or antNo from GET /api/v1/antennas";
            return std::nullopt;
        }
    } else {
        ant = findAntenna(st.antennas, QJsonValue(base ? base->antenna : st.defaultAntenna));
    }
    if (ant) {
        r.antenna = ant->name;
        r.tuner = ant->tuner;
        r.sw = ant->sw;
        r.sw2 = ant->sw2;
        // C# stores the port shown in the editor + 1; kept so both apps read the rows the same way
        r.swPort = (ant->sw == 0 ? 0 : ant->swPort + 1) + 1;
        r.swPort2 = (ant->sw2 == 0 ? 0 : ant->swPort2 + 1) + 1;
    } else if (base) {
        r.antenna = base->antenna;
        r.tuner = base->tuner;
        r.sw = base->sw;
        r.swPort = base->swPort;
        r.sw2 = base->sw2;
        r.swPort2 = base->swPort2;
    } else {
        *error = "No antenna given and the default antenna isn't in the antenna list";
        return std::nullopt;
    }

    r.active = base ? base->active : true;
    for (const char *k : {"active", "tx"})
        if (body.contains(k)) {
            if (!body.value(k).isBool()) {
                *error = QString("%1 must be true (transmit) or false (receive)").arg(k);
                return std::nullopt;
            }
            r.active = body.value(k).toBool();
        }
    if (r.active && TxPlan::isReceiveOnly(r.freq)) {
        r.active = false;
        p.warnings << "22 m and 8 m are receive only - saved as RX";
    }

    // message type: 1, or 2 for a type 2/3 message (compound call or 6-character locator)
    int wanted = base ? (base->msgType >= 2 ? 2 : 1) : 1;
    if (body.contains("msgType")) {
        const auto v = intFrom(body.value("msgType"));
        if (!v || (*v != 1 && *v != 2 && *v != 3)) {
            *error = "msgType must be 1, or 2 for a type 2/3 message";
            return std::nullopt;
        }
        wanted = *v == 1 ? 1 : 2;
    }
    r.msgType = 1;
    if (wanted == 2 && r.active) {
        if (!st.allowType2) {
            *error = "Type 2/3 messages are not allowed - tick it in TX Configuration first";
            return std::nullopt;
        }
        QString why;
        const int t = messageTypeFor(st.callsign, st.locator, st.longLocator, st.oneMsg, &why);
        if (t == 0) {
            *error = why;
            return std::nullopt;
        }
        if (t == 1)
            p.warnings << "The callsign and locator fit a type 1 message - saved as type 1";
        r.msgType = t;
    } else if (wanted == 2) {
        p.warnings << "RX slots are saved as message type 1";
    }
    p.pair = (r.msgType == 2 || r.msgType == 3) && !st.oneMsg;

    r.repeating = false;   // the API doesn't make the editor's date-range repeats; "every" runs are single slots
    r.rptType = RptNone;
    r.rptTime = false;
    r.greyOffset = 0;
    r.slotNo = 1;
    return p;
}

QVector<QDateTime> planEvery(const QDateTime &start, int everyMinutes, const QDateTime &until, int count, bool pair,
                             QString *error)
{
    QVector<QDateTime> out;
    if (everyMinutes < 2 || everyMinutes > 1440 || everyMinutes % 2 != 0) {
        *error = "every must be an even number of minutes, 2 to 1440";
        return out;
    }
    if (pair && everyMinutes < 4) {
        *error = "A type 2/3 message takes two slots - every must be at least 4";
        return out;
    }
    if (until.isValid() == (count > 0)) {
        *error = "Give either until (a time) or count (number of slots) with every";
        return out;
    }
    if (until.isValid() && until < start) {
        *error = "until is before time";
        return out;
    }
    if (count > kMaxSlotsPerRequest) {
        *error = QString("count is more than %1").arg(kMaxSlotsPerRequest);
        return out;
    }
    for (QDateTime t = start; count > 0 ? out.size() < count : t <= until; t = t.addSecs(qint64(everyMinutes) * 60)) {
        if (out.size() >= kMaxSlotsPerRequest) {
            *error = QString("More than %1 slots - use a shorter run or a longer interval").arg(kMaxSlotsPerRequest);
            return {};
        }
        out << t;
    }
    return out;
}

QVector<SlotRecord> rowsFor(const Parsed &p, const QDateTime &at, const QString &group)
{
    QVector<SlotRecord> rows;
    SlotRecord a = p.slot;
    a.date = at.date();
    a.time = QTime(at.time().hour(), at.time().minute());
    a.endDate = a.date;
    a.endTime = a.time;
    a.slotNo = 1;
    a.parent = group;
    rows << a;
    if (p.pair) {
        const QDateTime n = at.addSecs(120);
        SlotRecord b = a;
        b.date = n.date();
        b.time = QTime(n.time().hour(), n.time().minute());
        b.endDate = b.date;
        b.endTime = b.time;
        b.slotNo = 2;
        rows << b;
    }
    return rows;
}

QJsonObject slotToJson(const SlotRecord &s)
{
    QJsonObject o{{"time", timeText(s.date, s.time)},
                  {"freq", s.freq},
                  {"offset", s.offset},
                  {"dBm", s.powerdBm},
                  {"watts", s.powerW},
                  {"antenna", s.antenna.trimmed()},
                  {"switch", s.sw},
                  {"switchPort", qMax(0, s.swPort - 1)},   // as shown in the editor
                  {"switch2", s.sw2},
                  {"switchPort2", qMax(0, s.swPort2 - 1)},
                  {"tuner", s.tuner},
                  {"tx", s.active},
                  {"msgType", s.msgType},
                  {"slotNo", s.slotNo},
                  {"group", s.parent}};
    if (s.repeating) {   // made in the slot editor with "Allow repeating slots each day"
        o.insert("repeating", true);
        o.insert("rptType", s.rptType);
        o.insert("end", s.endDate.toString("yyyy-MM-dd"));
    }
    return o;
}

QJsonArray slotsToJson(const QVector<SlotRecord> &rows)
{
    QJsonArray a;
    for (const SlotRecord &s : rows)
        a << slotToJson(s);
    return a;
}

QJsonObject hardwareToJson(const HardwareInfo &h)
{
    QJsonObject o{{"id", h.id}, {"name", h.name.trimmed()}, {"type", h.type.trimmed()}, {"protocol", h.protocol}};
    if (!h.ip.trimmed().isEmpty())
        o.insert("ip", h.ip.trimmed());
    if (!h.port.trimmed().isEmpty())
        o.insert("port", h.port.trimmed());
    if (h.channels > 1)
        o.insert("channels", h.channels);
    return o;
}

} // namespace SlotApi
