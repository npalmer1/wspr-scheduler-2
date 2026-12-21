// JSON API slot logic (slotapi.cpp): times, message types, antennas, slot checks, "every" runs, JSON out.
// With a scratch MySQL/MariaDB loaded with tests/fixture.sql it also checks SlotStore::loadRange /
// deleteRange / deleteByParent on the database "wspr_slots_apitest" (dropped and made again).
#include "slotapi.h"
#include "slotstore.h"

#include <QCoreApplication>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTimeZone>
#include <cstdio>

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { ++failures; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } } while (0)

using namespace SlotApi;

static QDateTime at(int y, int mo, int d, int h, int mi)
{
    return QDateTime(QDate(y, mo, d), QTime(h, mi), QTimeZone::utc());
}

static Station station()
{
    Station st;
    st.frequencies = {"14.0956", "7.0386", "28.1246", "13.5539"};
    AntennaInfo a1;
    a1.antNo = 1; a1.name = "Windom"; a1.sw = 1; a1.swPort = 0;
    AntennaInfo a2;
    a2.antNo = 2; a2.name = "Vertical"; a2.sw = 1; a2.swPort = 2; a2.tuner = 1;
    AntennaInfo a3;
    a3.antNo = 3; a3.name = "Cobwebb 20-6m"; a3.sw = 0; a3.sw2 = 2; a3.swPort2 = 1;
    st.antennas = {a1, a2, a3};
    st.callsign = "G4GCI";
    st.locator = "IO90GU";
    st.defaultAntenna = "Windom";
    st.defaultMHz = 14.0956;
    st.defaultOffset = 50;
    st.defaultdBm = 23;
    return st;
}

static void timeTests()
{
    QString e;
    CHECK(parseSlotTime("2026-12-21T11:38", false, &e) == at(2026, 12, 21, 11, 38));
    CHECK(parseSlotTime("2026-12-21 11:38:00", false, &e) == at(2026, 12, 21, 11, 38));
    CHECK(parseSlotTime("2026-12-21T11:38Z", false, &e) == at(2026, 12, 21, 11, 38));
    CHECK(parseSlotTime("2026-12-21T12:38+01:00", false, &e) == at(2026, 12, 21, 11, 38));
    CHECK(parseSlotTime("2026-12-21T06:38-0500", false, &e) == at(2026, 12, 21, 11, 38));
    CHECK(parseSlotTime("2026-12-21T23:58-01:00", false, &e) == at(2026, 12, 22, 0, 58));
    CHECK(!parseSlotTime("2026-12-21T11:37", false, &e).isValid() && e.contains("even minute"));
    CHECK(!parseSlotTime("2026-12-21T11:38:30", false, &e).isValid());
    CHECK(parseSlotTime("2026-12-21T11:37", false, &e, false) == at(2026, 12, 21, 11, 37));
    CHECK(parseSlotTime("2026-12-21", false, &e, false) == at(2026, 12, 21, 0, 0));
    CHECK(!parseSlotTime("21/12/2026 11:38", false, &e).isValid() && e.contains("not understood"));
    CHECK(!parseSlotTime("2026-02-30T10:00", false, &e).isValid());
    CHECK(timeText(QDate(2026, 1, 2), QTime(3, 4)) == "2026-01-02T03:04");
    // local time base: a UTC time becomes the PC's local wall clock
    const QDateTime utc(QDate(2026, 7, 1), QTime(12, 0), QTimeZone::utc());
    const QDateTime loc = utc.toLocalTime();
    CHECK(parseSlotTime("2026-07-01T12:00Z", true, &e) == QDateTime(loc.date(), loc.time(), QTimeZone::utc()));
}

static void typeAndAntennaTests()
{
    CHECK(messageTypeFor("G4GCI", "IO90GU", false, false) == 1);
    CHECK(messageTypeFor("G4GCI", "IO90GU", true, false) == 3);    // 6-character locator: type 3
    CHECK(messageTypeFor("G4GCI/P", "IO90", false, false) == 2);   // compound call: type 2 + 3
    CHECK(messageTypeFor("G4GCI/P", "IO90", false, true) == 3);    // ... as one transmission
    QString why;
    CHECK(messageTypeFor("", "IO90", false, false, &why) == 0 && why.contains("No callsign"));
    CHECK(messageTypeFor("GCI", "IO90", false, false, &why) == 0 && why.contains("number"));

    const Station st = station();
    CHECK(findAntenna(st.antennas, QJsonValue(2))->name == "Vertical");
    CHECK(findAntenna(st.antennas, QJsonValue("2"))->name == "Vertical");
    CHECK(findAntenna(st.antennas, QJsonValue("windom"))->antNo == 1);
    CHECK(findAntenna(st.antennas, QJsonValue("3: Cobwebb 20-6m"))->antNo == 3);
    CHECK(findAntenna(st.antennas, QJsonValue("Beam")) == nullptr);
    const QJsonObject j = antennaToJson(st.antennas[1]);
    CHECK(j["switch"].toInt() == 1 && j["switchPort"].toInt() == 3 && j["tuner"].toInt() == 1);
    CHECK(antennaToJson(st.antennas[2])["switchPort"].toInt() == 0);   // no switch 1
    CHECK(antennaToJson(st.antennas[2])["switchPort2"].toInt() == 2);
}

static void parseTests()
{
    Station st = station();
    QString e;

    // defaults from TX Configuration
    auto p = parseSlot(QJsonObject{}, st, &e);
    CHECK(p && p->slot.freq == 14.0956 && p->slot.offset == 50 && p->slot.powerdBm == 23 && p->slot.antenna == "Windom");
    CHECK(p && p->slot.active && p->slot.msgType == 1 && !p->pair && p->slot.powerW == 0.2);

    // a full slot, as in the editor (switch port stored as shown + 1)
    p = parseSlot(QJsonObject{{"freq", 28.1246}, {"offset", 23}, {"dBm", 37}, {"antenna", "Vertical"}, {"tx", true}}, st, &e);
    CHECK(p && p->slot.freq == 28.1246 && p->slot.offset == 23 && p->slot.powerdBm == 37 && p->slot.powerW == 5.0);
    CHECK(p && p->slot.sw == 1 && p->slot.swPort == 4 && p->slot.tuner == 1);
    CHECK(p && slotToJson(p->slot)["switchPort"].toInt() == 3);
    p = parseSlot(QJsonObject{{"freq", "7.0386"}, {"antenna", 3}}, st, &e);
    CHECK(p && p->slot.freq == 7.0386 && p->slot.sw == 0 && p->slot.swPort == 1 && p->slot.sw2 == 2 && p->slot.swPort2 == 3);

    // errors
    CHECK(!parseSlot(QJsonObject{{"freq", 10.1402}}, st, &e) && e.contains("not in the frequency list"));
    CHECK(!parseSlot(QJsonObject{{"freq", "abc"}}, st, &e) && e.contains("MHz"));
    CHECK(!parseSlot(QJsonObject{{"offset", 250}}, st, &e) && e.contains("0 to 200"));
    CHECK(!parseSlot(QJsonObject{{"offset", 2.5}}, st, &e));
    CHECK(!parseSlot(QJsonObject{{"dBm", 25}}, st, &e) && e.contains("power step"));
    CHECK(!parseSlot(QJsonObject{{"antenna", "Beam"}}, st, &e) && e.contains("Unknown antenna"));
    CHECK(!parseSlot(QJsonObject{{"tx", "yes"}}, st, &e) && e.contains("true"));
    CHECK(!parseSlot(QJsonObject{{"frequency", 14.0956}}, st, &e) && e.contains("Unknown field"));
    CHECK(!parseSlot(QJsonObject{{"msgType", 4}}, st, &e));

    // 22 m is receive only
    p = parseSlot(QJsonObject{{"freq", 13.5539}}, st, &e);
    CHECK(p && !p->slot.active && p->warnings.size() == 1);

    // type 2/3
    CHECK(!parseSlot(QJsonObject{{"msgType", 2}}, st, &e) && e.contains("not allowed"));
    st.allowType2 = true;
    p = parseSlot(QJsonObject{{"msgType", 2}}, st, &e);
    CHECK(p && p->slot.msgType == 1 && !p->pair && !p->warnings.isEmpty());   // G4GCI IO90 fits type 1
    st.callsign = "G4GCI/P";
    p = parseSlot(QJsonObject{{"msgType", 2}}, st, &e);
    CHECK(p && p->slot.msgType == 2 && p->pair);
    p = parseSlot(QJsonObject{{"msgType", 2}, {"tx", false}}, st, &e);
    CHECK(p && p->slot.msgType == 1 && !p->pair);   // RX: type 1
    st.oneMsg = true;
    p = parseSlot(QJsonObject{{"msgType", 2}}, st, &e);
    CHECK(p && p->slot.msgType == 3 && !p->pair);
    st.oneMsg = false;
    st.callsign = "G4GCI";

    // PATCH: only what is sent changes
    SlotRecord base;
    base.freq = 7.0386; base.offset = 120; base.powerdBm = 30; base.powerW = 1; base.antenna = "Vertical";
    base.sw = 1; base.swPort = 4; base.tuner = 1; base.active = false; base.msgType = 1;
    p = parseSlot(QJsonObject{{"dBm", 37}}, st, &e, base);
    CHECK(p && p->slot.freq == 7.0386 && p->slot.offset == 120 && p->slot.powerdBm == 37 && !p->slot.active);
    CHECK(p && p->slot.antenna == "Vertical" && p->slot.swPort == 4);
    base.antenna = "Old beam";   // no longer in the list: keeps its stored switch settings
    p = parseSlot(QJsonObject{{"offset", 10}}, st, &e, base);
    CHECK(p && p->slot.antenna == "Old beam" && p->slot.swPort == 4 && p->slot.offset == 10);
}

static void everyTests()
{
    QString e;
    const QDateTime s = at(2026, 12, 21, 23, 0);
    auto t = planEvery(s, 10, QDateTime(), 4, false, &e);
    CHECK(t.size() == 4 && t[1] == at(2026, 12, 21, 23, 10) && t[3] == at(2026, 12, 21, 23, 30));
    t = planEvery(s, 30, at(2026, 12, 22, 1, 0), 0, false, &e);   // until is inclusive, over midnight
    CHECK(t.size() == 5 && t.last() == at(2026, 12, 22, 1, 0));
    t = planEvery(s, 60, at(2026, 12, 22, 0, 59), 0, false, &e);
    CHECK(t.size() == 2 && t.last() == at(2026, 12, 22, 0, 0));
    CHECK(planEvery(s, 3, QDateTime(), 2, false, &e).isEmpty() && e.contains("even"));
    CHECK(planEvery(s, 2, QDateTime(), 2, true, &e).isEmpty() && e.contains("at least 4"));
    CHECK(planEvery(s, 4, QDateTime(), 2, true, &e).size() == 2);
    CHECK(planEvery(s, 10, QDateTime(), 0, false, &e).isEmpty() && e.contains("either"));
    CHECK(planEvery(s, 10, at(2026, 12, 22, 0, 0), 3, false, &e).isEmpty());
    CHECK(planEvery(s, 10, at(2026, 12, 20, 0, 0), 0, false, &e).isEmpty() && e.contains("before"));
    CHECK(planEvery(s, 2, at(2026, 12, 25, 0, 0), 0, false, &e).isEmpty() && e.contains("More than"));
    CHECK(planEvery(s, 2, QDateTime(), kMaxSlotsPerRequest, false, &e).size() == kMaxSlotsPerRequest);

    // rows: a pair's second half 2 minutes later, into the next day
    Station st = station();
    st.allowType2 = true;
    st.callsign = "G4GCI/P";
    const auto p = parseSlot(QJsonObject{{"msgType", 2}}, st, &e);
    const auto rows = rowsFor(*p, at(2026, 12, 31, 23, 58), "run 1");
    CHECK(rows.size() == 2 && rows[1].date == QDate(2027, 1, 1) && rows[1].time == QTime(0, 0));
    CHECK(rows[0].slotNo == 1 && rows[1].slotNo == 2 && rows[1].parent == "run 1" && rows[0].endDate == rows[0].date);
    const QJsonObject j = slotToJson(rows[1]);
    CHECK(j["time"].toString() == "2027-01-01T00:00" && j["slotNo"].toInt() == 2 && j["msgType"].toInt() == 2);
    CHECK(j["group"].toString() == "run 1" && !j.contains("repeating"));
}

static void storeTests()
{
    SlotStore store;
    const QString db = "wspr_slots_apitest";
    {
        QSqlDatabase d = QSqlDatabase::addDatabase("QMYSQL", "drop");
        d.setHostName("127.0.0.1"); d.setUserName("admin"); d.setPassword("wspr");
        CHECK(d.open());
        d.exec("DROP DATABASE IF EXISTS " + db);
        d.close();
    }
    QSqlDatabase::removeDatabase("drop");
    CHECK(store.createSlotDatabase(db));
    store.setSlotDbName(db);
    store.ensureIndexes();

    QString e;
    const auto p = parseSlot(QJsonObject{{"freq", 14.0956}}, station(), &e);
    QVector<SlotRecord> rows;
    for (const QDateTime &t : planEvery(at(2026, 12, 21, 22, 0), 20, QDateTime(), 9, false, &e))   // 22:00 .. 00:40
        rows << rowsFor(*p, t, "run A");
    rows << rowsFor(*p, at(2026, 12, 22, 1, 0), "other");
    CHECK(store.upsertMany(rows));

    auto r = store.loadRange(QDate(2026, 12, 21), QTime(23, 0), QDate(2026, 12, 22), QTime(0, 20), 100);
    CHECK(r && r->size() == 4 && r->first().time == QTime(23, 0) && r->last().time == QTime(0, 0));   // 0:20 excluded
    r = store.loadRange(QDate(2026, 12, 21), QTime(0, 0), QDate(2026, 12, 23), QTime(0, 0), 3);
    CHECK(r && r->size() == 3);   // LIMIT
    CHECK(r && r->first().parent == "run A" && r->first().freq == 14.0956 && r->first().antenna == "Windom");

    int n = -1;
    CHECK(store.deleteRange(QDate(2026, 12, 21), QTime(22, 30), QDate(2026, 12, 21), QTime(23, 30), &n) && n == 3);
    CHECK(store.deleteByParent("run A", &n) && n == 6);
    r = store.loadRange(QDate(2026, 12, 21), QTime(0, 0), QDate(2026, 12, 23), QTime(0, 0), 100);
    CHECK(r && r->size() == 1 && r->first().parent == "other");
    CHECK(!store.deleteByParent("", &n));
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    timeTests();
    typeAndAntennaTests();
    parseTests();
    everyTests();
    if (SlotStore().databaseExists("wspr"))
        storeTests();
    else
        std::printf("database not reachable - store tests skipped\n");
    std::printf(failures ? "%d FAILURES\n" : "api_test: all passed\n", failures);
    return failures ? 1 : 0;
}
