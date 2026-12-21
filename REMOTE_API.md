# WSPR Scheduler 2 – JSON API (v1)

Other programs can use this API to read the station status and set up WSPR slots: time, frequency,
offset, power, antenna (which sets the antenna switch, port and tuner), TX or RX, and message type.
They can also switch TX and the schedule on or off, choose the filter board and the Non Rigctl TX rig,
and use the next 2-minute slot straight away.

The API is served by the same HTTPS server as the Remote page, on the same port (default 5029), under
`/api/v1/`.

## Setting up (Remote tab)

1. Tick **Enable remote access**, set a port, username, password and passcode, and press **Save**. The API
   only runs while remote access is on.
2. Press **New API key** in the **Third-party API** box. The key (64 hex characters) is shown once and
   copied to the clipboard. Only a salted hash is stored (`remote.ini`), so keep the key somewhere safe.
   **New API key** again replaces it; **Remove key** turns the API off.
3. Tick **Allow remote TX/RX control** if the program should be able to change things. Without it the API
   is read-only, apart from TX on/off and schedule on/off, which the Remote page also allows.

## Requests

* Send the key on every request as `Authorization: Bearer <key>`, or as `X-API-Key: <key>`.
* Request and response bodies are JSON (`Content-Type: application/json`). Each request uses its own
  connection (`Connection: close`). The largest request accepted is 16 KB.
* The certificate is self-signed. Either pin it (export it from `remote.pfx`) or turn off certificate
  checking for this host only, e.g. `curl -k` or `verify=False` in Python `requests`.
* Five wrong keys or log-ins from one address lock that address out for 15 minutes (`429`), for the
  web page and the API alike.
* Errors come back as `{"error": "..."}` with these status codes:
  * `400`: bad input; the message says what is wrong.
  * `401`: no key, or the wrong key.
  * `403`: the API is off, or the request makes a change and TX/RX control is not allowed.
  * `404`: no such slot or endpoint.
  * `405`: wrong method for this endpoint.
  * `409`: conflict (a slot is already in use, or the station is transmitting now).
  * `503`: database error.
* Changes appear in the **Last remote activity** list on the Remote tab as `API: ...`. Reads are not logged.

### Times

Slots are stored in the station's time base: UTC, or local time if **LT** is ticked. `GET /status`
gives it as `timeBase`.

* `2026-12-21T11:38` means 11:38 in the station's time base.
* `2026-12-21T11:38Z` or `2026-12-21T12:38+01:00` are converted to the station's time base.
* Slot times must be on an even minute (WSPR cycles start every 2 minutes).
* For the `from` and `to` of a range, any minute is allowed, and a date alone means 00:00.

The scheduler looks up the next slot at hh:mm:54 of the odd minute before each cycle. A change made after
that applies from the cycle after.

## Slot fields

| field | type | meaning | default (new slot) |
|---|---|---|---|
| `freq` | number (MHz) | must be in the frequency list (`GET /frequencies`) | TX Configuration default |
| `offset` | integer (Hz) | audio offset within the WSPR window, 0–200 | TX Configuration default |
| `dBm` | integer | power: 0 3 7 10 13 17 20 23 27 30 33 37 40 43 47 50 53 57 60 | TX Configuration default |
| `antenna` | string or number | name or `antNo` from `GET /antennas`; sets switch, port, second switch and tuner | default antenna |
| `tx` | boolean | `true` = transmit (the editor's "Activate slot?"), `false` = receive | `true` |
| `msgType` | 1 or 2 | 2 = type 2/3 message (compound call or 6-character locator) | 1 |

* 22 m and 8 m are receive only, so a TX slot on those bands is saved as RX, with a warning.
* `msgType: 2` needs type 2/3 to be allowed in TX Configuration. With **send as one transmission** off,
  it takes two slots: this one and the one 2 minutes later (`slotNo` 1 and 2), as in the slot editor.
  If the callsign and locator fit a type 1 message, the slot is saved as type 1, with a warning.
* Unknown fields are refused (`400`), so typing mistakes don't pass silently.

Slots are returned as:

```json
{"time": "2026-12-21T11:38", "freq": 28.1246, "offset": 23, "dBm": 37, "watts": 5,
 "antenna": "Cobwebb 20-6m", "switch": 1, "switchPort": 2, "switch2": 0, "switchPort2": 0, "tuner": 0,
 "tx": true, "msgType": 1, "slotNo": 1, "group": "2026-12-21 11:38"}
```

`switchPort` is the port as shown in the slot editor (1 = first port, 0 = no switch).

`group` is stored as the slot's parent. A run made with `every` shares one group, so the whole run can
be listed or deleted together. Slots made in the editor with **Allow repeating slots each day** also have
`"repeating": true`, `rptType` and `end`.

## Endpoints

All paths are under `https://<host>:<port>/api/v1`. The "Needs control" column means **Allow remote
TX/RX control** must be ticked.

| method and path | what it does | needs control |
|---|---|---|
| `GET /` | version, time base, list of endpoints | |
| `GET /status` | clock, TX/schedule state, transmitting, next slot, rig, filter | |
| `PUT /tx` | `{"enabled": true/false}`: Enable TX / Disable TX | no (as the web page) |
| `PUT /schedule` | `{"enabled": true/false}`: schedule on/off | no (as the web page) |
| `GET /frequencies` | `[{"freq": 14.0956, "rxOnly": false}, ...]` | |
| `GET /antennas` | antennas with their switch, port and tuner | |
| `GET /hardware` | switches, tuners, filter boards, `selectedFilter`, rigs, `selectedRig`, `rigctld` | |
| `PUT /filter` | `{"id": n}`: filter board in use (0 = none) | yes |
| `PUT /rig` | `{"id": n}`: Non Rigctl TX rig (0 = none); only used while rigctld is off | yes |
| `GET /slots?from=&to=&group=` | slots in a range (default: the next 24 hours; at most 31 days and 2000 slots, `more: true` if cut) | |
| `POST /slots` | make a slot, or a run with `every` | yes |
| `DELETE /slots?from=&to=` or `?group=` | delete a range or a run | yes |
| `GET /slots/{time}` | one slot | |
| `PUT /slots/{time}` | make or replace the slot at that time (missing fields use the defaults) | yes |
| `PATCH /slots/{time}` | change only the fields sent | yes |
| `DELETE /slots/{time}` | delete it (and the second half of a type 2/3 pair) | yes |
| `POST /next-slot` | the Remote page's **Go next slot**, with options | yes |

### POST /slots: one slot, or every N minutes

```json
{"time": "2026-12-21T12:00", "every": 10, "until": "2026-12-21T18:00",
 "freq": 14.0956, "dBm": 23, "antenna": "Windom", "tx": true}
```

* `every`: an even number of minutes, 2 to 1440. With it, give either `until` (inclusive) or `count`
  (number of slots). At most 2000 slots per request. A type 2/3 pair needs `every` of 4 or more.
* Without `every`, a single slot is made.
* If any of the times is already in use, nothing is written and you get `409` with a list of
  `conflicts`. Send `"overwrite": true` to replace them.
* `group` is optional. The default is `"<first time> every <N>"`.

The reply (`201`) gives `group`, `created`, `first`, `last`, `replaced`, any `warnings`, and the
`slots` themselves when there are 100 or fewer.

### POST /next-slot

```json
{"freq": 14.0956, "antenna": "Windom", "dBm": 30, "offset": 80, "msgType": 1, "tx": true}
```

This turns the schedule off and uses the next 2-minute cycle on that frequency and antenna, the same as
**Go next slot** on the Remote page:

* It transmits if TX is enabled and `tx` isn't `false`. Otherwise it receives.
* It returns `200` with the `cycle` (UTC) and the `slot`.
* It returns `409` with a `message` when nothing was changed: transmitting now, rigctld not running, or
  no callsign.

## Examples

```sh
KEY=...your key...
H="Authorization: Bearer $KEY"
curl -k -H "$H" https://192.168.1.50:5029/api/v1/status
curl -k -H "$H" -X PUT  -d '{"freq":28.1246,"offset":23,"dBm":37,"antenna":"Cobwebb 20-6m"}' \
     https://192.168.1.50:5029/api/v1/slots/2026-12-21T11:38
curl -k -H "$H" -X POST -d '{"time":"2026-12-22T06:00","every":30,"count":24,"freq":7.0386,"antenna":2}' \
     https://192.168.1.50:5029/api/v1/slots
curl -k -H "$H" "https://192.168.1.50:5029/api/v1/slots?from=2026-12-22&to=2026-12-23"
curl -k -H "$H" -X DELETE "https://192.168.1.50:5029/api/v1/slots?group=2026-12-22%2006:00%20every%2030"
```

```python
import requests
api = "https://192.168.1.50:5029/api/v1"
s = requests.Session()
s.headers["Authorization"] = "Bearer " + KEY
s.verify = False   # self-signed certificate; better: s.verify = "wsprsked.pem"
print(s.get(api + "/status").json())
r = s.post(api + "/slots", json={"time": "2026-12-22T06:00", "every": 20, "until": "2026-12-22T09:00",
                                 "freq": 14.0956, "dBm": 23, "antenna": "Windom"})
print(r.status_code, r.json())
```
