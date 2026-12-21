// JSON API for other programs (REMOTE_API.md): status, TX / schedule on-off, slots, frequency, antenna,
// filter and rig. RemoteServer checks the API key and hands each request to apiRequest() here.
//
// Anything that changes the station needs "Allow remote TX/RX control" on the Remote tab, as "Go next slot"
// on the remote page does. Reading (status, lists, slots) only needs the key.
#include "mainwindow.h"
#include "ui_mainwindow.h"

#include "msg.h"
#include "rxspot.h"
#include "version.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QSet>
#include <QStatusBar>
#include <QTimeZone>
#include <cmath>

namespace {

ApiReply err(int code, const QString &message)
{
    return {code, QJsonObject{{"error", message}}, QString()};
}

ApiReply notAllowed()
{
    return err(403, "Remote TX/RX control is not allowed - tick \"Allow remote TX/RX control\" on the Remote tab");
}

QString groupKey(const QDate &d, const QTime &t)   // parent format used by the slot editor and the C# app
{
    return d.toString("yyyy-MM-dd") + ' ' + t.toString("HH:mm");
}

QDateTime naive(const QDateTime &dt)   // station-base wall clock in a UTC QDateTime (see slotapi.cpp)
{
    return QDateTime(dt.date(), dt.time(), QTimeZone::utc());
}

QJsonArray toJson(const QStringList &l)
{
    QJsonArray a;
    for (const QString &s : l)
        a << s;
    return a;
}

std::optional<bool> boolField(const QJsonValue &body, const char *name)
{
    const QJsonValue v = body.toObject().value(name);
    if (!v.isBool())
        return std::nullopt;
    return v.toBool();
}

} // namespace

// ---------------------------------------------------------------------------
// Dispatch
// ---------------------------------------------------------------------------

ApiReply MainWindow::apiRequest(const ApiRequest &r)
{
    const QString p = r.path;
    const QString m = r.method;
    if (!r.body.isUndefined() && !r.body.isObject())
        return err(400, "The body must be a JSON object");

    if (p.isEmpty() && m == "GET") {
        QJsonObject o{{"name", "WSPR Scheduler"},
                      {"version", WSPRSKED_VERSION},
                      {"api", "v1"},
                      {"control", r.controlAllowed},
                      {"timeBase", SlotApi::timeBase(ui->LTcheckBox->isChecked())}};
        o.insert("endpoints", toJson({"GET /status", "PUT /tx", "PUT /schedule", "GET /frequencies",
                                      "GET /antennas", "GET /hardware", "PUT /filter", "PUT /rig", "GET /slots",
                                      "POST /slots", "DELETE /slots", "GET /slots/{time}", "PUT /slots/{time}",
                                      "PATCH /slots/{time}", "DELETE /slots/{time}", "POST /next-slot"}));
        return {200, o, QString()};
    }
    if (p == "/status" && m == "GET")
        return apiStatus();

    if (p == "/tx" || p == "/schedule") {
        if (m != "PUT")
            return err(405, "Use PUT with {\"enabled\": true|false}");
        const auto on = boolField(r.body, "enabled");
        if (!on)
            return err(400, "Send {\"enabled\": true} or {\"enabled\": false}");
        QString msg;
        const QString now = QDateTime::currentDateTimeUtc().toString("HH:mm:ss") + " UTC";
        if (p == "/tx") {   // as the remote page's Enable TX / Disable TX
            ui->enableTXcheckBox->setChecked(*on);
            if (!*on) {
                m_slotActive = false;
                if (m_txTest == TxTest::Scheduled)
                    m_txTest = TxTest::None;
            }
            msg = QString("TX %1 at %2").arg(*on ? "enabled" : "disabled", now);
            if (*on && isDryRun())
                msg += " (dry run is on: the rig won't be keyed)";
        } else {
            ui->noSkedcheckBox->setChecked(!*on);
            msg = QString("Schedule %1 at %2").arg(*on ? "enabled" : "disabled", now);
        }
        return {200, QJsonObject{{"enabled", *on}, {"message", msg}}, msg};
    }

    if (p == "/frequencies" && m == "GET") {
        QJsonArray a;
        for (int i = 0; i < ui->FlistBox->count(); ++i) {
            const QString f = ui->FlistBox->item(i)->text().trimmed();
            a << QJsonObject{{"freq", f.toDouble()}, {"rxOnly", TxPlan::isReceiveOnly(f.toDouble())}};
        }
        return {200, QJsonObject{{"frequencies", a}}, QString()};
    }
    if (p == "/antennas" && m == "GET") {
        QJsonArray a;
        for (const AntennaInfo &x : std::as_const(m_antennas))
            a << SlotApi::antennaToJson(x);
        return {200, QJsonObject{{"antennas", a}, {"default", ui->DefaultAntcomboBox->currentText()}}, QString()};
    }
    if (p == "/hardware" && m == "GET")
        return apiHardware();
    if (p == "/filter" || p == "/rig") {
        if (m != "PUT")
            return err(405, "Use PUT with {\"id\": n}");
        return apiSelect(r, p == "/filter");
    }
    if (p == "/next-slot") {
        if (m != "POST")
            return err(405, "Use POST");
        return apiNextSlot(r);
    }
    if (p == "/slots" || p.startsWith("/slots/"))
        return apiSlots(r);
    return err(404, "No such endpoint: " + m + " /api/v1" + p);
}

SlotApi::Station MainWindow::apiStation()
{
    takeDefaultsFromUi();   // the TX Configuration defaults as shown, as the slot editor uses them
    SlotApi::Station st;
    for (int i = 0; i < ui->FlistBox->count(); ++i)
        st.frequencies << ui->FlistBox->item(i)->text().trimmed();
    st.antennas = m_antennas;
    st.callsign = ui->CalltextBox->text().trimmed();
    st.locator = ui->LocatortextBox->text().trimmed();
    st.longLocator = ui->longcheckBox->isChecked();
    st.allowType2 = ui->Type2checkBox->isChecked();
    st.oneMsg = ui->asOnecheckBox->isChecked();
    st.localTime = ui->LTcheckBox->isChecked();
    st.defaultAntenna = m_cfg.defaultAnt;
    st.defaultMHz = m_cfg.defaultF;
    st.defaultOffset = m_cfg.defaultOffset;
    st.defaultdBm = m_cfg.defaultdBm;
    return st;
}

void MainWindow::apiSlotsChanged()
{
    m_previewCycle = QDateTime();   // the countdown looks at the schedule again
    reloadCurrentHour();
}

// ---------------------------------------------------------------------------
// Status and lists
// ---------------------------------------------------------------------------

ApiReply MainWindow::apiStatus()
{
    const QDateTime utc = QDateTime::currentDateTimeUtc();
    const bool lt = ui->LTcheckBox->isChecked();
    QJsonObject o{{"utc", utc.toString("yyyy-MM-ddTHH:mm:ssZ")},
                  {"timeBase", SlotApi::timeBase(lt)},
                  {"version", WSPRSKED_VERSION},
                  {"callsign", ui->CalltextBox->text().trimmed()},
                  {"locator", ui->LocatortextBox->text().trimmed()},
                  {"txEnabled", ui->enableTXcheckBox->isChecked()},
                  {"dryRun", isDryRun()},
                  {"scheduleEnabled", !ui->noSkedcheckBox->isChecked()},
                  {"transmitting", m_transmitting},
                  {"state", ui->TXrunbutton->text()},
                  {"countdown", ui->countdownlabel->text()},
                  {"rxDecoding", !m_stopRX}};
    const QString ant = m_txAntenna.isEmpty() ? ui->TXRXAntlabel->text() : m_txAntenna;
    if (!ant.isEmpty())
        o.insert("antenna", ant);
    if (m_transmitting && m_txSlot)
        o.insert("freq", m_txSlot->freq);

    // the coming cycle's slot: the one already looked up / queued, else the early look at the schedule
    const QDateTime cycle = TxPlan::nextCycleStart(utc);
    if (m_txSlot && utc < m_txCycleUtc) {
        QJsonObject n = SlotApi::slotToJson(*m_txSlot);
        if (m_txTest == TxTest::Remote)
            n.insert("source", "next-slot");
        o.insert("nextSlot", n);
    } else if (m_preview && m_previewCycle == cycle) {
        o.insert("nextSlot", SlotApi::slotToJson(*m_preview));
    }
    const QDateTime key = TxPlan::slotKey(cycle, lt);
    o.insert("nextCycle", SlotApi::timeText(key.date(), key.time()));
    if (!m_remoteTxStatus.isEmpty())
        o.insert("lastNextSlot", m_remoteTxStatus);

    QString rig = "manual";   // rigctld off and no Non Rigctl TX rig: the rig is tuned by hand
    if (!m_noRigctld)
        rig = "rigctld";
    else if (otherRigInUse())
        rig = otherRig(m_selectedRig)->name;
    o.insert("rig", rig);
    if (m_selectedFilter > 0 && m_selectedFilter < m_fil.size())
        o.insert("filter", m_fil[m_selectedFilter].name.trimmed());
    return {200, o, QString()};
}

ApiReply MainWindow::apiHardware()
{
    auto list = [](const QVector<HardwareInfo> &v) {
        QJsonArray a;
        for (const HardwareInfo &h : v)
            if (h.id > 0 && !(h.name.trimmed().isEmpty() && h.type.trimmed().isEmpty()))   // 0 = "No switch"; skip unused rows
                a << SlotApi::hardwareToJson(h);
        return a;
    };
    QJsonArray rigs;
    rigs << QJsonObject{{"id", 0}, {"name", "None (rigctld, or tuned by hand)"}};
    for (const OtherRig &r : std::as_const(m_otherRigs))
        rigs << QJsonObject{{"id", r.id}, {"name", r.name.trimmed()}, {"protocol", r.protocol}};
    QJsonObject o{{"switches", list(m_sw)},
                  {"tuners", list(m_tu)},
                  {"filters", list(m_fil)},
                  {"selectedFilter", m_selectedFilter},
                  {"rigctld", !m_noRigctld},
                  {"rigs", rigs},
                  {"selectedRig", m_selectedRig},
                  {"rigInUse", !m_noRigctld ? QString("rigctld")
                                            : otherRigInUse() ? otherRig(m_selectedRig)->name : QString("manual")}};
    return {200, o, QString()};
}

// PUT /filter {"id": n} - the filter board in use (0 = none); PUT /rig {"id": n} - the Non Rigctl TX rig
ApiReply MainWindow::apiSelect(const ApiRequest &r, bool filter)
{
    if (!r.controlAllowed)
        return notAllowed();
    const QJsonValue v = r.body.toObject().value("id");
    if (!v.isDouble() || v.toDouble() != std::floor(v.toDouble()))
        return err(400, "Send {\"id\": n} - ids from GET /api/v1/hardware, 0 for none");
    const int id = v.toInt();

    if (filter) {
        if (id < 0 || id >= ui->FilistBox->count() || id >= qMax(1, int(m_fil.size())))
            return err(404, QString("No filter %1 (GET /api/v1/hardware)").arg(id));
        if (id != m_selectedFilter) {   // C#: FilistBox_MouseClick without the question
            if (!m_store.saveSelectedFilter(m_cfg.configId, id))
                return err(500, "Filter choice not saved: " + m_store.lastError());
            m_selectedFilter = id;
            m_cfg.selectedFilter = id;
            ui->FilistBox->setCurrentRow(id);
            ui->selFiltertextBox->setText(ui->FilistBox->item(id)->text());
        }
        const QString name = id == 0 ? QString("none") : m_fil[id].name.trimmed();
        return {200, QJsonObject{{"selectedFilter", id}, {"name", name}}, "filter set to " + name};
    }

    if (id != 0 && !otherRig(id))
        return err(404, QString("No rig %1 (GET /api/v1/hardware)").arg(id));
    if (m_transmitting)
        return err(409, "Transmitting now - try again after this slot");
    if (id != m_selectedRig) {   // C#: riglistBox_MouseDoubleClick without the question
        if (!m_otherRigs.isEmpty() && !m_store.saveSelectedOtherRig(id))
            return err(500, "Rig choice not saved: " + m_store.lastError());
        m_selectedRig = id;
        for (OtherRig &x : m_otherRigs)
            x.selected = id;
        showSelectedRig();
    }
    QJsonObject o{{"selectedRig", id}, {"rigctld", !m_noRigctld}};
    if (id > 0 && !m_noRigctld)
        o.insert("warning", "rigctld is in use - tick \"Do not use rigctld\" on the Rigctl rigs tab to use this rig");
    const QString name = id == 0 ? QString("none") : otherRig(id)->name.trimmed();
    return {200, o, "rig set to " + name};
}

// POST /next-slot - the remote page's "Go next slot", with offset / power / message type / RX if wanted
ApiReply MainWindow::apiNextSlot(const ApiRequest &r)
{
    if (!r.controlAllowed)
        return notAllowed();
    const QJsonObject b = r.body.toObject();
    static const QStringList known = {"freq", "antenna", "offset", "dBm", "msgType", "tx"};
    for (auto it = b.begin(); it != b.end(); ++it)
        if (!known.contains(it.key()))
            return err(400, "Unknown field \"" + it.key() + "\" (fields: " + known.join(", ") + ")");
    if (!b.contains("freq") || !b.contains("antenna"))
        return err(400, "freq and antenna are needed");

    // the same checks as a slot, so the same errors
    QString e;
    const auto parsed = SlotApi::parseSlot(b, apiStation(), &e);
    if (!parsed)
        return err(400, e);
    NextSlotOptions opt;
    opt.offset = parsed->slot.offset;
    opt.dBm = parsed->slot.powerdBm;
    if (b.contains("msgType"))
        opt.msgType = b.value("msgType").toInt();
    if (b.contains("tx"))
        opt.tx = b.value("tx").toBool();

    bool armed = false;
    const QString msg = remoteTxNext(QString::number(parsed->slot.freq, 'f', 4),
                                     QString::number(SlotApi::findAntenna(m_antennas, QJsonValue(parsed->slot.antenna))->antNo),
                                     opt, &armed);
    QJsonObject o{{"message", msg}};
    if (armed) {
        SlotRecord s = parsed->slot;   // with the switch / port / tuner of the antenna
        const QDateTime key = TxPlan::slotKey(m_txCycleUtc, ui->LTcheckBox->isChecked());
        s.date = key.date();
        s.time = key.time();
        s.active = m_slotActive;
        s.offset = m_txSlot->offset;
        s.powerdBm = m_txSlot->powerdBm;
        s.powerW = m_txSlot->powerW;
        s.msgType = m_txSlot->msgType;
        s.parent.clear();
        o.insert("cycle", m_txCycleUtc.toString("yyyy-MM-ddTHH:mm:ssZ"));
        o.insert("tx", m_slotActive);
        o.insert("slot", SlotApi::slotToJson(s));
        o.insert("scheduleEnabled", false);
    }
    return {armed ? 200 : 409, o, msg};
}

// ---------------------------------------------------------------------------
// Slots
// ---------------------------------------------------------------------------

ApiReply MainWindow::apiSlots(const ApiRequest &r)
{
    const bool lt = ui->LTcheckBox->isChecked();
    const QJsonObject body = r.body.toObject();
    const QString m = r.method;
    QString e;

    // ---- the whole collection: GET / DELETE a range, POST a slot or an "every" run ----
    if (r.path == "/slots") {
        if (m == "GET" || m == "DELETE") {
            const QString group = r.query.queryItemValue("group", QUrl::FullyDecoded);
            if (m == "DELETE" && !group.isEmpty()) {
                if (!r.controlAllowed)
                    return notAllowed();
                int n = 0;
                if (!m_store.deleteByParent(group, &n))
                    return err(500, "Not deleted: " + m_store.lastError());
                apiSlotsChanged();
                return {200, QJsonObject{{"deleted", n}}, QString("deleted %1 slots (group %2)").arg(n).arg(group)};
            }
            QDateTime from, to;
            if (r.query.hasQueryItem("from")) {
                from = SlotApi::parseSlotTime(r.query.queryItemValue("from", QUrl::FullyDecoded), lt, &e, false);
                if (!from.isValid())
                    return err(400, "from: " + e);
            } else if (m == "DELETE") {
                return err(400, "Give from and to (or group) - DELETE /api/v1/slots?from=...&to=...");
            } else {   // from now
                const QDateTime base = TxPlan::slotKey(QDateTime::currentDateTimeUtc(), lt);
                from = naive(QDateTime(base.date(), QTime(base.time().hour(), base.time().minute() / 2 * 2)));
            }
            if (r.query.hasQueryItem("to")) {
                to = SlotApi::parseSlotTime(r.query.queryItemValue("to", QUrl::FullyDecoded), lt, &e, false);
                if (!to.isValid())
                    return err(400, "to: " + e);
            } else if (m == "DELETE") {
                return err(400, "Give from and to (or group)");
            } else {
                to = from.addDays(1);
            }
            if (to <= from)
                return err(400, "to must be after from");
            if (from.daysTo(to) > SlotApi::kMaxListDays)
                return err(400, QString("At most %1 days at a time").arg(SlotApi::kMaxListDays));
            if (m == "DELETE") {
                if (!r.controlAllowed)
                    return notAllowed();
                int n = 0;
                if (!m_store.deleteRange(from.date(), from.time(), to.date(), to.time(), &n))
                    return err(500, "Not deleted: " + m_store.lastError());
                apiSlotsChanged();
                return {200, QJsonObject{{"deleted", n}},
                        QString("deleted %1 slots %2 to %3").arg(n).arg(SlotApi::timeText(from.date(), from.time()),
                                                                       SlotApi::timeText(to.date(), to.time()))};
            }
            const auto rows = m_store.loadRange(from.date(), from.time(), to.date(), to.time(),
                                                SlotApi::kMaxSlotsPerRequest + 1);
            if (!rows)
                return err(503, "Database error: " + m_store.lastError());
            QVector<SlotRecord> list = *rows;
            const bool more = list.size() > SlotApi::kMaxSlotsPerRequest;
            if (more)
                list.resize(SlotApi::kMaxSlotsPerRequest);
            QVector<SlotRecord> shown;
            for (const SlotRecord &s : std::as_const(list))
                if (group.isEmpty() || s.parent == group)
                    shown << s;
            return {200,
                    QJsonObject{{"from", SlotApi::timeText(from.date(), from.time())},
                                {"to", SlotApi::timeText(to.date(), to.time())},
                                {"timeBase", SlotApi::timeBase(lt)},
                                {"slots", SlotApi::slotsToJson(shown)},
                                {"more", more}},
                    QString()};
        }
        if (m != "POST")
            return err(405, "Use GET, POST or DELETE");
        if (!r.controlAllowed)
            return notAllowed();
        if (!body.contains("time"))
            return err(400, "time is needed, e.g. \"2026-12-21T11:38\"");
        const QDateTime start = SlotApi::parseSlotTime(body.value("time").toString(), lt, &e);
        if (!start.isValid())
            return err(400, e);
        const auto p = SlotApi::parseSlot(body, apiStation(), &e);
        if (!p)
            return err(400, e);

        QVector<QDateTime> times{start};
        const int every = body.value("every").toInt(0);
        if (body.contains("every")) {
            QDateTime until;
            if (body.contains("until")) {
                until = SlotApi::parseSlotTime(body.value("until").toString(), lt, &e, false);
                if (!until.isValid())
                    return err(400, "until: " + e);
            }
            times = SlotApi::planEvery(start, every, until, body.value("count").toInt(0), p->pair, &e);
            if (times.isEmpty())
                return err(400, e);
        } else if (body.contains("until") || body.contains("count")) {
            return err(400, "until and count go with every");
        }
        QString group = body.value("group").toString().trimmed();
        if (group.isEmpty())
            group = groupKey(start.date(), start.time()) + (body.contains("every") ? QString(" every %1").arg(every) : QString());
        if (group.size() > 100)
            return err(400, "group is more than 100 characters");

        QVector<SlotRecord> rows;
        QSet<QString> wanted;
        for (const QDateTime &t : std::as_const(times))
            for (const SlotRecord &x : SlotApi::rowsFor(*p, t, group)) {
                rows << x;
                wanted << SlotApi::timeText(x.date, x.time);
            }
        // what is there already, from the first slot to the end of the last
        const QDateTime end = times.last().addSecs(p->pair ? 240 : 120);
        const auto existing = m_store.loadRange(start.date(), start.time(), end.date(), end.time(), 100000);
        if (!existing)
            return err(503, "Database error: " + m_store.lastError());
        QJsonArray conflicts;
        QVector<SlotRecord> orphans;   // second halves of type 2/3 pairs that would lose their first half
        for (const SlotRecord &x : *existing) {
            const QString k = SlotApi::timeText(x.date, x.time);
            if (wanted.contains(k)) {
                conflicts << k;
                if (x.slotNo == 1 && (x.msgType == 2 || x.msgType == 3) && !ui->asOnecheckBox->isChecked()) {
                    const QDateTime n = naive(QDateTime(x.date, x.time)).addSecs(120);
                    if (!wanted.contains(SlotApi::timeText(n.date(), n.time())))
                        if (const auto s2 = m_store.find(n.date(), n.time()); s2 && s2->slotNo == 2)
                            orphans << *s2;
                }
            }
        }
        if (!conflicts.isEmpty() && !body.value("overwrite").toBool()) {
            while (conflicts.size() > 50)
                conflicts.removeLast();
            return {409,
                    QJsonObject{{"error", "Slots already set at these times - send \"overwrite\": true to replace them"},
                                {"conflicts", conflicts}},
                    QString()};
        }
        if (!m_store.upsertMany(rows))
            return err(500, "Not saved: " + m_store.lastError());
        for (const SlotRecord &o : std::as_const(orphans))
            m_store.deleteOne(o.date, o.time);
        apiSlotsChanged();

        QJsonObject o{{"group", group}, {"created", int(times.size())}, {"rows", int(rows.size())},
                      {"first", SlotApi::timeText(times.first().date(), times.first().time())},
                      {"last", SlotApi::timeText(times.last().date(), times.last().time())},
                      {"replaced", int(conflicts.size())}};
        if (rows.size() <= 100)
            o.insert("slots", SlotApi::slotsToJson(rows));
        QStringList warnings = p->warnings;
        if (start < naive(TxPlan::slotKey(QDateTime::currentDateTimeUtc(), lt)))
            warnings << "The first slot is in the past";
        if (!warnings.isEmpty())
            o.insert("warnings", toJson(warnings));
        const QString what = times.size() == 1
                                 ? QString("slot %1 saved, %2 MHz").arg(o.value("first").toString()).arg(p->slot.freq, 0, 'f', 4)
                                 : QString("%1 slots saved from %2 every %3 min").arg(times.size()).arg(o.value("first").toString()).arg(every);
        return {201, o, what};
    }

    // ---- one slot: /slots/{time} ----
    const QString when = QUrl::fromPercentEncoding(r.path.mid(7).toUtf8());
    const QDateTime at = SlotApi::parseSlotTime(when, lt, &e);
    if (!at.isValid())
        return err(400, e);
    const auto current = m_store.find(at.date(), at.time());
    if (!current && !m_store.lastError().isEmpty())
        return err(503, "Database error: " + m_store.lastError());
    const bool oneMsg = ui->asOnecheckBox->isChecked();
    const QDateTime nextAt = at.addSecs(120);
    auto isPairHead = [oneMsg](const std::optional<SlotRecord> &s) {
        return s && s->slotNo == 1 && (s->msgType == 2 || s->msgType == 3) && !oneMsg;
    };

    if (m == "GET") {
        if (!current)
            return err(404, "No slot at " + SlotApi::timeText(at.date(), at.time()));
        return {200, SlotApi::slotToJson(*current), QString()};
    }
    if (!r.controlAllowed)
        return notAllowed();

    if (m == "DELETE") {
        if (!current)
            return err(404, "No slot at " + SlotApi::timeText(at.date(), at.time()));
        if (!m_store.deleteOne(at.date(), at.time()))
            return err(500, "Not deleted: " + m_store.lastError());
        int n = 1;
        if (isPairHead(current))   // as the grid's Delete: the second half of a type 2/3 pair too
            if (const auto s2 = m_store.find(nextAt.date(), nextAt.time()); s2 && s2->slotNo == 2) {
                m_store.deleteOne(s2->date, s2->time);
                ++n;
            }
        apiSlotsChanged();
        return {200, QJsonObject{{"deleted", n}}, "slot " + SlotApi::timeText(at.date(), at.time()) + " deleted"};
    }

    if (m != "PUT" && m != "PATCH")
        return err(405, "Use GET, PUT, PATCH or DELETE");
    if (m == "PATCH" && !current)
        return err(404, "No slot at " + SlotApi::timeText(at.date(), at.time()) + " - use PUT to make one");
    for (const char *k : {"every", "until", "count"})
        if (body.contains(k))
            return err(400, QString("%1 is for POST /api/v1/slots").arg(k));
    if (body.contains("time") && SlotApi::parseSlotTime(body.value("time").toString(), lt, &e) != at)
        return err(400, "time in the body is not the slot's time - to move a slot, DELETE it and PUT the new one");

    // PUT replaces the slot (missing fields take the TX Configuration defaults); PATCH changes only what's sent
    const auto p = SlotApi::parseSlot(body, apiStation(), &e, m == "PATCH" ? current : std::nullopt);
    if (!p)
        return err(400, e);
    const auto next = m_store.find(nextAt.date(), nextAt.time());
    const bool ownSecond = isPairHead(current) && next && next->slotNo == 2;
    if (p->pair && next && !ownSecond && !body.value("overwrite").toBool())
        return {409,
                QJsonObject{{"error", "A type 2/3 message needs the next slot too, and it is in use - send \"overwrite\": true"},
                            {"conflicts", QJsonArray{SlotApi::timeText(nextAt.date(), nextAt.time())}}},
                QString()};
    QString group = body.value("group").toString().trimmed();
    if (group.isEmpty())
        group = current && !current->parent.isEmpty() ? current->parent : groupKey(at.date(), at.time());
    const QVector<SlotRecord> rows = SlotApi::rowsFor(*p, at, group);
    if (!m_store.upsertMany(rows))
        return err(500, "Not saved: " + m_store.lastError());
    if (ownSecond && !p->pair)   // was a pair, now one slot
        m_store.deleteOne(next->date, next->time);
    apiSlotsChanged();

    QJsonObject o{{"slots", SlotApi::slotsToJson(rows)}};
    QStringList warnings = p->warnings;
    if (current && current->repeating)
        warnings << "This slot was part of a repeating set - only this one was changed";
    if (current && current->slotNo == 2)
        warnings << "This was the second half of a type 2/3 message";
    if (at < naive(TxPlan::slotKey(QDateTime::currentDateTimeUtc(), lt)))
        warnings << "The slot is in the past";
    if (!warnings.isEmpty())
        o.insert("warnings", toJson(warnings));
    return {current ? 200 : 201, o,
            QString("slot %1 %2, %3 MHz").arg(SlotApi::timeText(at.date(), at.time()), current ? "changed" : "saved")
                .arg(p->slot.freq, 0, 'f', 4)};
}

// ---------------------------------------------------------------------------
// API key box on the Remote tab
// ---------------------------------------------------------------------------

void MainWindow::setupApiKeyUi()   // the "Third-party API" box is in mainwindow.ui (Remote tab)
{
    m_apiStateLabel = ui->remoteApiStateLabel;
    m_apiNewButton = ui->remoteApiNewKeyButton;
    m_apiRemoveButton = ui->remoteApiRemoveKeyButton;
    m_apiKeyBox = ui->remoteApiKeyTextBox;
    connect(m_apiNewButton, &QPushButton::clicked, this, &MainWindow::apiNewKey);
    connect(m_apiRemoveButton, &QPushButton::clicked, this, &MainWindow::apiRemoveKey);
    showApiKeyState();
}

void MainWindow::showApiKeyState()
{
    if (!m_apiStateLabel)
        return;
    QString text, colour = "gray";
    if (!m_remoteCfg.hasApiKey()) {
        text = "API off - no key";
    } else if (!m_remoteCfg.enabled) {
        text = "API key set - turn on remote access to use it";
        colour = "darkorange";
    } else {
        text = QString("API on (changes %1)").arg(m_remoteCfg.allowTxRx ? "allowed" : "not allowed - read only");
        colour = "darkgreen";
    }
    m_apiStateLabel->setText(text);
    m_apiStateLabel->setStyleSheet(QString("color: %1;").arg(colour));
    m_apiRemoveButton->setEnabled(m_remoteCfg.hasApiKey());
}

void MainWindow::apiNewKey()
{
    if (m_remoteCfg.hasApiKey()
        && !Msg::yesNo(this, "Make a new API key?\nPrograms using the old key will stop working.", "API key"))
        return;
    RemoteConfig c = m_remoteCfg;
    const QString key = Remote::newApiKey();
    Remote::setApiKey(&c.apiKeySalt, &c.apiKeyHash, key);
    QString e;
    if (!Remote::saveConfig(Remote::configDir(), c, &e)) {
        Msg::ok(this, "API key not saved: " + e, "API key");
        return;
    }
    m_remoteCfg = c;
    if (m_remote)
        m_remote->updateConfig(c);
    m_apiKeyBox->setText(key);
    m_apiKeyBox->selectAll();
    m_apiKeyBox->setFocus();
    QApplication::clipboard()->setText(key);
    Rx::debugLog("Remote: new API key made");
    showApiKeyState();
    Msg::timed(this, "New API key made and copied to the clipboard.\nIt won't be shown again.", "API key", 3000);
}

void MainWindow::apiRemoveKey()
{
    if (!m_remoteCfg.hasApiKey()
        || !Msg::yesNo(this, "Remove the API key?\nOther programs will no longer be able to use the API.", "API key"))
        return;
    RemoteConfig c = m_remoteCfg;
    c.apiKeySalt.clear();
    c.apiKeyHash.clear();
    QString e;
    if (!Remote::saveConfig(Remote::configDir(), c, &e)) {
        Msg::ok(this, "Not saved: " + e, "API key");
        return;
    }
    m_remoteCfg = c;
    if (m_remote)
        m_remote->updateConfig(c);
    m_apiKeyBox->clear();
    Rx::debugLog("Remote: API key removed");
    showApiKeyState();
}
