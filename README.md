# tolino-hacks

Remote access, a book inbox and small HTML apps for Tolino and Kobo e-readers
with firmware 5 (Qt 6). Tested on a Tolino Shine Color (same hardware as the
Kobo Clara Colour) with firmware 5.18.279364.

<img src="docs/more-menu.png" width="300" alt="The More menu with the new entries Tolino Hacks, Apps and Example News"> <img src="docs/panel.png" width="300" alt="The Tolino Hacks panel">

It adds these entries to the **More** ("Mehr") menu:

- **Tolino Hacks**
  - **SSH in this WiFi**: SSH server for devices in the same network. The panel
    shows the address and password.
  - **Remote Access**: a tunnel to your own server, so you can log in from
    anywhere. Accepts SSH keys only and opens nothing to the local WiFi.
  - **Pull Inbox**: downloads books waiting on your server.
  - **Refresh Library**, **Reconnect WiFi**
  - **Save Backup**: one file with settings, WiFi networks, shop login and
    library, to use after a factory reset.
- **Apps**: HTML apps from `.adds/apps/<name>/index.html`.
- **Website apps**: a website as its own menu entry, laid out for e-paper, see
  [below](#website-apps).

### Staying awake and online

While SSH or Remote Access is ticked, WiFi stays on and the device does not go
into deep sleep. The power button and the sleep cover still show the sleep
screen and turn the light off, but the connection stays up behind it. If WiFi
drops, the device joins again by itself.

This uses more battery, so both turn themselves off:

- after 20 minutes (SSH) or 60 minutes (Remote Access) without a login; a
  charging device keeps Remote Access on
- when the battery reaches 15 % and the device is not charging

After that the device sleeps as usual. The panel shows why it was turned off.

## Install

1. Connect the device over USB and show hidden files.
2. Copy `update.tar` from the [latest release](../../releases/latest) into the
   hidden **`.kobo`** folder. It is ignored in the main folder.
3. Eject, then switch the device off and on. It restarts once more by itself.

Install again after every firmware update: it replaces the system partition.
Your settings are kept.

**If something goes wrong:** create an empty file `.adds/tolinom.disabled` over
USB to turn the menu off. If nickel crashes while starting, the menu is left
out automatically after three failed starts. `.adds/install.log` shows whether
the installer ran.

## Settings

`.adds/tolino-hacks.json` is created on the first start. An `.env` file from
older versions is taken over. Leave out whatever you do not need;
[config.example.json](config.example.json) shows everything.

| Setting | Meaning | Default |
| --- | --- | --- |
| `inbox.url`, `inbox.password` | Your inbox server | |
| `ssh.port` | Port in the local WiFi | 2222 |
| `ssh.password_login` | Allow the password shown in the panel | true |
| `ssh.authorized_keys` | Public keys that may log in, also through the tunnel | |
| `tunnel.host`, `tunnel.port`, `tunnel.user` | Your SSH server | port 22 |
| `tunnel.host_key` | Server's public key, `ssh-ed25519 AAAA...`. If empty, the first key seen is trusted | |
| `tunnel.remote_port` | Port on the server that leads to the device | 2223 |
| `tunnel.local_port` | Used on the device only | 2224 |
| `tunnel.key_file` | Key the device logs in with, created if missing | tolino_client_key |
| `ssh.autostart`, `tunnel.autostart` | Start when the device starts | false |
| `ssh.idle_minutes`, `tunnel.idle_minutes` | Turn off after this many minutes without a login, 0 = no limit | 20, 60 |

### Remote Access

Start it once, then add the device's public key, `.adds/tolino_client_key.pub`,
to `~/.ssh/authorized_keys` on the server. This line allows the tunnel and
nothing else:

```
restrict,port-forwarding,permitlisten="localhost:2223",permitopen="localhost:1",command="/bin/false" ssh-ed25519 AAAA... tolino
```

Put your own public key into `ssh.authorized_keys`. Then, on the server:

```
ssh -p 2223 root@localhost
```

There is no SFTP on the device. Copy files with
`ssh ... 'cat > /mnt/onboard/book.epub' < book.epub`.

### Inbox server

Any HTTPS server that checks the header `x-tolino-password` and offers:

| Request | Answer |
| --- | --- |
| `GET /inbox/list` | `{"files": [{"name": "a.epub", "md5": "..."}]}` |
| `GET /inbox/fetch/<name>` | the file |
| `DELETE /inbox/item/<name>` | removes it |

### Website apps

A website gets its own entry in the More menu and opens in the device's regular
browser. Put this into `.adds/apps/<name>/manifest.json` (up to four, `https`
only) and restart:

```json
{
  "name": "Example News",
  "url": "https://news.example.org/",
  "reader": {
    "hosts": ["news.example.org"],
    "article": "\\.html$",
    "sections": [["Politics", "/politics/"], ["Science", "/science/"]]
  }
}
```

With `reader`, pages are laid out as plain text to tap through, without
scrolling: tap the right or left side, or swipe. Lists have a bar for that at
the bottom. It only rearranges what the site delivers to you and stores nothing;
log in as usual in the browser. `article` is a pattern for article addresses.
Optional: `loginCookies` (names that mean "logged in"), `paywall`, `body`, `remove` (CSS selectors), `login` (address),
`lang`, `text` (labels). `window` next to `url` is `page` (default), `full` or
`popup`, depending on how the browser should open. `icon.png` next to the manifest is used in the menu.

## After a factory reset

Before: tap **Save Backup** and copy `.adds/tolino-restore.json` to your
computer. It contains WiFi passwords and your shop login, so keep it private.

After:

1. Bring the device back to the firmware version it had.
2. Copy `update.tar` **and** `tolino-restore.json` into `.kobo`.
3. Eject, switch off and on.

Settings and WiFi networks work on any firmware. The login and library belong
to one firmware version; on another one they wait until the versions match. The
shop may still ask you to sign in if the saved login has expired. Books are not
part of the backup.

## Development

```
make dropbear   # once: cross-compile Dropbear
make            # libtolinom.so and update.tar
make test
```

Needs `gcc-arm-linux-gnueabihf` and `g++-arm-linux-gnueabihf`, best from Ubuntu
22.04: its glibc matches the device. The tunnel tests also need
`TH_TEST_DROPBEAR`, see `tests/test_th.py`. Pushing a tag `vX.Y.Z` that matches
`VERSION` publishes a release.

| Path | Purpose |
| --- | --- |
| `src/` | `libtolinom.so`, preloaded into nickel: menu, panel, apps, staying awake |
| `device/th.py` | Everything else: settings, SSH, tunnel, inbox, backup |
| `driver.sh` | Installer, run by the firmware's updater |
| `third_party/NickelHook` | Function hooking |

Runtime logs: `/tmp/tolinom.log` and `/tmp/tolino-hacks/log.txt`.

### Notes on firmware 5

- `/etc/init.d/ota` runs `driver.sh` from `.kobo/update.tar` at boot. There is
  no signature check. `KoboRoot.tgz` does not work.
- `Ui_*` functions are weak symbols, which NickelHook has to be told to accept.
- Qt has no headers for this build, so functions are looked up by mangled name
  and `QString` is passed as `{d, ptr, size}`.
- Functions that return non-trivial objects, such as `QObject::connect()`, take
  a hidden first argument on ARM.
- `PowerManager::canSuspend()` announces the coming sleep, and WiFi is switched
  off in response. To stay online, block that call and not just `suspend()`.
- `LD_PRELOAD` must be cleared inside nickel, or every program it starts loads
  the hook library too.
- The device's Python lacks `gzip`, `unittest` and `sqlite3`; `zlib` and the
  `sqlite3` command exist.
- Text files on the user partition show up as books. Keep logs in `/tmp`.
- `touch /tmp/tolinom-sync-request` rescans the library.

Thanks to [KoboTolinoFindings](https://github.com/notmarek/KoboTolinoFindings)
and [NickelHook](https://github.com/pgaskin/NickelHook).
