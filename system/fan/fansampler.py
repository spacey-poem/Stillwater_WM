#
# Once-a-second thermal sample for myshell-fand, logged to SQLite for the
# fan model learner. Everything here is read-only: it takes no part in
# deciding the fan.
#
# Columns are raw readings; filtering (tach glitches, stalls) is the
# learner's job, so nothing is lost if the filter changes later. RAPL
# energy is root-only, which is why this lives in the root daemon.
#
import glob
import os
import sqlite3
import time

SYS = os.environ.get("MYSHELL_FAND_SYSROOT", "")
THERMAL = os.environ.get("MYSHELL_FAND_THERMAL", SYS + "/sys/class/thermal")
HWMON = os.environ.get("MYSHELL_FAND_HWMON", SYS + "/sys/class/hwmon")
POWERCAP = os.environ.get("MYSHELL_FAND_POWERCAP", SYS + "/sys/class/powercap")
SUPPLY = SYS + "/sys/class/power_supply"
CPUS = SYS + "/sys/devices/system/cpu"
PROC = SYS + "/proc"

# thermal zone type -> column
ZONES = {
    "x86_pkg_temp": "t_pkg",
    "TCPU": "t_tcpu",
    "TSR0": "t_tsr0",
    "TSR1": "t_tsr1",
    "TSR2": "t_tsr2",
    "pch_cannonlake": "t_pch",
    "iwlwifi_1": "t_wifi",
}

COLUMNS = [
    ("t", "REAL NOT NULL"),       # unix time
    ("ac", "INTEGER"),            # 1 if a charger is online
    ("bat_status", "TEXT"),       # Charging / Discharging / Full / ...
    ("bat_w", "REAL"),            # + charging, - discharging
    ("mode", "TEXT"),             # auto / manual / learn
    ("duty", "INTEGER"),          # forced duty, NULL in auto
    ("rpm", "INTEGER"),           # raw tach, isolated 0s included
    ("power_w", "REAL"),          # package power over the last interval
    ("util", "REAL"),             # 0..1 busy share of all CPUs
    ("freq_mhz", "REAL"),         # mean scaling_cur_freq
    ("pl1_w", "REAL"),            # effective (lowest) long-term limit
    ("pl2_w", "REAL"),            # effective short-term limit
    ("no_turbo", "INTEGER"),
    ("psi_cpu", "REAL"),          # share of the interval some task waited on CPU
    ("psi_mem", "REAL"),          # ... on memory
    ("psi_mem_full", "REAL"),     # ... all tasks stalled on memory
    ("acpi_fan", "INTEGER"),      # TFN1 cooling state, what thermald drives
    ("fan_target", "INTEGER"),    # custom mode: the rpm the controller aims for
    ("fan_step", "INTEGER"),      # custom mode: active fan step
    ("cpu_step", "INTEGER"),      # custom mode: active CPU limit step
    ("cpu_released", "INTEGER"),  # custom mode: limit lifted for a struggling system
] + [(c, "REAL") for c in ZONES.values()]

SCHEMA_VERSION = 1


def read(path):
    try:
        with open(path) as f:
            return f.read().strip()
    except OSError:
        return None


def read_int(path):
    v = read(path)
    try:
        return int(v)
    except (TypeError, ValueError):
        return None


def acpi_fan():
    """The DPTF fan's cooling device (TFN1, INT3404): thermald drives the fan
    through it, and so can we. None when the firmware has no such fan."""
    for cdev in glob.glob(os.path.join(THERMAL, "cooling_device*")):
        if read(os.path.join(cdev, "type")) == "TFN1":
            return cdev
    return None


class Sampler:
    def __init__(self):
        self._zones = {}
        for zone in glob.glob(os.path.join(THERMAL, "thermal_zone*")):
            col = ZONES.get(read(os.path.join(zone, "type")))
            if col:
                self._zones[col] = os.path.join(zone, "temp")
        self._fan = None
        self._fan_scan = 0.0
        self._find_fan()
        self._rapl = os.path.join(POWERCAP, "intel-rapl:0")
        self._rapl_range = read_int(os.path.join(self._rapl, "max_energy_range_uj"))
        self._limits = [d for d in (self._rapl, os.path.join(POWERCAP, "intel-rapl-mmio:0"))
                        if os.path.isdir(d)]
        self._freqs = glob.glob(os.path.join(CPUS, "cpu[0-9]*/cpufreq/scaling_cur_freq"))
        self._chargers = glob.glob(os.path.join(SUPPLY, "CROS_USBPD_CHARGER*/online")) + \
            glob.glob(os.path.join(SUPPLY, "AC/online"))
        self._acpi_fan = acpi_fan()
        self._prev = None

    def cpu_temp(self):
        """Hottest CPU zone in °C, for the safety guard."""
        temps = [read_int(self._zones[c]) for c in ("t_pkg", "t_tcpu") if c in self._zones]
        temps = [t / 1000.0 for t in temps if t is not None]
        return max(temps) if temps else None

    def _find_fan(self):
        # cros-ec-hwmon can register after this daemon starts at boot, and
        # its hwmon number moves between boots: look again until found.
        self._fan_scan = time.monotonic()
        for hw in glob.glob(os.path.join(HWMON, "hwmon*")):
            if read(os.path.join(hw, "name")) == "cros_ec":
                self._fan = os.path.join(hw, "fan1_input")
                return

    def rpm(self):
        if self._fan is None and time.monotonic() - self._fan_scan >= 5:
            self._find_fan()
        v = read_int(self._fan) if self._fan else None
        if v is None and self._fan and not os.path.exists(self._fan):
            self._fan = None
        return v

    def _counters(self):
        stat = read(os.path.join(PROC, "stat")) or ""
        cpu = stat.split("\n", 1)[0].split()[1:]
        cpu = [int(x) for x in cpu] if cpu else []
        idle = (cpu[3] + cpu[4]) if len(cpu) > 4 else 0
        return {
            "mono": time.monotonic(),
            "energy": read_int(os.path.join(self._rapl, "energy_uj")),
            "busy": sum(cpu) - idle,
            "total": sum(cpu),
            "psi_cpu": self._psi("cpu", "some"),
            "psi_mem": self._psi("memory", "some"),
            "psi_mem_full": self._psi("memory", "full"),
        }

    @staticmethod
    def _psi(res, kind):
        for line in (read(os.path.join(PROC, "pressure", res)) or "").splitlines():
            if line.startswith(kind + " "):
                for field in line.split():
                    if field.startswith("total="):
                        return int(field[6:])
        return None

    def _limit(self, n):
        vals = []
        for d in self._limits:
            v = read_int(os.path.join(d, f"constraint_{n}_power_limit_uw"))
            if v:
                vals.append(v / 1e6)
        return min(vals) if vals else None

    def sample(self, mode, duty, extra=None):
        """One row as a dict, or None on the first call (rates need a previous
        reading). `extra` fills the controller's own columns."""
        now = self._counters()
        prev, self._prev = self._prev, now
        if prev is None:
            return None
        dt = now["mono"] - prev["mono"]
        if dt <= 0:
            return None

        def rate(key, scale):
            a, b = prev[key], now[key]
            if a is None or b is None:
                return None
            return (b - a) / scale / dt

        power = None
        if prev["energy"] is not None and now["energy"] is not None:
            de = now["energy"] - prev["energy"]
            if de < 0 and self._rapl_range:
                de += self._rapl_range
            power = de / 1e6 / dt
        total = now["total"] - prev["total"]
        util = (now["busy"] - prev["busy"]) / total if total > 0 else None

        freqs = [read_int(f) for f in self._freqs]
        freqs = [f for f in freqs if f]

        ua, uv = read_int(f"{SUPPLY}/BAT0/current_now"), read_int(f"{SUPPLY}/BAT0/voltage_now")
        status = read(f"{SUPPLY}/BAT0/status")
        bat_w = None
        if ua is not None and uv is not None:
            bat_w = ua * uv / 1e12
            if status == "Discharging":
                bat_w = -bat_w

        row = {
            "t": time.time(),
            "ac": int(any(read_int(p) == 1 for p in self._chargers)),
            "bat_status": status,
            "bat_w": bat_w,
            "mode": mode,
            "duty": duty if mode != "auto" else None,
            "rpm": self.rpm(),
            "power_w": power,
            "util": util,
            "freq_mhz": sum(freqs) / len(freqs) / 1000 if freqs else None,
            "pl1_w": self._limit(0),
            "pl2_w": self._limit(1),
            "no_turbo": read_int(f"{CPUS}/intel_pstate/no_turbo"),
            # PSI totals are µs of stall
            "psi_cpu": rate("psi_cpu", 1e6),
            "psi_mem": rate("psi_mem", 1e6),
            "psi_mem_full": rate("psi_mem_full", 1e6),
            "acpi_fan": read_int(os.path.join(self._acpi_fan, "cur_state")) if self._acpi_fan else None,
        }
        row.update(extra or {})
        for col, path in self._zones.items():
            v = read_int(path)
            row[col] = v / 1000.0 if v is not None else None
        return row


class SampleLog:
    """samples + events in SQLite. Rows are buffered and committed every
    FLUSH_SECONDS so the disk isn't touched every second. Rollback journal
    rather than WAL, so the learner can open it read-only as a user."""

    FLUSH_SECONDS = 30
    KEEP_DAYS = 180

    def __init__(self, path):
        os.makedirs(os.path.dirname(path), exist_ok=True)
        self._db = sqlite3.connect(path)
        self._db.execute("PRAGMA journal_mode=DELETE")
        cols = ", ".join(f"{n} {t}" for n, t in COLUMNS)
        self._db.execute(f"CREATE TABLE IF NOT EXISTS samples ({cols})")
        self._db.execute("CREATE INDEX IF NOT EXISTS samples_t ON samples(t)")
        self._db.execute("CREATE TABLE IF NOT EXISTS events (t REAL NOT NULL, kind TEXT, detail TEXT)")
        self._db.execute("CREATE TABLE IF NOT EXISTS meta (key TEXT PRIMARY KEY, value TEXT)")
        # Columns added by later versions of COLUMNS.
        have = {r[1] for r in self._db.execute("PRAGMA table_info(samples)")}
        for n, t in COLUMNS:
            if n not in have:
                self._db.execute(f"ALTER TABLE samples ADD COLUMN {n} {t.replace(' NOT NULL', '')}")
        self._db.execute("INSERT OR REPLACE INTO meta VALUES ('schema', ?)", (str(SCHEMA_VERSION),))
        self._db.commit()
        os.chmod(path, 0o644)
        self._rows = []
        self._last_flush = time.monotonic()
        self._insert = f"INSERT INTO samples ({', '.join(n for n, _ in COLUMNS)}) " \
                       f"VALUES ({', '.join('?' for _ in COLUMNS)})"
        self.prune()

    def add(self, row):
        self._rows.append(tuple(row.get(n) for n, _ in COLUMNS))
        if time.monotonic() - self._last_flush >= self.FLUSH_SECONDS:
            self.flush()

    def event(self, kind, detail=""):
        self._db.execute("INSERT INTO events VALUES (?, ?, ?)", (time.time(), kind, detail))
        self.flush()

    def flush(self):
        if self._rows:
            self._db.executemany(self._insert, self._rows)
            self._rows = []
        self._db.commit()
        self._last_flush = time.monotonic()

    def learn_seconds(self, ac):
        """Logged learning seconds per duty for this power source."""
        self.flush()
        return dict(self._db.execute(
            "SELECT duty, count(*) FROM samples WHERE mode = 'learn' AND ac = ? GROUP BY duty",
            (ac,)).fetchall())

    def prune(self):
        cutoff = time.time() - self.KEEP_DAYS * 86400
        self._db.execute("DELETE FROM samples WHERE t < ?", (cutoff,))
        self._db.execute("DELETE FROM events WHERE t < ?", (cutoff,))
        self._db.commit()

    def close(self):
        self.flush()
        self._db.close()
