"""Tests for device/th.py. Run: python3 -m unittest discover tests

The tunnel tests need a host build of Dropbear (TH_TEST_DROPBEAR=path to
dropbearmulti) and OpenSSH's sshd; they are skipped when either is missing.
"""
import contextlib
import hashlib
import http.server
import importlib.util
import io
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
import unittest
import urllib.parse

TH = os.path.join(os.path.dirname(__file__), "..", "device", "th.py")
DROPBEAR = os.environ.get("TH_TEST_DROPBEAR", "")
SSHD = shutil.which("sshd") or "/usr/sbin/sshd"


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


class Base(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = tmp.name
        self.env = {
            "TH_ONBOARD": self.root + "/onboard", "TH_ADDS": self.root + "/onboard/.adds",
            "TH_ETC": self.root + "/etc", "TH_RUN": self.root + "/run",
            "TH_HOME": self.root + "/home", "TH_IFACE": "lo",
            "TH_KEEPAWAKE": self.root + "/keepawake", "TH_CONNECT": self.root + "/connect", "TH_SYNC": self.root + "/sync",
            "TH_DROPBEAR": DROPBEAR, "TH_POWER": self.root + "/power",
        }
        for d in ("onboard/.adds", "etc", "run", "home"):
            os.makedirs(os.path.join(self.root, d))
        os.environ.update(self.env)
        spec = importlib.util.spec_from_file_location("th", TH)
        self.th = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(self.th)

    def config(self, **sections):
        with open(self.th.CONFIG, "w") as f:
            json.dump(sections, f)

    def run_th(self, *args):
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            self.th.main(["th.py", *args])
        return out.getvalue()


class ConfigTests(Base):
    def test_defaults_without_file(self):
        self.assertEqual(self.th.load_config(), self.th.DEFAULTS)

    def test_partial_config_keeps_defaults(self):
        self.config(tunnel={"host": "example.org"})
        cfg = self.th.load_config()
        self.assertEqual(cfg["tunnel"]["host"], "example.org")
        self.assertEqual(cfg["tunnel"]["remote_port"], 2223)

    def test_syntax_error_names_the_line(self):
        with open(self.th.CONFIG, "w") as f:
            f.write('{\n  "ssh": {"port": 22,}\n}')
        self.assertIn("error=tolino-hacks.json, line 2", self.run_th("status"))

    def test_wrong_values_are_rejected(self):
        for bad in ({"ssh": {"port": "2222"}}, {"ssh": {"port": 0}}, {"ssh": 5},
                    {"ssh": {"autostart": 1}}, {"tunnel": {"host": "-oProxyCommand=x"}},
                    {"tunnel": {"user": "a b"}}, {"inbox": {"url": "ftp://x"}},
                    {"ssh": {"port": 2224}}):
            self.config(**bad)
            with self.assertRaises(self.th.ConfigError, msg=bad):
                self.th.load_config()

    def test_bom_from_windows_editor(self):
        with open(self.th.CONFIG, "w", encoding="utf-8-sig") as f:
            f.write('{"ssh": {"port": 2200}}')
        self.assertEqual(self.th.load_config()["ssh"]["port"], 2200)

    def test_migration_from_env(self):
        with open(self.th.LEGACY_ENV, "w") as f:
            f.write("# c\nTUNNEL_USER=me\nTUNNEL_HOST='example.org'\nTUNNEL_PORT=2300\n"
                    "TUNNEL_MCP_URL=https://t.example.org/mcp\nMCP_CLIENT_SECRET=\"s$x\"\n")
        self.th.migrate()
        cfg = self.th.load_config()
        self.assertEqual(cfg["inbox"], {"url": "https://t.example.org", "password": "s$x"})
        self.assertEqual((cfg["tunnel"]["user"], cfg["tunnel"]["host"],
                          cfg["tunnel"]["remote_port"], cfg["tunnel"]["port"]),
                         ("me", "example.org", 2300, 22))

    def test_migration_never_overwrites(self):
        self.config(ssh={"port": 2200})
        with open(self.th.LEGACY_ENV, "w") as f:
            f.write("TUNNEL_HOST=example.org\n")
        self.th.migrate()
        self.assertEqual(self.th.load_config()["tunnel"]["host"], "")

    def test_example_config_is_valid(self):
        shutil.copy(os.path.join(os.path.dirname(TH), "..", "config.example.json"),
                    self.th.CONFIG)
        self.th.load_config()


class InboxTests(Base):
    def setUp(self):
        super().setUp()
        self.files = {}
        test = self

        class Handler(http.server.BaseHTTPRequestHandler):
            def reply(self, code, body=b""):
                self.send_response(code)
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            def do_GET(self):
                if self.headers.get("x-tolino-password") != "pw":
                    return self.reply(401)
                if self.path == "/inbox/list":
                    return self.reply(200, json.dumps({"files": [
                        {"name": n, "size": len(d), "md5": m}
                        for n, (d, m) in test.files.items()]}).encode())
                name = urllib.parse.unquote(self.path[len("/inbox/fetch/"):])
                self.reply(200, test.files[name][0])

            def do_DELETE(self):
                test.files.pop(urllib.parse.unquote(self.path[len("/inbox/item/"):]))
                self.reply(200)

            def log_message(self, *a):
                pass

        srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        threading.Thread(target=srv.serve_forever, daemon=True).start()
        self.addCleanup(srv.server_close)
        self.addCleanup(srv.shutdown)
        self.box = {"url": f"http://127.0.0.1:{srv.server_port}", "password": "pw"}
        self.config(inbox=self.box)

    def add(self, name, data=b"book", digest=None):
        self.files[name] = (data, digest or hashlib.md5(data).hexdigest())

    def local(self):
        return sorted(f for f in os.listdir(self.th.ONBOARD) if not f == ".adds")

    def test_pull_then_clear(self):
        self.add("Größe & co.pdf")
        self.assertIn("inbox=1", self.run_th("status"))
        self.assertEqual(self.run_th("inbox-pull"), "ok\nGröße & co.pdf\n")
        self.assertEqual(self.local(), ["Größe & co.pdf"])
        self.assertTrue(os.path.exists(self.th.SYNC_TRIGGER))
        self.assertIn("inbox=0", self.run_th("status"))
        self.assertIn("Größe & co.pdf", self.files)     # pulling never deletes
        self.assertEqual(self.run_th("inbox-clear"), "ok\n")
        self.assertEqual(self.files, {})

    def test_changed_file_is_replaced(self):
        self.add("a.pdf", b"old")
        self.run_th("inbox-pull")
        self.add("a.pdf", b"new")
        self.run_th("inbox-pull")
        with open(self.th.ONBOARD + "/a.pdf", "rb") as f:
            self.assertEqual(f.read(), b"new")

    def test_names_cannot_leave_the_folder(self):
        for n in ("../../etc/rc.local", ".kobo/update.tar", "/abs", "..", ".adds"):
            self.add(n)
        self.run_th("inbox-pull")
        self.assertEqual(sorted(os.listdir(self.root)),
                         ["etc", "home", "onboard", "run", "sync"])
        self.assertEqual(os.listdir(self.root + "/etc"), [])
        self.assertTrue(all(not n.startswith(".") for n in self.local()))

    def test_damaged_download_is_dropped(self):
        self.add("a.pdf", b"data", "0" * 32)
        self.assertEqual(self.run_th("inbox-pull"), "error\nFailed: a.pdf\n")
        self.assertEqual(self.local(), [])

    def test_messages(self):
        self.assertTrue(self.run_th("inbox-pull").startswith("empty"))
        self.config(inbox={**self.box, "password": "no"})
        self.assertIn("refused the inbox password", self.run_th("inbox-pull"))
        self.config()
        self.assertIn("No inbox server", self.run_th("inbox-pull"))


@unittest.skipUnless(shutil.which("sqlite3"), "needs the sqlite3 tool")
class BackupTests(Base):
    def put(self, rel, data):
        path = os.path.join(self.th.ONBOARD, rel)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "wb") as f:
            f.write(data)

    def get(self, rel):
        with open(os.path.join(self.th.ONBOARD, rel), "rb") as f:
            return f.read()

    def sql(self, cmd):
        return subprocess.run(["sqlite3", self.th.KOBO + "/KoboReader.sqlite", cmd],
                              capture_output=True, text=True, check=True).stdout.strip()

    def version(self, firmware="5.18.279364", serial="SN-T1"):
        self.put(".kobo/version", f"{serial},4.9.77,{firmware},4.9.77,4.9.77,0".encode())

    def setUp(self):
        super().setUp()
        self.version()
        self.put(".kobo/wpa_supplicant.conf", b'psk="secret"')
        self.put(".kobo/Kobo/Kobo eReader.conf", b"[x]")
        self.config(ssh={"port": 2200})
        self.sql("pragma journal_mode=wal; create table user(t); insert into user values('token');")

    def factory_reset(self, **version):
        saved = self.get(".adds/tolino-restore.json")
        shutil.rmtree(self.th.ONBOARD)
        os.makedirs(self.th.ADDS)
        self.version(**version)
        self.put(".kobo/wpa_supplicant.conf", b"empty")
        self.sql("pragma journal_mode=wal; create table user(t);")
        self.put(".kobo/tolino-restore.json", saved)

    def test_round_trip(self):
        self.assertTrue(self.run_th("backup").startswith("ok"))
        self.assertIn("backup_info=last saved", self.run_th("status"))
        self.factory_reset()
        self.run_th("boot")
        self.assertEqual(self.get(".kobo/wpa_supplicant.conf"), b'psk="secret"')
        self.assertEqual(self.th.load_config()["ssh"]["port"], 2200)
        self.assertEqual(self.sql("select t from user"), "token")
        # Used once: a later boot must not overwrite newer data.
        self.assertFalse(os.path.exists(self.th.KOBO + "/tolino-restore.json"))
        self.put(".kobo/wpa_supplicant.conf", b"new wifi")
        self.run_th("boot")
        self.assertEqual(self.get(".kobo/wpa_supplicant.conf"), b"new wifi")

    def test_login_waits_for_the_right_firmware(self):
        self.run_th("backup")
        self.factory_reset(firmware="5.13.241423")
        self.run_th("boot")
        self.assertEqual(self.get(".kobo/wpa_supplicant.conf"), b'psk="secret"')
        self.assertEqual(self.sql("select count(*) from user"), "0")
        self.assertIn("login not restored", self.run_th("status"))
        self.version()
        self.run_th("boot")
        self.assertEqual(self.sql("select t from user"), "token")
        self.assertIn("last saved", self.run_th("status"))

    def test_login_never_goes_to_another_device(self):
        self.run_th("backup")
        self.factory_reset(serial="SN-T2")
        self.run_th("boot")
        self.assertEqual(self.sql("select count(*) from user"), "0")

    def test_damaged_backup_changes_nothing(self):
        self.run_th("backup")
        self.factory_reset()
        raw = json.loads(self.get(".kobo/tolino-restore.json"))
        raw["files"][".kobo/KoboReader.sqlite"]["sha256"] = "0"
        self.put(".kobo/tolino-restore.json", json.dumps(raw).encode())
        self.run_th("boot")
        self.assertEqual(self.get(".kobo/wpa_supplicant.conf"), b"empty")
        self.assertTrue(os.path.exists(self.th.KOBO + "/tolino-restore.json.bad"))


@unittest.skipUnless(DROPBEAR and os.path.exists(SSHD), "needs Dropbear and sshd")
class ServiceTests(Base):
    """Real processes: th.py -> dbclient -> sshd -> back through the tunnel."""

    def setUp(self):
        super().setUp()
        d = self.root
        for n in ("srv_host", "srv_other", "login"):
            subprocess.run(["ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-f", f"{d}/{n}"],
                           check=True)
        self.port, self.remote, self.local_port, self.lan = (free_port() for _ in range(4))
        with open(d + "/login.pub") as f:
            self.login_pub = f.read()
        with open(d + "/srv_host.pub") as f:
            self.host_pub = f.read()
        self.tunnel = {"host": "127.0.0.1", "port": self.port,
                       "user": os.environ.get("USER") or "root",
                       "remote_port": self.remote, "local_port": self.local_port,
                       "host_key": self.host_pub}
        self.save()
        self.addCleanup(self.stop_all)

    def save(self, **tunnel):
        self.config(tunnel={**self.tunnel, **tunnel},
                    ssh={"port": self.lan, "authorized_keys": [self.login_pub],
                         "password_login": False})

    def stop_all(self):
        for s in ("tunnel", "ssh"):
            self.cli(s, "stop")

    def cli(self, *args):
        return subprocess.run([sys.executable, TH, *args], capture_output=True, text=True,
                              env={**os.environ, **self.env}).stdout

    def start_sshd(self, authorize=True):
        d = self.root
        cfg = self.th.load_config()
        self.th.tunnel_key(cfg)
        with open(self.th.ADDS + "/tolino_client_key.pub") as f:
            pub = f.read()
        with open(d + "/authorized", "w") as f:
            if authorize:
                f.write(f'restrict,port-forwarding,permitlisten="localhost:{self.remote}",'
                        f'permitopen="localhost:1",command="/bin/false" {pub}')
        with open(d + "/sshd_config", "w") as f:
            f.write(f"Port {self.port}\nListenAddress 127.0.0.1\nHostKey {d}/srv_host\n"
                    f"AuthorizedKeysFile {d}/authorized\nStrictModes no\nUsePAM no\n"
                    f"PasswordAuthentication no\nPidFile none\n")
        p = subprocess.Popen([SSHD, "-D", "-e", "-f", d + "/sshd_config"],
                             stderr=subprocess.DEVNULL)

        def stop():
            p.terminate()
            p.wait()
        self.addCleanup(stop)
        time.sleep(0.5)
        return stop

    def wait_state(self, text, seconds=25):
        end = time.time() + seconds
        while time.time() < end:
            if text in self.cli("status"):
                return
            time.sleep(0.5)
        self.fail(f"never saw {text!r}: {self.cli('status')}\n"
                  + open(self.th.RUN + "/log.txt").read())

    def test_tunnel_connects_and_stops_cleanly(self):
        self.start_sshd()
        self.assertEqual(self.cli("tunnel", "start"), "ok\n")
        self.wait_state("connected")
        self.assertTrue(os.path.exists(self.env["TH_KEEPAWAKE"]))
        with socket.create_connection(("127.0.0.1", self.remote), 5) as s:
            self.assertTrue(s.recv(20).startswith(b"SSH-2.0-dropbear"))
        self.cli("tunnel", "stop")
        self.assertIn("tunnel=0", self.cli("status"))
        self.assertFalse(os.path.exists(self.env["TH_KEEPAWAKE"]))
        self.assertEqual(self.th.server_processes(self.local_port), [])

    def test_tunnel_does_not_open_the_wifi_side(self):
        self.start_sshd()
        self.cli("tunnel", "start")
        self.wait_state("connected")
        with open("/proc/net/tcp") as f:
            listeners = [x.split()[1] for x in f.readlines()[1:] if x.split()[3] == "0A"]
        mine = [x for x in listeners if x.endswith(f":{self.local_port:04X}")]
        self.assertEqual(mine, [f"0100007F:{self.local_port:04X}"])

    def test_tunnel_reconnects(self):
        stop = self.start_sshd()
        self.cli("tunnel", "start")
        self.wait_state("connected")
        stop()
        subprocess.run(["pkill", "-f", f"{self.root}/sshd_config"])
        for p in self.sshd_children():
            os.kill(p, 15)
        self.wait_state("not reachable")
        self.start_sshd()
        self.wait_state("connected", 40)

    def sshd_children(self):
        out = subprocess.run(["ss", "-tnpH", "sport", "=", f":{self.port}"],
                             capture_output=True, text=True).stdout
        import re
        return [int(x) for x in re.findall(r"sshd[^,]*\",pid=(\d+)", out)]

    def test_wrong_host_key_is_refused(self):
        with open(self.root + "/srv_other.pub") as f:
            self.save(host_key=f.read())
        self.start_sshd()
        self.cli("tunnel", "start")
        self.wait_state("server key does not match")

    def test_unknown_client_key_is_reported(self):
        self.start_sshd(authorize=False)
        self.cli("tunnel", "start")
        self.wait_state("refused this Tolino's key")

    def test_ssh_and_tunnel_are_independent(self):
        self.start_sshd()
        self.cli("ssh", "start")
        self.cli("tunnel", "start")
        self.wait_state("connected")
        self.cli("ssh", "stop")
        s = self.cli("status")
        self.assertIn("ssh=0", s)
        self.assertIn("connected", s)
        self.assertTrue(os.path.exists(self.env["TH_KEEPAWAKE"]))

    def set_battery(self, level, status):
        os.makedirs(self.env["TH_POWER"] + "/bat", exist_ok=True)
        for name, value in (("capacity", level), ("status", status)):
            with open(f"{self.env['TH_POWER']}/bat/{name}", "w") as f:
                f.write(f"{value}\n")

    def test_low_battery_turns_the_tunnel_off(self):
        self.start_sshd()
        self.set_battery(12, "Charging")
        self.cli("tunnel", "start")
        self.wait_state("stays on while charging")
        self.wait_state("connected")
        self.set_battery(12, "Discharging")
        self.wait_state("tunnel_info=off, battery at 12%", 30)
        self.assertIn("tunnel=0", self.cli("status"))
        self.assertFalse(os.path.exists(self.env["TH_KEEPAWAKE"]))

    def test_start_without_server(self):
        self.save(host="")
        self.assertIn("Set tunnel.host", self.cli("tunnel", "start"))


if __name__ == "__main__":
    unittest.main()
