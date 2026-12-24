#!/usr/bin/env python3
"""tolino-hacks device helper.

Everything the menu does outside of nickel's UI goes through this file: SSH
over WiFi, the remote-access tunnel, the inbox and the WiFi reconnect. It only
uses the Python 3.10 standard library that ships with the firmware.

Settings: /mnt/onboard/.adds/tolino-hacks.json (see config.example.json).
Runtime state and logs live in /tmp, because nickel turns .txt files on the
user partition into books.
"""
import base64
import contextlib
import glob
import hashlib
import json
import os
import re
import secrets
import signal
import ssl
import subprocess
import sys
import time
import urllib.parse
import urllib.request
import zlib

ONBOARD = os.environ.get("TH_ONBOARD", "/mnt/onboard")
ADDS = os.environ.get("TH_ADDS", ONBOARD + "/.adds")
ETC = os.environ.get("TH_ETC", "/etc")
RUN = os.environ.get("TH_RUN", "/tmp/tolino-hacks")
HOME = os.environ.get("TH_HOME", "/home/root")
IFACE = os.environ.get("TH_IFACE", "wlan0")
DROPBEAR = os.environ.get("TH_DROPBEAR", ADDS + "/dropbearmulti")

CONFIG = ADDS + "/tolino-hacks.json"
LEGACY_ENV = ADDS + "/.env"
KEEPAWAKE = os.environ.get("TH_KEEPAWAKE", "/tmp/tolinom-keepawake")
CONNECT_TRIGGER = os.environ.get("TH_CONNECT", "/tmp/tolinom-connect-wifi")
SYNC_TRIGGER = os.environ.get("TH_SYNC", "/tmp/tolinom-sync-request")
WAKE_NAME = "tolino-hacks"
POWER = os.environ.get("TH_POWER", "/sys/class/power_supply")
LOW_BATTERY = 15

KOBO = ONBOARD + "/.kobo"
BACKUP = ADDS + "/tolino-restore.json"
LOGIN_PENDING = ADDS + "/restore-login-pending"

DEFAULTS = {
    "inbox": {"url": "", "password": ""},
    "ssh": {
        "port": 2222,
        "autostart": False,
        "idle_minutes": 20,
        "password_login": True,
        "authorized_keys": [],
    },
    "tunnel": {
        "host": "",
        "port": 22,
        "user": "",
        "host_key": "",
        "remote_port": 2223,
        "local_port": 2224,
        "key_file": "tolino_client_key",
        "autostart": False,
        "idle_minutes": 60,
    },
}


class ConfigError(Exception):
    pass


# --- small helpers -----------------------------------------------------------

def log(msg):
    os.makedirs(RUN, exist_ok=True)
    path = RUN + "/log.txt"
    with contextlib.suppress(OSError):
        if os.path.getsize(path) > 200_000:
            os.replace(path, path + ".1")
    with open(path, "a") as f:
        f.write(time.strftime("%Y-%m-%d %H:%M:%S ") + msg + "\n")


def write_atomic(path, data, mode=0o600):
    if isinstance(data, str):
        data = data.encode()
    tmp = path + ".tmp"
    with open(tmp, "wb") as f:
        f.write(data)
        f.flush()
        os.fsync(f.fileno())
    with contextlib.suppress(OSError):
        os.chmod(tmp, mode)
    os.replace(tmp, path)


def wifi_ip():
    try:
        out = subprocess.run(["ip", "-4", "addr", "show", IFACE],
                             capture_output=True, text=True, timeout=5).stdout
    except (OSError, subprocess.SubprocessError):
        return ""
    m = re.search(r"inet ([0-9.]+)", out)
    return m.group(1) if m else ""


# --- config ------------------------------------------------------------------

def parse_env(text):
    """Parse the KEY=value lines of the old .env file (no shell evaluation)."""
    out = {}
    for line in text.splitlines():
        m = re.match(r"\s*(?:export\s+)?([A-Za-z_]\w*)=(.*)$", line)
        if m:
            v = m.group(2).strip()
            if len(v) >= 2 and v[0] == v[-1] and v[0] in "\"'":
                v = v[1:-1]
            out[m.group(1)] = v
    return out


def config_from_env(env):
    cfg = {"inbox": {}, "tunnel": {}}
    url = env.get("INBOX_URL") or re.sub(r"/mcp/?$", "", env.get("TUNNEL_MCP_URL", ""))
    pw = (env.get("INBOX_PASSWORD") or env.get("UPLOAD_PASSWORD")
          or env.get("MCP_CLIENT_SECRET", ""))
    if url:
        cfg["inbox"]["url"] = url
    if pw:
        cfg["inbox"]["password"] = pw
    if env.get("TUNNEL_HOST") not in (None, "", "yourserver.com"):
        cfg["tunnel"]["host"] = env["TUNNEL_HOST"]
        cfg["tunnel"]["user"] = env.get("TUNNEL_USER", "")
        if env.get("TUNNEL_PORT", "").isdigit():
            cfg["tunnel"]["remote_port"] = int(env["TUNNEL_PORT"])
        if env.get("TUNNEL_KEY"):
            cfg["tunnel"]["key_file"] = env["TUNNEL_KEY"]
    return cfg


def merge(base, extra):
    """Overlay the user's settings on the defaults, checking the types."""
    out = {}
    for section, defaults in base.items():
        given = extra.get(section, {})
        if not isinstance(given, dict):
            raise ConfigError(f'"{section}" must be a group in braces')
        out[section] = dict(defaults)
        for key, value in given.items():
            if key not in defaults:
                continue            # tolerate comments and newer options
            want = type(defaults[key])
            if type(value) is not want:
                names = {bool: "true or false", int: "a number",
                         str: "text in quotes", list: "a list"}
                raise ConfigError(f'"{section}.{key}" must be {names[want]}')
            out[section][key] = value
    return out


def validate(cfg):
    for section, key in (("ssh", "port"), ("tunnel", "port"),
                         ("tunnel", "remote_port"), ("tunnel", "local_port")):
        if not 1 <= cfg[section][key] <= 65535:
            raise ConfigError(f'"{section}.{key}" must be between 1 and 65535')
    if cfg["ssh"]["port"] == cfg["tunnel"]["local_port"]:
        raise ConfigError('"ssh.port" and "tunnel.local_port" must differ')
    for key in ("host", "user"):
        v = cfg["tunnel"][key]
        if v and not re.fullmatch(r"[A-Za-z0-9_][A-Za-z0-9._-]*", v):
            raise ConfigError(f'"tunnel.{key}" has invalid characters')
    url = cfg["inbox"]["url"]
    if url and not url.startswith(("https://", "http://")):
        raise ConfigError('"inbox.url" must start with https://')
    if not all(isinstance(k, str) for k in cfg["ssh"]["authorized_keys"]):
        raise ConfigError('"ssh.authorized_keys" must be a list of texts')
    return cfg


def load_config():
    try:
        with open(CONFIG, encoding="utf-8-sig") as f:
            raw = json.load(f)
    except FileNotFoundError:
        raw = {}
    except json.JSONDecodeError as e:
        raise ConfigError(f"tolino-hacks.json, line {e.lineno}: {e.msg}") from None
    except UnicodeDecodeError:
        raise ConfigError("tolino-hacks.json is not UTF-8 text") from None
    if not isinstance(raw, dict):
        raise ConfigError("tolino-hacks.json must start with {")
    return validate(merge(DEFAULTS, raw))


def migrate():
    """Create the JSON config, carrying over an old .env. Never overwrites."""
    if os.path.exists(CONFIG):
        return
    old = {}
    with contextlib.suppress(OSError):
        with open(LEGACY_ENV, encoding="utf-8", errors="replace") as f:
            old = config_from_env(parse_env(f.read()))
    write_atomic(CONFIG, json.dumps(merge(DEFAULTS, old), indent=2) + "\n")
    log("created tolino-hacks.json" + (" from .env" if old else ""))


def adds_path(name):
    return name if os.path.isabs(name) else os.path.join(ADDS, name)


# --- processes ---------------------------------------------------------------

def pid_file(name):
    return f"{RUN}/{name}.pid"


def supervisor_pid(name):
    """PID of a running supervisor. Checks the command line, not just the PID."""
    try:
        with open(pid_file(name)) as f:
            pid = int(f.read())
        with open(f"/proc/{pid}/cmdline", "rb") as f:
            argv = f.read().split(b"\0")
    except (OSError, ValueError):
        return 0
    return pid if b"supervise" in argv and name.encode() in argv else 0


def server_processes(port):
    """Dropbear server processes (listener plus one per session) for a port."""
    found = []
    for pid in filter(str.isdigit, os.listdir("/proc")):
        try:
            with open(f"/proc/{pid}/cmdline", "rb") as f:
                argv = f.read().decode(errors="replace").split("\0")
        except OSError:
            continue
        if "dropbear" in argv[1:2] and "-p" in argv:
            spec = argv[argv.index("-p") + 1]
            if spec.rsplit(":", 1)[-1] == str(port):
                found.append(int(pid))
    return found


def start_supervisor(name):
    if supervisor_pid(name):
        return
    os.makedirs(RUN, exist_ok=True)
    # Drop LD_PRELOAD: the menu library must only ever load into nickel.
    env = {k: v for k, v in os.environ.items() if k != "LD_PRELOAD"}
    with open(RUN + "/log.txt", "ab") as out:
        p = subprocess.Popen([sys.executable, os.path.abspath(__file__), "supervise", name],
                             stdin=subprocess.DEVNULL, stdout=out, stderr=out,
                             start_new_session=True, env=env)
    write_atomic(pid_file(name), str(p.pid))


def stop_supervisor(name):
    pid = supervisor_pid(name)
    if not pid:
        return
    with contextlib.suppress(ProcessLookupError):
        os.kill(pid, signal.SIGTERM)
    for _ in range(50):
        if not supervisor_pid(name):
            return
        time.sleep(0.1)
    with contextlib.suppress(ProcessLookupError):
        os.kill(pid, signal.SIGKILL)


def set_state(name, text):
    write_atomic(f"{RUN}/{name}.state", text)


def get_state(name):
    try:
        with open(f"{RUN}/{name}.state") as f:
            return f.read().strip()
    except OSError:
        return ""


# --- staying awake -----------------------------------------------------------

def keep_awake():
    with open(KEEPAWAKE, "w"):
        pass
    with contextlib.suppress(OSError), open("/sys/power/wake_lock", "w") as f:
        f.write(WAKE_NAME)
    with contextlib.suppress(OSError, subprocess.SubprocessError):
        subprocess.run(["iw", "dev", IFACE, "set", "power_save", "off"],
                       capture_output=True, timeout=5)


def allow_sleep(leaving):
    """Release the wake lock unless the other service still needs it."""
    if any(supervisor_pid(n) for n in ("ssh", "tunnel") if n != leaving):
        return
    with contextlib.suppress(OSError):
        os.unlink(KEEPAWAKE)
    with contextlib.suppress(OSError), open("/sys/power/wake_unlock", "w") as f:
        f.write(WAKE_NAME)
    with contextlib.suppress(OSError, subprocess.SubprocessError):
        subprocess.run(["iw", "dev", IFACE, "set", "power_save", "on"],
                       capture_output=True, timeout=5)


# --- SSH server --------------------------------------------------------------

def ssh_password():
    """Random password, created once per installation. Not stored on FAT."""
    path = ETC + "/tolino-hacks/ssh_password"
    with contextlib.suppress(OSError):
        with open(path) as f:
            pw = f.read().strip()
        if pw:
            return pw
    alphabet = "abcdefghjkmnpqrstuvwxyz23456789"     # no 0/o, 1/l/i
    pw = "".join(secrets.choice(alphabet) for _ in range(10))
    os.makedirs(os.path.dirname(path), exist_ok=True)
    write_atomic(path, pw)
    return pw


def host_keys():
    keys = []
    for kind in ("rsa", "ed25519"):
        path = f"{ETC}/dropbear_{kind}_host_key"
        if not os.path.exists(path):
            subprocess.run([DROPBEAR, "dropbearkey", "-t", kind, "-f", path],
                           capture_output=True, timeout=120)
        if os.path.exists(path):
            keys += ["-r", path]
    return keys


def install_authorized_keys(cfg):
    lines = []
    with contextlib.suppress(OSError):
        with open(ADDS + "/authorized_keys", errors="replace") as f:
            lines = [x.strip() for x in f]
    lines += [k.strip() for k in cfg["ssh"]["authorized_keys"]]
    lines = list(dict.fromkeys(x for x in lines if x and not x.startswith("#")))
    os.makedirs(HOME + "/.ssh", mode=0o700, exist_ok=True)
    os.chmod(HOME + "/.ssh", 0o700)
    write_atomic(HOME + "/.ssh/authorized_keys", "".join(x + "\n" for x in lines))
    return len(lines)


def dropbear_command(cfg, name):
    # -F: stay in the foreground so the supervisor owns the process.
    cmd = [DROPBEAR, "dropbear", "-F", *host_keys(), "-P", f"{RUN}/dropbear-{name}.pid"]
    if name == "ssh":
        cmd += ["-p", str(cfg["ssh"]["port"])]
        if not cfg["ssh"]["password_login"]:
            cmd += ["-s"]
    else:
        # Remote access: only reachable through the tunnel, keys only.
        cmd += ["-p", f"127.0.0.1:{cfg['tunnel']['local_port']}", "-s"]
    return cmd


# --- tunnel ------------------------------------------------------------------

def tunnel_key(cfg):
    path = adds_path(cfg["tunnel"]["key_file"])
    if not os.path.exists(path):
        tmp = RUN + "/new_key"
        with contextlib.suppress(OSError):
            os.unlink(tmp)
        subprocess.run([DROPBEAR, "dropbearkey", "-t", "ed25519", "-f", tmp],
                       capture_output=True, timeout=60, check=True)
        with open(tmp, "rb") as f:
            write_atomic(path, f.read())
        os.unlink(tmp)
    out = subprocess.run([DROPBEAR, "dropbearkey", "-y", "-f", path],
                         capture_output=True, text=True, timeout=30).stdout
    m = re.search(r"^ssh-\S+ \S+", out, re.M)
    if m:
        # Next to the private key, so it can be copied to the server over USB.
        pub = m.group(0) + " tolino-hacks\n"
        with contextlib.suppress(OSError):
            with open(path + ".pub") as f:
                if f.read() == pub:
                    return path
        write_atomic(path + ".pub", pub)
    return path


def tunnel_command(cfg):
    t = cfg["tunnel"]
    cmd = [DROPBEAR, "dbclient", "-N", "-K", "30", "-i", tunnel_key(cfg),
           "-o", "ExitOnForwardFailure=yes", "-p", str(t["port"]),
           "-R", f"{t['remote_port']}:127.0.0.1:{t['local_port']}"]
    os.makedirs(HOME + "/.ssh", mode=0o700, exist_ok=True)
    known = HOME + "/.ssh/known_hosts"
    if t["host_key"]:
        # Pinned: anything but this key is refused.
        key = " ".join(t["host_key"].split()[:2])
        write_atomic(known, f"{t['host']} {key}\n")
    else:
        # First contact is trusted, later changes are refused.
        cmd += ["-y"]
    return cmd + [f"{t['user']}@{t['host']}"]


TUNNEL_ERRORS = (
    (r"No auth methods could be used|Permission denied", "server refused this Tolino's key"),
    (r"[Hh]ost key mismatch|not in the trusted hosts|didn't accept", "server key does not match"),
    (r"[Rr]emote TCP forward request failed", "port busy on server, retrying"),
    (r"resolv|Name or service|name resolution", "server name not found"),
    (r"timed out|[Tt]imeout", "no answer from server"),
    (r"refused|No route|unreachable", "server not reachable"),
)


def explain(stderr):
    for pattern, text in TUNNEL_ERRORS:
        if re.search(pattern, stderr):
            return text
    last = [x for x in stderr.strip().splitlines() if x.strip()]
    return last[-1][:80] if last else "connection lost"


# --- supervisor --------------------------------------------------------------

def battery():
    """Charge in percent and whether it is charging; (100, False) if unknown."""
    level, charging = 100, False
    for path in glob.glob(POWER + "/*/capacity"):
        with contextlib.suppress(OSError, ValueError):
            level = int(open(path).read())
            charging = open(os.path.dirname(path) + "/status").read().strip() in ("Charging", "Full")
    for path in glob.glob(POWER + "/*_ac/online"):      # plugged in but full
        with contextlib.suppress(OSError):
            charging = charging or open(path).read().strip() == "1"
    return level, charging


class Stop(Exception):
    pass


def supervise(name):
    """Run one service until it is stopped or has been idle for too long."""
    def on_term(*_):
        raise Stop
    signal.signal(signal.SIGTERM, on_term)
    write_atomic(pid_file(name), str(os.getpid()))
    cfg = load_config()
    section = cfg[name]
    port = section["port"] if name == "ssh" else section["local_port"]
    server = client = errlog = None
    connected_at = retry_at = 0.0
    delay = 5
    last_used = time.monotonic()
    next_scan = 0.0
    offline = 0
    reason_off = ""
    try:
        keep_awake()
        keys = install_authorized_keys(cfg)
        if name == "ssh" and section["password_login"]:
            subprocess.run(["chpasswd"], input=f"root:{ssh_password()}\n",
                           text=True, capture_output=True, timeout=20)
        if name == "tunnel" and not keys:
            log("tunnel: no authorized keys, nobody could log in")
        set_state(name, "connecting" if name == "tunnel" else "on")
        while True:
            now = time.monotonic()
            if server is None or server.poll() is not None:
                if server is not None:
                    log(f"{name}: server exited with {server.returncode}, restarting")
                    time.sleep(2)
                server = subprocess.Popen(dropbear_command(cfg, name),
                                          stdin=subprocess.DEVNULL)
            if name == "tunnel":
                if client is not None and client.poll() is not None:
                    errlog.seek(0)
                    text = errlog.read().decode(errors="replace")
                    errlog.close()
                    client = None
                    reason = explain(text)
                    log(f"tunnel: {reason} ({text.strip()[-200:]!r})")
                    set_state(name, reason)
                    delay = 5 if connected_at else min(delay * 2, 60)
                    connected_at = 0.0
                    retry_at = now + delay
                if client is None and now >= retry_at:
                    if wifi_ip():
                        offline = 0
                        errlog = open(RUN + "/dbclient.err", "w+b")
                        client = subprocess.Popen(tunnel_command(cfg), stderr=errlog,
                                                  stdin=subprocess.DEVNULL,
                                                  stdout=subprocess.DEVNULL,
                                                  env={**os.environ, "HOME": HOME})
                        started = now
                    else:
                        # Nickel does not rejoin by itself.
                        offline += 1
                        if offline % 6 == 1:
                            rejoin_wifi()
                        set_state(name, "waiting for WiFi")
                        retry_at = now + 5
                # dbclient has no "ready" signal. With ExitOnForwardFailure it
                # quits quickly on any problem, so surviving means connected.
                if client is not None and not connected_at and now - started > 6:
                    if server_reached(client.pid, section["port"]):
                        connected_at = now
                        last_used = now
                        set_state(name, "connected")
            if now >= next_scan:        # reads all of /proc, so not every round
                next_scan = now + 15
                if len(server_processes(port)) > 1:
                    last_used = now
                if client is not None and not wifi_ip():
                    client.terminate()      # do not wait for its own timeout
                # Staying awake costs nothing while charging. Only for the
                # tunnel: it takes keys, SSH may accept a password.
                level, charging = battery()
                if charging and name == "tunnel":
                    last_used = now
                if level <= LOW_BATTERY and not charging:
                    reason_off = f"off, battery at {level}%"
            idle = section["idle_minutes"]
            if idle > 0 and now - last_used > idle * 60:
                reason_off = f"off, not used for {idle} min"
            if reason_off:
                log(f"{name}: {reason_off}")
                break
            keep_awake_refresh(now)
            time.sleep(2)
    except Stop:
        pass
    finally:
        signal.signal(signal.SIGTERM, signal.SIG_IGN)
        for p in (client, server):
            if p is not None and p.poll() is None:
                p.terminate()
                with contextlib.suppress(subprocess.TimeoutExpired):
                    p.wait(5)
        # Sessions are separate processes; stopping the service ends them too.
        for pid in server_processes(port):
            with contextlib.suppress(OSError):
                os.kill(pid, signal.SIGTERM)
        set_state(name, reason_off)      # shown in the menu
        with contextlib.suppress(OSError):
            os.unlink(pid_file(name))
        allow_sleep(name)
        log(f"{name}: stopped")


_last_awake = 0.0


def keep_awake_refresh(now):
    global _last_awake
    if now - _last_awake > 20:
        _last_awake = now
        keep_awake()


def server_reached(pid, port):
    """True if the process holds an established TCP connection to that port."""
    try:
        inodes = set()
        for fd in os.listdir(f"/proc/{pid}/fd"):
            with contextlib.suppress(OSError):
                m = re.match(r"socket:\[(\d+)\]", os.readlink(f"/proc/{pid}/fd/{fd}"))
                if m:
                    inodes.add(m.group(1))
        for table in ("tcp", "tcp6"):
            with contextlib.suppress(OSError), open(f"/proc/{pid}/net/{table}") as f:
                for line in f.readlines()[1:]:
                    c = line.split()
                    if (c[3] == "01" and c[9] in inodes
                            and int(c[2].rsplit(":", 1)[1], 16) == port):
                        return True
    except OSError:
        pass
    return False


# --- inbox -------------------------------------------------------------------

def inbox_request(cfg, path, method="GET", timeout=30):
    box = cfg["inbox"]
    req = urllib.request.Request(box["url"].rstrip("/") + path, method=method,
                                 headers={"x-tolino-password": box["password"]})
    return urllib.request.urlopen(req, context=ssl.create_default_context(),
                                  timeout=timeout)


def md5(path):
    h = hashlib.md5()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 16), b""):
            h.update(chunk)
    return h.hexdigest()


def safe_name(name):
    """Local file name for an inbox item. Never leaves the book folder."""
    name = re.sub(r'[\x00-\x1f<>:"/\\|?*]', "_", name).strip().lstrip(".").rstrip(". ")
    if len(name.encode()) > 200:
        stem, ext = os.path.splitext(name)
        name = stem.encode()[:200 - len(ext.encode())].decode(errors="ignore") + ext
    return name


def inbox_items(cfg, timeout=30):
    """(new, already here): each item is {"name", "md5", "local"}."""
    with inbox_request(cfg, "/inbox/list", timeout=timeout) as r:
        files = json.load(r).get("files", [])
    new, present = [], []
    for f in files:
        local = safe_name(str(f.get("name", "")))
        if not local:
            continue
        item = {"name": f["name"], "md5": f.get("md5", ""), "local": local}
        path = os.path.join(ONBOARD, local)
        same = item["md5"] and os.path.isfile(path) and md5(path) == item["md5"]
        (present if same else new).append(item)
    return new, present


def inbox_error(e):
    code = getattr(e, "code", None)
    if code in (401, 403):
        return "The server refused the inbox password."
    if code:
        return f"The server answered with error {code}."
    if not wifi_ip():
        return "No WiFi connection."
    return "The inbox server could not be reached."


def inbox_pull(cfg):
    """Prints 'ok', 'empty' or 'error' and then the text for the dialog."""
    pulled_file = RUN + "/pulled.json"
    with contextlib.suppress(OSError):
        os.unlink(pulled_file)
    if not cfg["inbox"]["url"] or not cfg["inbox"]["password"]:
        print("error\nNo inbox server is set in .adds/tolino-hacks.json.")
        return
    try:
        new, present = inbox_items(cfg)
    except Exception as e:                      # network, TLS, HTTP, bad JSON
        log(f"inbox: list failed: {e!r}")
        print("error\n" + inbox_error(e))
        return
    done, failed = [], []
    for item in new:
        path = os.path.join(ONBOARD, item["local"])
        part = os.path.join(ONBOARD, ".th-download")
        try:
            with inbox_request(cfg, "/inbox/fetch/" + urllib.parse.quote(item["name"], safe=""),
                               timeout=60) as r, open(part, "wb") as f:
                for chunk in iter(lambda: r.read(1 << 16), b""):
                    f.write(chunk)
                f.flush()
                os.fsync(f.fileno())
            if item["md5"] and md5(part) != item["md5"]:
                raise OSError("checksum mismatch")
            os.replace(part, path)
            done.append(item)
        except Exception as e:
            log(f"inbox: {item['name']!r} failed: {e!r}")
            failed.append(item)
            with contextlib.suppress(OSError):
                os.unlink(part)
    if done or present:
        write_atomic(pulled_file, json.dumps([i["name"] for i in done + present]))
    if done:
        open(SYNC_TRIGGER, "w").close()
    if not done and not failed:
        print("empty\n" + ("Everything in the inbox is already on this device."
                           if present else "The inbox is empty."))
        return
    print("ok" if done else "error")
    for item in done[:12]:
        print(item["local"])
    if len(done) > 12:
        print(f"... and {len(done) - 12} more")
    for item in failed[:5]:
        print("Failed: " + item["local"])


def inbox_clear(cfg):
    """Delete the files of the last pull from the server."""
    path = RUN + "/pulled.json"
    with open(path) as f:
        names = json.load(f)
    failed = 0
    for name in names:
        try:
            inbox_request(cfg, "/inbox/item/" + urllib.parse.quote(name, safe=""),
                          method="DELETE", timeout=15).close()
        except Exception as e:
            log(f"inbox: delete {name!r} failed: {e!r}")
            failed += 1
    os.unlink(path)
    if failed:
        print(f"error\n{failed} file(s) could not be deleted from the server.")
    else:
        print("ok")


# --- WiFi --------------------------------------------------------------------

def rejoin_wifi():
    """Back to a known network after nickel has dropped the connection."""
    def wpa(*args):
        try:
            return subprocess.run(["wpa_cli", "-i", IFACE, *args], capture_output=True,
                                  text=True, timeout=10).stdout
        except (OSError, subprocess.SubprocessError):
            return ""
    m = re.search(r"^wpa_state=(\S+)", wpa("status"), re.M)
    if m:
        log(f"wifi: offline ({m.group(1)}), rejoining")
        wpa("reconnect")
    else:
        # The radio is off: only nickel can start it properly.
        log("wifi: off, asking nickel to connect")
        open(CONNECT_TRIGGER, "w").close()


def wifi_reconnect():
    def run(*cmd):
        with contextlib.suppress(OSError, subprocess.SubprocessError):
            subprocess.run(cmd, capture_output=True, timeout=30)
    run("wpa_cli", "-i", IFACE, "reassociate")
    time.sleep(3)
    if not wifi_ip():
        run("ifconfig", IFACE, "down")
        time.sleep(1)
        run("ifconfig", IFACE, "up")
        run("wpa_cli", "-i", IFACE, "reconnect")
        time.sleep(2)
        run("udhcpc", "-q", "-n", "-i", IFACE)
    log("wifi: reconnect finished, ip=" + (wifi_ip() or "none"))


# --- backup and restore ------------------------------------------------------
#
# A factory reset wipes the user partition. The backup is one JSON file with
# everything needed afterwards. It contains WiFi passwords and the shop login.

# Safe to restore on any firmware.
BACKUP_SETTINGS = (".adds/tolino-hacks.json", ".adds/tolino_client_key",
                   ".adds/tolino_client_key.pub", ".adds/authorized_keys",
                   ".kobo/wpa_supplicant.conf")
# Account, library and reading progress. The database layout belongs to one
# firmware version, so these only go back onto that same version.
# (BookReader.sqlite is encrypted and cannot be copied while nickel runs.)
BACKUP_LOGIN = (".kobo/device.salt.conf", ".kobo/affiliate.conf",
                ".kobo/Kobo/Kobo eReader.conf",
                ".kobo/KoboReader.sqlite")


def device_info():
    """(hash of the serial number, firmware version)"""
    try:
        with open(KOBO + "/version") as f:
            parts = f.read().strip().split(",")
        return hashlib.sha256(parts[0].encode()).hexdigest()[:16], parts[2]
    except (OSError, IndexError):
        return "", ""


def sqlite_check(path):
    r = subprocess.run(["sqlite3", path, "pragma quick_check;"],
                       capture_output=True, text=True, timeout=120)
    return r.returncode == 0 and r.stdout.strip() == "ok"


def backup():
    device, firmware = device_info()
    if not firmware:
        raise OSError("cannot read .kobo/version")
    files = {}
    for rel in BACKUP_SETTINGS + BACKUP_LOGIN:
        path = os.path.join(ONBOARD, rel)
        if not os.path.exists(path):
            continue
        if rel.endswith(".sqlite"):
            # Nickel has the database open; sqlite makes a consistent copy.
            copy = RUN + "/backup.sqlite"
            with contextlib.suppress(OSError):
                os.unlink(copy)
            subprocess.run(["sqlite3", path, f".backup '{copy}'"],
                           check=True, capture_output=True, timeout=120)
            if not sqlite_check(copy):
                raise OSError(f"copy of {rel} is damaged")
            with open(copy, "rb") as f:
                data = f.read()
            os.unlink(copy)
        else:
            with open(path, "rb") as f:
                data = f.read()
        files[rel] = {"sha256": hashlib.sha256(data).hexdigest(),
                      "zlib": base64.b64encode(zlib.compress(data)).decode()}
    write_atomic(BACKUP, json.dumps({
        "about": "tolino-hacks backup. Contains passwords: keep it private.",
        "format": 1, "created": time.strftime("%Y-%m-%d %H:%M:%S"),
        "device": device, "firmware": firmware, "files": files}, indent=1) + "\n")
    log(f"backup: saved {len(files)} files")
    print("ok\nBackup saved. Connect the Tolino to a computer and copy this file"
          " somewhere safe:\n.adds/tolino-restore.json\n"
          "It contains your WiFi passwords and shop login.")


def unpack(entry):
    data = zlib.decompress(base64.b64decode(entry["zlib"]))
    if hashlib.sha256(data).hexdigest() != entry["sha256"]:
        raise ValueError("backup file is damaged")
    return data


def put_back(contents):
    for rel, data in contents.items():
        path = os.path.join(ONBOARD, rel)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        if rel.endswith(".sqlite"):
            # A leftover journal would be replayed into the restored database.
            for suffix in ("-wal", "-shm", "-journal"):
                with contextlib.suppress(OSError):
                    os.unlink(path + suffix)
            with contextlib.suppress(OSError):
                os.replace(path, path + ".before-restore")
        write_atomic(path, data)


def restore():
    """Runs at boot, before nickel starts and opens its database."""
    source = None
    for path in (KOBO + "/tolino-restore.json", ONBOARD + "/tolino-restore.json"):
        if os.path.exists(path):
            source = path
            break
    if source is None and not os.path.exists(LOGIN_PENDING):
        return
    device, firmware = device_info()
    try:
        with open(source or BACKUP, encoding="utf-8-sig") as f:
            saved = json.load(f)
        if saved["format"] != 1:
            raise ValueError("unknown backup format")
        # Unpack and check everything first: restore all of a group or nothing.
        settings, login = ({rel: unpack(saved["files"][rel])
                            for rel in group if rel in saved["files"]}
                           for group in (BACKUP_SETTINGS, BACKUP_LOGIN))
    except (OSError, ValueError, KeyError, TypeError, zlib.error) as e:
        log(f"restore: not usable: {e!r}")
        if source:
            os.replace(source, source + ".bad")
        else:
            os.unlink(LOGIN_PENDING)
        return
    if source:
        put_back(settings)
        log(f"restore: {len(settings)} settings files")
    if saved["device"] == device and saved["firmware"] == firmware:
        put_back(login)
        with contextlib.suppress(OSError):
            os.unlink(LOGIN_PENDING)
        log(f"restore: {len(login)} account files")
    elif saved["device"] == device:
        # Retried at every boot until the firmware matches.
        write_atomic(LOGIN_PENDING, saved["firmware"] + "\n")
        log(f"restore: account waits for firmware {saved['firmware']} (now {firmware})")
    else:
        log("restore: backup is from another device, account skipped")
    if source:
        os.replace(source, BACKUP)


# --- status for the menu -----------------------------------------------------

def time_limit(section, name):
    if section["idle_minutes"] <= 0:
        return ""
    if name == "tunnel" and battery()[1]:
        return "|stays on while charging"
    return f"|turns off after {section['idle_minutes']} min without login"


def status():
    """key=value lines for the menu; '|' marks a line break in a label."""
    out = {"ssh": 0, "tunnel": 0, "ssh_info": "off", "tunnel_info": "off",
           "inbox": 0, "error": "", "backup_info": "never saved"}
    for name in ("ssh", "tunnel"):
        if get_state(name).startswith("off"):       # it says why
            out[name + "_info"] = get_state(name)
    with contextlib.suppress(OSError):
        saved = time.localtime(os.path.getmtime(BACKUP))
        out["backup_info"] = "last saved " + time.strftime("%d.%m.%Y %H:%M", saved)
    if os.path.exists(LOGIN_PENDING):
        out["backup_info"] = "login not restored: other firmware version"
    try:
        cfg = load_config()
    except ConfigError as e:
        out["error"] = str(e)
        return out
    ip = wifi_ip()
    if supervisor_pid("ssh"):
        out["ssh"] = 1
        info = f"ssh -p {cfg['ssh']['port']} root@{ip}" if ip else "on, waiting for WiFi"
        if cfg["ssh"]["password_login"] and ip:
            info += f"|Password: {ssh_password()}"
        info += time_limit(cfg["ssh"], "ssh")
        out["ssh_info"] = info
    t = cfg["tunnel"]
    if supervisor_pid("tunnel"):
        out["tunnel"] = 1
        out["tunnel_info"] = f"{t['host']}, port {t['remote_port']}|{get_state('tunnel') or 'starting'}"
        out["tunnel_info"] += time_limit(t, "tunnel")
    elif not t["host"] or not t["user"]:
        out["tunnel_info"] = "no server set in tolino-hacks.json"
    if ip and cfg["inbox"]["url"] and cfg["inbox"]["password"]:
        with contextlib.suppress(Exception):
            out["inbox"] = len(inbox_items(cfg, timeout=3)[0])
    return out


# --- command line ------------------------------------------------------------

def service(name, action):
    if action == "stop":
        stop_supervisor(name)
        print("ok")
        return
    cfg = load_config()
    if name == "tunnel" and not (cfg["tunnel"]["host"] and cfg["tunnel"]["user"]):
        print("error\nSet tunnel.host and tunnel.user in .adds/tolino-hacks.json first.")
        return
    start_supervisor(name)
    time.sleep(1)
    print("ok")


def boot():
    try:
        restore()
    except Exception as e:      # never let a bad backup block the start
        log(f"restore: {e!r}")
    migrate()
    cfg = load_config()
    for name in ("ssh", "tunnel"):
        if cfg[name]["autostart"]:
            if name == "tunnel" and not cfg["tunnel"]["host"]:
                continue
            start_supervisor(name)


def main(argv):
    os.umask(0o077)
    os.makedirs(RUN, exist_ok=True)
    cmd = argv[1] if len(argv) > 1 else ""
    try:
        if cmd == "status":
            for k, v in status().items():
                print(f"{k}={v}")
        elif cmd in ("ssh", "tunnel") and argv[2:3] in (["start"], ["stop"]):
            service(cmd, argv[2])
        elif cmd == "supervise" and argv[2:3] in (["ssh"], ["tunnel"]):
            supervise(argv[2])
        elif cmd == "inbox-pull":
            inbox_pull(load_config())
        elif cmd == "inbox-clear":
            inbox_clear(load_config())
        elif cmd == "wifi-reconnect":
            wifi_reconnect()
        elif cmd == "backup":
            backup()
        elif cmd == "boot":
            boot()
        elif cmd == "check-config":
            load_config()
            print("ok")
        else:
            print("usage: th.py status | ssh start|stop | tunnel start|stop | inbox-pull |"
                  " inbox-clear | wifi-reconnect | backup | check-config", file=sys.stderr)
            return 2
    except ConfigError as e:
        print(f"error\n{e}")
        return 1
    except Exception as e:
        log(f"{cmd}: {e!r}")
        print("error\nSomething went wrong. Details are in /tmp/tolino-hacks/log.txt.")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
