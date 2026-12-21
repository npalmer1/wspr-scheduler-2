#pragma once
// Remote tab: a small HTTPS server so TX (and the schedule) can be switched on or off from a browser
// on a phone, tablet or PC - and, if allowed, a frequency and antenna picked and the next slot used.
// C#: RemoteTabWiring / RemoteCallbacks.
//
// Login needs the username, password and passcode. Only salted PBKDF2 hashes of the password and
// passcode are kept. A self-signed certificate is made the first time (the browser warns about it once).
//
// The same server answers a JSON API for other programs under /api/v1/ (see REMOTE_API.md). It needs an
// API key, sent as "Authorization: Bearer <key>" or "X-API-Key: <key>"; only a salted hash of it is kept.
#include <QByteArray>
#include <QDateTime>
#include <QHash>
#include <QJsonValue>
#include <QObject>
#include <QPointer>
#include <QSslConfiguration>
#include <QString>
#include <QStringList>
#include <QUrlQuery>
#include <functional>

class QSslServer;
class QTcpSocket;

struct RemoteConfig
{
    bool enabled = false;          // "Enable remote access"
    bool allowTxRx = false;        // "Allow remote TX/RX control" (frequency, antenna, Go next slot)
    int port = 5029;
    QString user;
    QByteArray passwordSalt, passwordHash;   // hex
    QByteArray passcodeSalt, passcodeHash;   // hex
    QString pfxPassword;           // protects the generated certificate file
    QByteArray apiKeySalt, apiKeyHash;       // hex; empty = no API key, so the JSON API is off
    bool hasSecrets() const { return !passwordHash.isEmpty() && !passcodeHash.isEmpty(); }
    bool hasApiKey() const { return !apiKeyHash.isEmpty(); }
};

namespace Remote {
QString configDir();                                       // ~/WSPRSkedRemote
bool loadConfig(const QString &dir, RemoteConfig *cfg);    // false if there is no file yet
bool saveConfig(const QString &dir, const RemoteConfig &cfg, QString *error);
void setSecret(QByteArray *salt, QByteArray *hash, const QString &secret);
bool checkSecret(const QByteArray &salt, const QByteArray &hash, const QString &secret);
// API keys are 256-bit random, so one salted SHA-256 is enough (checked on every API request)
QString newApiKey();                                        // 64 hex characters
void setApiKey(QByteArray *salt, QByteArray *hash, const QString &key);
bool checkApiKey(const QByteArray &salt, const QByteArray &hash, const QString &key);
// remote.pfx in dir, made with openssl (or PowerShell on Windows) if it isn't there
bool loadOrCreateCertificate(const QString &dir, RemoteConfig *cfg, QSslConfiguration *ssl, QString *error);
QStringList localUrls(int port);                           // https://<each LAN address>:<port>
QString htmlEscape(const QString &s);
}

// One JSON API request, already authenticated
struct ApiRequest
{
    QString method;               // GET, PUT, POST, DELETE
    QString path;                 // after /api/v1, e.g. "/slots/2026-12-21T11:38"
    QUrlQuery query;
    QJsonValue body{QJsonValue::Undefined};   // parsed JSON body (Undefined if there was none)
    QString address;              // caller's IP address
    bool controlAllowed = false;  // "Allow remote TX/RX control" ticked
};

struct ApiReply
{
    int code = 200;
    QJsonValue body;              // object or array
    QString log;                  // shown in the remote activity list if not empty
};

struct RemoteCallbacks
{
    std::function<QString()> title;            // "WSPR Scheduler - G4GCI"
    std::function<QString()> status;           // several lines
    std::function<QString()> enableTx, disableTx, enableSked, disableSked;
    std::function<bool()> txEnabled, skedEnabled;
    std::function<QStringList()> frequencies;  // "14.0956"
    std::function<QStringList()> antennas;     // "1: Windom"
    std::function<QString(const QString &freqMHz, const QString &antenna)> txNext;   // "Go next slot"
    std::function<ApiReply(const ApiRequest &)> api;                                  // /api/v1/...
};

class RemoteServer : public QObject
{
    Q_OBJECT
public:
    static constexpr int kMaxFailures = 5;           // per address, then locked out
    static constexpr int kLockoutSecs = 15 * 60;
    static constexpr int kSessionIdleSecs = 15 * 60;
    static constexpr int kMaxSessions = 8;
    static constexpr int kMaxConnections = 16;
    static constexpr int kMaxRequestBytes = 16 * 1024;

    explicit RemoteServer(QObject *parent = nullptr);
    ~RemoteServer() override;

    void setCallbacks(const RemoteCallbacks &cb) { m_cb = cb; }
    bool start(const RemoteConfig &cfg, const QSslConfiguration &ssl, QString *error);
    void updateConfig(const RemoteConfig &cfg) { m_cfg = cfg; }   // e.g. a new API key, without logging anyone out
    void stop();
    bool isListening() const;
    int port() const;
    int sessionCount() const { return int(m_sessions.size()); }
    void setFailureDelayMs(int ms) { m_failDelayMs = ms; }   // tests

signals:
    void activity(const QString &line);   // "12:01:05 192.168.1.20 TX disabled"

private:
    struct Session
    {
        QString csrf;
        QDateTime lastUsed;
        QString message;     // shown once on the next page
        QString freq, ant;   // last choice
        QString address;
    };
    struct Failures
    {
        int count = 0;
        QDateTime lockedUntil;
    };
    struct Request
    {
        QString method, path;
        QUrlQuery query;
        QHash<QString, QString> headers;   // lower-case names
        QHash<QString, QString> form;
        QByteArray body;                   // raw body (the API's JSON)
    };

    void acceptConnections();
    void readRequest(QTcpSocket *s);
    void handle(QTcpSocket *s, const Request &r);
    void doAction(Session &ses, const QString &address, const Request &r);
    void handleApi(QTcpSocket *s, const Request &r, const QString &address);
    void sendJson(QTcpSocket *s, int code, const QJsonValue &body, const QList<QByteArray> &extraHeaders = {});
    bool lockedOut(const QString &address, QDateTime *until);
    void recordFailure(const QString &address, const QString &what);
    QString sessionToken(const Request &r) const;
    void send(QTcpSocket *s, int code, const QByteArray &body, const QList<QByteArray> &extraHeaders = {});
    void redirectHome(QTcpSocket *s, const QList<QByteArray> &extraHeaders = {});
    QByteArray loginPage(const QString &message) const;
    QByteArray controlPage(const Session &ses) const;
    void expireSessions();
    void log(const QString &address, const QString &what);

    QSslServer *m_server = nullptr;
    RemoteConfig m_cfg;
    RemoteCallbacks m_cb;
    QHash<QString, Session> m_sessions;       // token -> session
    QHash<QString, Failures> m_failures;      // address -> failed logins
    QHash<QTcpSocket *, QByteArray> m_buffers;
    int m_failDelayMs = 1000;
};
