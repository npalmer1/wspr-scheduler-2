// JSON API end to end: the real main window against the scratch MariaDB (tests/fixture.sql), remote access
// and an API key set up in remote.ini before start-up, requests from a client in another thread (the server
// runs in the window's thread). Uses slots on 2030-01-02/03 and removes them at the end.
// Run with QT_QPA_PLATFORM=offscreen on a machine without a display.
#include "appfont.h"
#include "mainwindow.h"
#include "slotstore.h"

#include <QApplication>
#include <QCheckBox>
#include <QDialog>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QSettings>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QSslSocket>
#include <QTabWidget>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <cstdio>

static int fails = 0;
#define CHECK(c) do { if (!(c)) { ++fails; std::printf("FAIL line %d: %s\n", __LINE__, #c); } else std::printf("ok   %s\n", #c); } while (0)

static QVariant dbValue(const QString &sql)
{
    QSqlDatabase d = QSqlDatabase::contains("check") ? QSqlDatabase::database("check") : QSqlDatabase::addDatabase("QMYSQL", "check");
    d.setHostName("127.0.0.1"); d.setUserName("admin"); d.setPassword("wspr");
    d.open();
    QSqlQuery q(d);
    q.exec(sql);
    return q.next() ? q.value(0) : QVariant();
}

struct Resp
{
    int code = 0;
    QJsonObject json;
    QString raw;
};

int main(int argc, char **argv)
{
    qputenv("WSPRSKED_SUN_URL", "http://127.0.0.1:9/v2");
    QTemporaryDir remoteDir;
    qputenv("WSPRSKED_REMOTE_DIR", remoteDir.path().toUtf8());
    QApplication app(argc, argv);
    QCoreApplication::setOrganizationName("G4GCI-apitest");
    QCoreApplication::setApplicationName("WSPR Sked api test");
    applyAppFont();
    if (!SlotStore().loadConfig()) {
        std::printf("api_uitest: no scratch database; skipped\n");
        return 77;
    }
    dbValue("DELETE FROM wspr_slots.slots WHERE `date` >= '2030-01-02' AND `date` <= '2030-01-04'");

    // remote access on, TX/RX control allowed, an API key - as the Remote tab would have saved them
    QTcpServer probe;
    probe.listen(QHostAddress::LocalHost);
    const int port = probe.serverPort();
    probe.close();
    RemoteConfig cfg;
    cfg.enabled = true;
    cfg.allowTxRx = true;
    cfg.port = port;
    cfg.user = "neville";
    Remote::setSecret(&cfg.passwordSalt, &cfg.passwordHash, "radio rocks 73");
    Remote::setSecret(&cfg.passcodeSalt, &cfg.passcodeHash, "4711");
    const QString key = Remote::newApiKey();
    Remote::setApiKey(&cfg.apiKeySalt, &cfg.apiKeyHash, key);
    QString err;
    CHECK(Remote::saveConfig(remoteDir.path(), cfg, &err));

    QStringList answered;
    QTimer autoAnswer;
    QObject::connect(&autoAnswer, &QTimer::timeout, [&] {
        for (QWidget *w : QApplication::topLevelWidgets()) {
            auto *d = qobject_cast<QDialog *>(w);
            if (!d || !d->isVisible() || d->objectName() != "MessageDialog") continue;
            if (auto *l = d->findChild<QLabel *>()) answered << l->text().split('\n').first();
            for (QPushButton *b : d->findChildren<QPushButton *>())
                if (b->text() == "Yes" || b->text() == "OK") { b->click(); break; }
        }
    });
    autoAnswer.start(30);
    auto pump = [&](int ms = 100) { QEventLoop l; QTimer::singleShot(ms, &l, &QEventLoop::quit); l.exec(); };

    MainWindow w;
    w.show();
    pump(800);
    CHECK(w.remoteServer() && w.remoteServer()->isListening());
    if (!w.remoteServer() || !w.remoteServer()->isListening()) {
        std::printf("api_uitest: remote server not running\n");
        return 1;
    }
    QString useKey = key;
    auto call = [&](const QByteArray &method, const QByteArray &path, const QJsonObject &body = {}, bool sendBody = false) {
        QByteArray out;
        const QByteArray json = sendBody ? QJsonDocument(body).toJson(QJsonDocument::Compact) : QByteArray();
        QThread *th = QThread::create([&] {
            QSslSocket s;
            s.setPeerVerifyMode(QSslSocket::VerifyNone);
            s.connectToHostEncrypted("127.0.0.1", quint16(port));
            if (!s.waitForEncrypted(10000)) return;
            QByteArray req = method + ' ' + "/api/v1" + path + " HTTP/1.1\r\nHost: x\r\nAuthorization: Bearer "
                             + useKey.toLatin1() + "\r\n";
            if (!json.isEmpty())
                req += "Content-Type: application/json\r\nContent-Length: " + QByteArray::number(json.size()) + "\r\n";
            s.write(req + "\r\n" + json);
            while (s.waitForReadyRead(10000)) out += s.readAll();
        });
        th->start();
        while (!th->isFinished()) pump(10);
        delete th;
        Resp r;
        r.raw = QString::fromUtf8(out);
        r.code = r.raw.section(' ', 1, 1).toInt();
        const int end = out.indexOf("\r\n\r\n");
        r.json = QJsonDocument::fromJson(out.mid(end + 4)).object();
        return r;
    };
    auto body = [&](const Resp &r) { return QString::fromUtf8(QJsonDocument(r.json).toJson(QJsonDocument::Compact)); };

    // ---- reading ----
    Resp r = call("GET", "");
    CHECK(r.code == 200 && r.json["api"].toString() == "v1" && r.json["control"].toBool());
    r = call("GET", "/status");
    CHECK(r.code == 200 && r.json["callsign"].toString() == "G4GCI" && r.json.contains("txEnabled") && r.json["timeBase"].toString() == "UTC");
    std::printf("     status: %s\n", qPrintable(body(r)));
    r = call("GET", "/frequencies");
    CHECK(r.code == 200 && r.json["frequencies"].toArray().size() >= 3);
    r = call("GET", "/antennas");
    const QJsonArray ants = r.json["antennas"].toArray();
    CHECK(r.code == 200 && ants.size() == 3 && ants[1].toObject()["name"].toString() == "Vertical");
    CHECK(ants[1].toObject()["switchPort"].toInt() == 3);
    r = call("GET", "/hardware");
    CHECK(r.code == 200 && r.json.contains("filters") && r.json.contains("rigs") && r.json.contains("selectedFilter"));
    std::printf("     hardware: %s\n", qPrintable(body(r)));
    CHECK(call("GET", "/nothing").code == 404);
    r = call("GET", "/slots?from=2030-01-02&to=2030-01-03");
    CHECK(r.code == 200 && r.json["slots"].toArray().isEmpty());

    // ---- one slot: PUT, GET, PATCH ----
    r = call("PUT", "/slots/2030-01-02T10:00", QJsonObject{{"freq", 7.0386}, {"offset", 23}, {"dBm", 37}, {"antenna", "Vertical"}}, true);
    CHECK(r.code == 201);
    std::printf("     put: %s\n", qPrintable(body(r)));
    CHECK(dbValue("SELECT CONCAT(frequency,'|',`offset`,'|',power,'|',antenna,'|',switch,'|',switchport,'|',tuner,'|',active,'|',msgtype) "
                  "FROM wspr_slots.slots WHERE date='2030-01-02' AND time='10:00:00'").toString() == "7.0386|23|37|Vertical|1|4|1|1|1");
    r = call("GET", "/slots/2030-01-02T10:00");
    CHECK(r.code == 200 && r.json["freq"].toDouble() == 7.0386 && r.json["antenna"].toString() == "Vertical" && r.json["tx"].toBool());
    r = call("PATCH", "/slots/2030-01-02T10:00", QJsonObject{{"tx", false}, {"dBm", 30}}, true);
    CHECK(r.code == 200 && dbValue("SELECT CONCAT(active,'|',power,'|',frequency) FROM wspr_slots.slots WHERE date='2030-01-02' AND time='10:00:00'").toString() == "0|30|7.0386");
    CHECK(call("PATCH", "/slots/2030-01-02T10:02", QJsonObject{{"tx", false}}, true).code == 404);
    r = call("PUT", "/slots/2030-01-02T10:01", QJsonObject{}, true);
    CHECK(r.code == 400 && r.json["error"].toString().contains("even minute"));
    r = call("PUT", "/slots/2030-01-02T10:04", QJsonObject{{"freq", 99.1234}}, true);
    CHECK(r.code == 400 && r.json["error"].toString().contains("frequency list"));
    r = call("PUT", "/slots/2030-01-02T10:04", QJsonObject{{"antenna", "Beam"}}, true);
    CHECK(r.code == 400);
    r = call("PUT", "/slots/2030-01-02T10:04", QJsonObject{{"every", 10}}, true);
    CHECK(r.code == 400 && r.json["error"].toString().contains("POST"));

    // ---- every N minutes ----
    r = call("POST", "/slots", QJsonObject{{"time", "2030-01-02T22:00"}, {"every", 30}, {"until", "2030-01-03T02:00"},
                                           {"freq", 14.0956}, {"antenna", 1}, {"dBm", 23}}, true);
    CHECK(r.code == 201 && r.json["created"].toInt() == 9 && r.json["last"].toString() == "2030-01-03T02:00");
    const QString group = r.json["group"].toString();
    CHECK(group == "2030-01-02 22:00 every 30");
    CHECK(dbValue("SELECT COUNT(*) FROM wspr_slots.slots WHERE parent='2030-01-02 22:00 every 30'").toInt() == 9);
    r = call("GET", "/slots?from=2030-01-02T23:00&to=2030-01-03T01:00");
    CHECK(r.code == 200 && r.json["slots"].toArray().size() == 4);
    // overlapping run: refused without overwrite, then replaces
    r = call("POST", "/slots", QJsonObject{{"time", "2030-01-03T01:00"}, {"every", 60}, {"count", 3}, {"freq", 7.0386}}, true);
    CHECK(r.code == 409 && r.json["conflicts"].toArray().size() == 2);
    r = call("POST", "/slots", QJsonObject{{"time", "2030-01-03T01:00"}, {"every", 60}, {"count", 3}, {"freq", 7.0386}, {"overwrite", true}, {"group", "night run"}}, true);
    CHECK(r.code == 201 && r.json["replaced"].toInt() == 2);
    CHECK(dbValue("SELECT frequency FROM wspr_slots.slots WHERE date='2030-01-03' AND time='02:00:00'").toDouble() == 7.0386);
    r = call("GET", "/slots?from=2030-01-02&to=2030-01-04&group=night%20run");
    CHECK(r.json["slots"].toArray().size() == 3);
    r = call("DELETE", "/slots?group=night%20run");
    CHECK(r.code == 200 && r.json["deleted"].toInt() == 3);
    r = call("DELETE", "/slots?from=2030-01-02T22:00&to=2030-01-03T00:00");
    CHECK(r.code == 200 && r.json["deleted"].toInt() == 4);
    r = call("DELETE", "/slots/2030-01-02T10:00");
    CHECK(r.code == 200 && r.json["deleted"].toInt() == 1);
    CHECK(call("DELETE", "/slots/2030-01-02T10:00").code == 404);
    CHECK(call("DELETE", "/slots").code == 400);

    // ---- type 2/3 pairs ----
    auto *type2 = w.findChild<QCheckBox *>("Type2checkBox");
    auto *callBox = w.findChild<QLineEdit *>("CalltextBox");
    const QString oldCall = callBox->text();
    r = call("PUT", "/slots/2030-01-02T12:00", QJsonObject{{"msgType", 2}}, true);
    if (!type2->isChecked())
        CHECK(r.code == 400 && r.json["error"].toString().contains("not allowed"));
    type2->setChecked(true);
    callBox->setText("G4GCI/P");
    w.findChild<QCheckBox *>("asOnecheckBox")->setChecked(false);
    call("PUT", "/slots/2030-01-02T12:02", QJsonObject{{"freq", 7.0386}}, true);   // in the way
    r = call("PUT", "/slots/2030-01-02T12:00", QJsonObject{{"msgType", 2}}, true);
    CHECK(r.code == 409);
    r = call("PUT", "/slots/2030-01-02T12:00", QJsonObject{{"msgType", 2}, {"overwrite", true}}, true);
    CHECK(r.code == 201 && r.json["slots"].toArray().size() == 2);
    CHECK(dbValue("SELECT CONCAT(slotno,'|',msgtype) FROM wspr_slots.slots WHERE date='2030-01-02' AND time='12:02:00'").toString() == "2|2");
    r = call("PATCH", "/slots/2030-01-02T12:00", QJsonObject{{"msgType", 1}}, true);   // now one slot: second half goes
    CHECK(r.code == 200 && dbValue("SELECT COUNT(*) FROM wspr_slots.slots WHERE date='2030-01-02' AND time='12:02:00'").toInt() == 0);
    call("PATCH", "/slots/2030-01-02T12:00", QJsonObject{{"msgType", 2}}, true);
    CHECK(dbValue("SELECT COUNT(*) FROM wspr_slots.slots WHERE date='2030-01-02' AND time IN ('12:00:00','12:02:00')").toInt() == 2);
    r = call("DELETE", "/slots/2030-01-02T12:00");
    CHECK(r.json["deleted"].toInt() == 2);
    r = call("POST", "/slots", QJsonObject{{"time", "2030-01-02T14:00"}, {"every", 2}, {"count", 3}, {"msgType", 2}}, true);
    CHECK(r.code == 400 && r.json["error"].toString().contains("at least 4"));
    callBox->setText(oldCall);
    type2->setChecked(false);

    // ---- TX / schedule / filter / rig ----
    auto *enable = w.findChild<QCheckBox *>("enableTXcheckBox");
    auto *noSked = w.findChild<QCheckBox *>("noSkedcheckBox");
    r = call("PUT", "/tx", QJsonObject{{"enabled", false}}, true);
    CHECK(r.code == 200 && !enable->isChecked());
    CHECK(call("PUT", "/tx", QJsonObject{{"enabled", "no"}}, true).code == 400);
    CHECK(call("GET", "/tx").code == 405);
    r = call("PUT", "/schedule", QJsonObject{{"enabled", false}}, true);
    CHECK(r.code == 200 && noSked->isChecked());
    call("PUT", "/schedule", QJsonObject{{"enabled", true}}, true);
    CHECK(!noSked->isChecked());
    r = call("PUT", "/filter", QJsonObject{{"id", 99}}, true);
    CHECK(r.code == 404);
    r = call("PUT", "/filter", QJsonObject{{"id", 0}}, true);
    CHECK(r.code == 200 && w.selectedFilter() == 0);
    r = call("PUT", "/rig", QJsonObject{{"id", 0}}, true);
    CHECK(r.code == 200);
    CHECK(call("PUT", "/rig", QJsonObject{{"id", 42}}, true).code == 404);

    // ---- next slot (rigctld isn't running here, so it is refused - the reason comes back) ----
    r = call("POST", "/next-slot", QJsonObject{{"freq", 14.0956}, {"antenna", "Windom"}, {"dBm", 30}, {"tx", false}}, true);
    std::printf("     next-slot: %d %s\n", r.code, qPrintable(body(r)));
    CHECK((r.code == 200 && r.json.contains("cycle")) || (r.code == 409 && !r.json["message"].toString().isEmpty()));
    if (r.code == 200) {   // armed: the status shows it, with the power asked for, and the schedule is off
        CHECK(!r.json["tx"].toBool() && r.json["slot"].toObject()["dBm"].toInt() == 30 && noSked->isChecked());
        const Resp s = call("GET", "/status");
        CHECK(s.json["nextSlot"].toObject()["source"].toString() == "next-slot" && s.json["nextSlot"].toObject()["dBm"].toInt() == 30);
        noSked->setChecked(false);
    }
    CHECK(call("POST", "/next-slot", QJsonObject{{"freq", 14.0956}}, true).code == 400);

    // ---- read only when "Allow remote TX/RX control" is off ----
    w.findChild<QCheckBox *>("remoteAllowTxCheckBox")->setChecked(false);
    w.findChild<QPushButton *>("remoteSaveButton")->click();
    pump(500);
    CHECK(call("GET", "/status").code == 200);
    r = call("PUT", "/slots/2030-01-02T16:00", QJsonObject{}, true);
    CHECK(r.code == 403 && r.json["error"].toString().contains("Allow remote TX/RX control"));
    CHECK(call("PUT", "/tx", QJsonObject{{"enabled", true}}, true).code == 200);   // as the web page's TX buttons
    CHECK(enable->isChecked());
    enable->setChecked(false);

    // ---- API key box on the Remote tab: a new key replaces the old one ----
    QLabel *state = nullptr;
    for (QLabel *l : w.findChildren<QLabel *>())
        if (l->text().startsWith("API on")) state = l;
    CHECK(state && state->text().contains("read only"));
    QPushButton *newKey = nullptr;
    for (QPushButton *b : w.findChildren<QPushButton *>())
        if (b->text() == "New API key") newKey = b;
    CHECK(newKey != nullptr);
    if (newKey) {
        auto *tabs = w.findChild<QTabWidget *>("tabControl1");
        for (int i = 0; i < tabs->count(); ++i)
            if (tabs->tabText(i) == "Remote") tabs->setCurrentIndex(i);
        pump(100);
        w.grab().save("api_remote_tab.png");
        newKey->click();
        pump(300);
        CHECK(answered.filter("Make a new API key?").size() == 1);
        QString shown;
        for (QLineEdit *e : w.findChildren<QLineEdit *>())
            if (e->isReadOnly() && e->text().size() == 64) shown = e->text();
        CHECK(shown.size() == 64 && shown != key);
        CHECK(call("GET", "/status").code == 401);   // old key
        useKey = shown;
        CHECK(call("GET", "/status").code == 200);
        QFile ini(QDir(remoteDir.path()).filePath("remote.ini"));
        ini.open(QIODevice::ReadOnly);
        CHECK(!ini.readAll().contains(shown.toLatin1()));
        w.grab().save("api_remote_tab_newkey.png");
    }

    dbValue("DELETE FROM wspr_slots.slots WHERE `date` >= '2030-01-02' AND `date` <= '2030-01-04'");
    if (fails)
        for (const QString &a : answered) std::printf("  dialog: %s\n", qPrintable(a));
    std::printf(fails ? "api_uitest: %d FAILED\n" : "api_uitest: all passed\n", fails);
    autoAnswer.stop();
    w.setAttribute(Qt::WA_DontShowOnScreen);
    QSettings().clear();
    std::_Exit(fails ? 1 : 0);   // skip the exit questions
}
