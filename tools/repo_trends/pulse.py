#!/usr/bin/env python3
"""Chart github.com/google/android-cuttlefish/pulse activity (PRs opened and
merged) over time."""
import collections
import datetime
import json
import subprocess
import sys
import urllib.error
import urllib.request

REPO = "google/android-cuttlefish"
DAYS = 365
SHEETS_API = "https://sheets.googleapis.com/v4/spreadsheets"
CHART_TAB, DATA_TAB = 0, 1
CHART_W, CHART_H = 1400, 600

AUTH_HELP = """\
Could not call the Google Sheets API with your gcloud application-default credentials. To fix:
  1. Log in with the Sheets scope:
       gcloud auth application-default login --scopes=openid,https://www.googleapis.com/auth/userinfo.email,https://www.googleapis.com/auth/cloud-platform,https://www.googleapis.com/auth/spreadsheets
  2. Set a gcloud project that has the Sheets API enabled (used as quota project):
       gcloud config set project <project-id>
       gcloud services enable sheets.googleapis.com --project <project-id>
"""


def run(*cmd):
    return subprocess.check_output(cmd, text=True)


def sheets(url, body):
    """POST to the Sheets API using the gcloud application-default access token."""
    token = run("gcloud", "auth", "application-default", "print-access-token").strip()
    project = run("gcloud", "config", "get-value", "project").strip()
    req = urllib.request.Request(url, data=json.dumps(body).encode(), method="POST", headers={
        "Authorization": f"Bearer {token}", "X-Goog-User-Project": project,
        "Content-Type": "application/json"})
    try:
        with urllib.request.urlopen(req) as resp:
            return json.load(resp)
    except urllib.error.HTTPError as e:
        print(f"Sheets API error {e.code}: {e.read().decode()}", file=sys.stderr)
        if e.code in (401, 403):
            print(AUTH_HELP, file=sys.stderr)
        sys.exit(1)


def monday(day):
    return day - datetime.timedelta(days=day.weekday())


def cell(v):
    return {"userEnteredValue": {"numberValue": v} if isinstance(v, int) else {"stringValue": str(v)}}


def table(col, rows):
    return {"updateCells": {"start": {"sheetId": DATA_TAB, "rowIndex": 0, "columnIndex": col},
                            "rows": [{"values": [cell(v) for v in r]} for r in rows],
                            "fields": "userEnteredValue"}}


def chart(title, col, nrows):
    def src(c):
        return {"sourceRange": {"sources": [{"sheetId": DATA_TAB, "startRowIndex": 0, "endRowIndex": nrows,
                                             "startColumnIndex": c, "endColumnIndex": c + 1}]}}
    return {"addChart": {"chart": {
        "spec": {
            "title": title,
            "basicChart": {
                "chartType": "LINE",
                "legendPosition": "TOP_LEGEND",
                "headerCount": 1,
                "axis": [{"position": "LEFT_AXIS", "title": "PRs"}],
                "domains": [{"domain": src(col)}],
                "series": [{"series": src(col + 1), "targetAxis": "LEFT_AXIS",
                            "pointStyle": {"shape": "CIRCLE", "size": 4}},
                           {"series": src(col + 2), "targetAxis": "LEFT_AXIS",
                            "pointStyle": {"shape": "SQUARE", "size": 4}}],
            },
        },
        "position": {"overlayPosition": {"anchorCell": {"sheetId": CHART_TAB, "rowIndex": 0,
                                                        "columnIndex": 0},
                                         "widthPixels": CHART_W, "heightPixels": CHART_H}},
    }}}


# 1. Fetch PRs and bucket them by day and by week.
today = datetime.date.today()
start = today - datetime.timedelta(days=DAYS)
opened, merged = collections.Counter(), collections.Counter()
for line in run("gh", "api", f"/repos/{REPO}/pulls?state=all&sort=created&direction=desc&per_page=100",
                "--paginate", "--jq", ".[] | {created_at, merged_at}").splitlines():
    pr = json.loads(line)
    opened[datetime.date.fromisoformat(pr["created_at"][:10])] += 1
    if pr["merged_at"]:
        merged[datetime.date.fromisoformat(pr["merged_at"][:10])] += 1

days = [start + datetime.timedelta(days=i) for i in range(DAYS + 1)]
daily = [["day", "PRs opened", "PRs merged"]] + [[d, opened[d], merged[d]] for d in days]
weeks = sorted({monday(d) for d in days})
weekly = [["week", "PRs opened", "PRs merged"]] + [
    [w, sum(opened[w + datetime.timedelta(days=i)] for i in range(7)),
     sum(merged[w + datetime.timedelta(days=i)] for i in range(7))] for w in weeks]

# 2. Create the spreadsheet: "Chart" tab first, "Data" tab second.
sheet_id = sheets(SHEETS_API, {"properties": {"title": f"{REPO} PR activity"}})["spreadsheetId"]
requests = [
    {"updateSheetProperties": {"properties": {"sheetId": CHART_TAB, "title": "Chart",
                                              "gridProperties": {"hideGridlines": True}},
                               "fields": "title,gridProperties.hideGridlines"}},
    {"addSheet": {"properties": {"sheetId": DATA_TAB, "title": "Data", "index": 1,
                                 "gridProperties": {"frozenRowCount": 1}}}},
    table(0, daily),
    table(4, weekly),
    chart(f"{REPO}: PRs per week", 4, len(weekly)),
]
sheets(f"{SHEETS_API}/{sheet_id}:batchUpdate", {"requests": requests})
print(f"https://docs.google.com/spreadsheets/d/{sheet_id}")
