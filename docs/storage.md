# App storage: each app's own encrypted space

Each app gets its own space for its files. The space is an encrypted image that opens when you sign
in with your password. The system's own programs can see inside it (stillwater-app for that app, and
Files), while other apps can't.

| Part | Where | What it does |
|---|---|---|
| `stillwater-storaged` | `system/storage/storaged.cpp`, root, socket-activated | Keeps each person's storage key while they are signed in, and makes, opens, trims and closes the images |
| `pam_stillwater_storage.so` | `system/storage/pam_stillwater_storage.cpp` | Sends your password to the daemon when a session opens, and tells it when the session closes or the password changes |
| the key store | `system/storage/keystore.{hpp,cpp}` (libcrypto 3 or 4 and libargon2, opened at run time) | Wraps the storage key with Argon2id and AES-256-GCM, and derives each image's key from it |
| `stillwater-storage-pass` | `system/storage/storage_pass.cpp`, setgid `stillwater-storage` | Starts stillwater-app or Files with the pass the daemon asks for |
| the client | `libs/plugins/plugins/storage_client.{hpp,cpp}` | Lets stillwater-app, Files and `stillwater-storage` ask the daemon |
| apps | folder id `"app"` in `files.wit` | The app's own storage. It is granted without asking and needs no `files` permission |
| Files | `tools/files-neo/app_storage.cpp` | Opens an app's space only to show that app's stack (docs/plugins.md "Stacks in Files"). Spaces aren't places: none is in the sidebar |
| `90-stillwater-storage.rules` | `system/storage`, udev | Keeps the images out of udisks (`UDISKS_IGNORE`), or Nautilus and file dialogs list them as volumes to mount |
| `stillwater-storage` | `system/storage/storage_cli.cpp` | `status`, `unlock`, `lock`, `rekey` and `forget-publisher` from a terminal |

## Why LUKS2 images

This machine's `/home` is on btrfs. btrfs has no fscrypt here: `FS_IOC_GET_ENCRYPTION_POLICY_EX`
returns ENOTTY on kernel 7.3. The cheapest encryption left is the kernel's dm-crypt:

- Each app has one sparse file, `/var/lib/stillwater-storage/<uid>/<app id>.img`, at most 8 GiB.
  Only what is written takes disk space, and ext4 trims what is freed when an image closes (FITRIM),
  so the space goes back to the disk.
- The images use LUKS2 with `aes-xts-plain64` and a 512-bit key, which runs on AES-NI.
- They open on a direct-I/O loop device, so each page is cached once, not twice. The daemon's
  folder has copy-on-write off (`chattr +C`), so writes land in place and direct I/O stays direct.
- dm-crypt runs with `--perf-no_read_workqueue --perf-no_write_workqueue`: the crypto runs inline,
  with no hand-off to a work queue.
- Inside is ext4, mounted `noatime,nosuid,nodev,noexec`.

The other options cost more:
- gocryptfs is FUSE: every call crosses into a user-space process.
- fscrypt would need the home on ext4 or f2fs.

## The keys

- **The storage key.** Each person has one storage key: 32 random bytes, made at the first sign-in
  with a password. On disk (`<state>/<uid>/key`) it exists only wrapped:
  - The wrapping key is Argon2id(password), with 64 MiB of memory, 2 passes and 4 lanes on 4 threads.
    That costs a few hundred milliseconds at sign-in.
  - The key is sealed with AES-256-GCM. The header and the uid are bound in as associated data, so
    a key file copied to another account doesn't open.
- **A wrong password** fails the GCM tag.
- **A new password** re-wraps the same storage key. The images never change.
- **Image keys** are derived from the storage key and never stored:
  HMAC-SHA512(storage key, "stillwater-storage app <id>").
- **While unlocked**, the storage key lives in the daemon's locked memory (mlocked and left out of
  core dumps). It is wiped at lock.

## Lifetime

- **Signing in.** You sign in with a password. The PAM module's auth step keeps the password, and
  the session-open step sends `SESSION-OPEN <uid>` with it. Session-open runs only after
  authentication succeeded, so the first time it is safe to make the key.
- **The first open.** An app first opens its storage with `OPEN <id>`. The daemon makes the image
  (sparse file, luksFormat, mkfs.ext4 with `root_owner` set to you), opens it, mounts it and returns
  the folder.
- **Signing out.** When your last session closes (`SESSION-CLOSE`), or when you run
  `stillwater-storage lock`, every image is trimmed, unmounted and closed (`--deferred` while
  something still holds one), and the key is wiped.
- **No password at sign-in** (autologin, a fingerprint, a face; `stillwater-system-setup signin-password on`
  makes the login screen ask for the password): the session is counted but storage stays
  locked. `stillwater-storage unlock` asks for the password, and an unlock prompt in the shell can
  be added later.
- **Daemon stops** (shutdown, `systemctl stop`): everything is closed. After a crash, the next start
  cleans up what was left: the mounts went with the old process's namespace, and leftover mappings
  are closed with `--deferred`.

## Who can reach a space

The daemon mounts the images inside its own mount namespace (`PrivateMounts=yes`). No path
anywhere on the system leads to one. The asking program gets the mounted folder as an open
descriptor (SCM_RIGHTS) and works beneath it:
- **stillwater-app** uses openat2 with `RESOLVE_BENEATH` for the folder id `"app"`, as it does for
  granted folders.
- **Files** reads the items of an app's stack as `/proc/self/fd/<n>/<path>`.

What this protects:
- **At rest.** With you signed out, the machine off or the disk taken out, the images are ciphertext,
  and the key file needs your password.
- **Other people on the machine.** The images and key files are root's (0700), and their mounts are
  in the daemon's namespace.
- **Apps from each other.** A wasm app only ever reaches its own `"app"`. The host gives it no other
  space and no path.
- **Your own other programs.** Only `stillwater-app` and Files get a folder, and a program can't pass
  for one of them (below). `system/storage/tests/identity.sh` tries every way round it that is known.
- **Another app under the same name.** A signed app's space stays with its publisher (below).

### How the daemon knows who asks

It used to look at `/proc/<pid>/exe` and refuse `LD_PRELOAD`. That proved little: a program could
connect, then become `stillwater-app` while its parent used the connection, or have the loader bring
its code into the real one (`LD_AUDIT`, or `LD_PRELOAD` wiped from the environment). Now a program
shows a **pass**:

1. `stillwater-app` and Files, when they start, exec `$PREFIX/libexec/stillwater/stillwater-storage-pass`
   (`system/storage/storage_pass.cpp`). It is set-group-ID `stillwater-storage`, a group with no
   members, so only a connection it makes carries that group (SO_PEERCRED). The kernel ignores the bit
   for a traced process, and the loader ignores `LD_*` for such a program.
2. The daemon answers `PASS app|files|interface|settings|agent` on such a connection only: an HMAC of the process (uid, pid,
   start time) and the role, under a secret of this boot (`/run/stillwater-storage/pass-key`). It is
   worth nothing to another process, and still good after the daemon restarts.
3. The pass program gives the group up, drops the environment variables that make a library load
   someone's code (the loader's, graphics and sound drivers' and modules' folders), and becomes the
   installed program at its fixed path, with the same pid and arguments.
4. That program's file has mode **711**: nobody but root can read it, so the kernel lets no other
   program of yours look into it from its first instruction on (no ptrace, no `/proc/<pid>/fd`, `mem`
   or `environ`). If the file can be read, no pass is asked for. To debug, use the build tree's
   programs with `STILLWATER_STORAGE_DIR`.

Without the service, or run from a build tree, both programs run as before, without storage.

### Saved values, and the interface

What a plugin saves with `storage.set` isn't in its image: each value is a file in `plugin-data/<id>/storage`, sealed with a key
of the plugin's own (`KV-KEY`; `crates/plugin-runtime/src/kv_crypto.rs`). Plugins' bars, widgets and popouts save values too, and
they run in the interface's process, so that one has a pass as well, for those keys and nothing else: no folder, no list of apps.

The interface's code comes to it from the core's side (`plugin/split/relay.cpp`), and any program can play the core. So
`stillwater-interface`, mode 711 as the other two, keeps its pass only if what it was given is, to the last byte, root's installed
`libstillwater-interface.so`, and then loads that file (`prove()` in `plugin/split/process.cpp`). It asks for a key as the plugin's
publisher, having checked the code it runs against the signature.

Without a key, and so unable to save: plugins in an interface that runs in the core (`interface=core`), one from a build tree
(tests use `STILLWATER_STORAGE_DIR`), and one started after an update replaced the program under a running session, until the next
sign-in.

### Sealed settings

What decides over the session's safety, or tells of the person, isn't in a file of theirs: any program they run could read or change that. The
daemon keeps it (`system/storage/settings.hpp`: the format, and the table of who may do what), each AES-256-GCM under a key made from the person's
storage key, in a folder of root's, `<state>/<uid>/settings`. So other programs can't read, change, delete or put back an old one.

| Setting | Reads | Writes |
|---|---|---|
| `agent` (was `agent.conf`): the web agent's model, its address, pictures, history | Settings, the agent, the interface (its card) | Settings |
| `agent-key`: the keys of the model's servers (were in the keyring) | the agent | the agent |
| `agent-history/...`: what the agent did and read | Settings | the agent adds, Settings deletes |
| `capture` (was `capture.conf`): the programs that may capture the screen at any time | the interface | the interface, after its card |

Two more programs have a pass for them, and for nothing else: `stillwater-settings` and `stillwater-web-agent`, mode 711 as the others. As their
`/proc/<pid>/exe` is closed to the interface then, the daemon says who they are (`EXE`).

- The old plain file comes in the first time there is no sealed one, and goes. One put there later counts for nothing.
- Locked (autologin, until `stillwater-storage unlock`): the agent doesn't start and says why, Settings says it too, nobody is on the capture list. Never the
  plain file instead, or defaults: they would send what the agent reads elsewhere.
- No service, one from before this (until the next start of the machine after an update), or `STILLWATER_STORAGE_DIR`: the plain files as they were.
- An interface without a pass (`interface=core`, a build tree's) has none of them.
- `libs/plugins/plugins/sealed_settings.*` is the asking side. A new one: a line in `kRules`, and `sealed::read`/`write` with the plain file it had.

What belongs here is what another program would gain something by. Left in plain files: looks, keys, window rules (a program of the person's can't do more by
them than it can already), `speech.conf` (any program can record the microphone itself), plugins' grants (`plugins.json`: files that many programs read, and a
package's own signature guards its space). What it doesn't stop: a program that works the Settings window itself, through the accessibility bus or as a remote control that was allowed.

### Whose package a space is

`stillwater-app` sends the key of the package's signature (docs/plugins.md "Signed packages") with
`OPEN` and `KV-KEY`, after checking the manifest and code against it; the checked code runs from sealed memory, not
from the unpacked copy in `~/.cache`. The daemon keeps the first key a space is opened with
(`<state>/<uid>/<app id>.publisher`, root's). From then on a package of that id signed by someone else,
or not signed, gets "this space belongs to another publisher's app of that name". The system's own
packages (root's files) count as signed by "system". To let another have it:
`sudo stillwater-storage forget-publisher <app id>`.

What it doesn't protect from:
- **An unsigned app's space** is open to any package of the same id a program of yours puts in place.
  Sign your apps.
- **A program that works the real ones from outside:** it can start Files or an app on a Wayland
  display of its own and press its buttons. Nothing in the two programs tells one display from another.
- **Your own configuration files** that a library reads to load modules (PipeWire's, for one), the
  programs on your `PATH` that Files starts on a file, and bugs in the two programs.
- **root.**

## The protocol

There is one request per connection on `/run/stillwater-storaged.sock`. The client writes the request
and then calls `shutdown(SHUT_WR)`. The first line is the verb; secrets go on the lines after it. The
daemon answers with one line, `OK ...` or `ERR <why>`, and an `OPEN` reply carries the folder's
descriptor.

| Request | Who | Answer |
|---|---|---|
| `SESSION-OPEN <uid>\n<password>` | root (PAM) | Counts a session and unlocks; the first one makes the key. Without a password the session is only counted |
| `SESSION-CLOSE <uid>` | root | Counts down; at zero, locks |
| `UNLOCK\n<password>` | you (root: `UNLOCK <uid>`) | Unlocks; never makes a key |
| `REKEY\n<old>\n<new>` | you, or PAM's chauthtok | Re-wraps the key for a new password |
| `LOCK` | you | Closes everything and forgets the key |
| `STATUS` | you | `OK unset\|locked\|unlocked <images open>` |
| `PASS app\|files\|interface\|settings\|agent` | `stillwater-storage-pass` (by its group) | `OK <pass>`, for the asking process |
| `CHECK-PASS <uid> <pid>\n<pass>` | root, and the network broker (docs/network.md) | `OK` and the role if that pass is that process's |
| `OPEN <app id>\n<pass>\n<key>` | a process with a pass | `OK` plus the folder's descriptor. `<key>`: who signed the app, "" nobody (role `app` only) |
| `SET-READ`, `SET-WRITE`, `SET-ADD`, `SET-DROP`, `SET-LIST <name>\n<pass>[\n<text>]` | as the table under "Sealed settings" says | `OK`, for a read `OK\n<text>` or `NONE` |
| `EXE <pid>` | anyone, for a process of their own | `OK <path>` if it is Settings or the web agent |
| `KV-KEY <app id>\n<pass>\n<key>\n<confined\|connected>` | a process with a pass | `OK <64 hex digits>`: the key of what that plugin saves. All the interface's pass is good for |
| `CLOSE <app id>\n<pass>` | a process with a pass | Unmounts that image |
| `LIST\n<pass>` | a process with a pass | `OK <app id> ...` |
| `FORGET-PUBLISHER <uid> <app id>` | root | The next signed package of that id may have the space |

## For apps (`files.wit`)

```
files.granted("app")        // some(true) while storage is open, none while locked or not set up
files.write("app", "library.db", 0, bytes, true)
files.list("app", "")       // and read, stat, remove, make-dir, rename: as for any folder
files.name("app")           // "App storage"
```

- `"app"` needs no permission and no manifest entry. A manifest that declares a folder named `app`
  gets a warning and that entry is ignored.
- When storage is locked, the calls fail with the reason ("locked: sign in with your password, or
  unlock"). The host asks the daemon again every 10 s, so an unlock takes effect without a restart.
- The music app's `app-storage` command does one round trip, as an example and for the probe.
- The key-value `storage` interface (`host.wit`) is not in the image yet. Its files stay in the
  plugin's config folder. Moving it in, with a migration, is a later step.

## Installing it

Building the system services needs OpenSSL 3's headers (openssl-devel / libssl-dev). At run time
the key store opens libcrypto (`libcrypto.so.4` or `.so.3`: AES-GCM, HMAC) and libargon2
(`libargon2.so.1`: Argon2id; cryptsetup needs it too, so it is everywhere). It also needs `cryptsetup`, `losetup` and `mkfs.ext4`, which are on Fedora already.

```
system/storage/test.sh               # as you; asks sudo. The daemon on its own folders: every step above
system/storage/tests/identity.sh     # podman, no root: who may open a space, and who tries to
system/storage/tests/setup.sh        # podman, no root: what turning it on leaves: PAM, restarts, `pam off`
system/storage/install.sh            # the daemon, socket, CLI and PAM module ($PREFIX/lib/stillwater/pam/), unlocked at sign-in
stillwater-system-setup pam on|off|status   # in $PREFIX/libexec/stillwater; off is kept by later installs
```

`./install.sh` does all this by itself whenever something of it changed (`system/services-current.sh`), so the apps and
the daemon are of the same version. The key is made the first time you sign in with your password after that. A running
daemon is restarted only while nobody has a key (it would lock everyone's storage): else the new one runs from the next
boot. Restart open Files windows and apps then.

`pam on` changes no other package's file:
- **Fedora, RHEL** (authselect): a custom profile, `custom/stillwater`, made from the current one with
  everything linked to it except `postlogin`, which gains the lines. gdm-password, login and passwd
  include postlogin after their password checks. `pam off` selects the previous profile again.
- **Debian, Ubuntu** (pam-auth-update): the profile `/usr/share/pam-configs/stillwater-storage` adds
  the lines to common-auth, -password and -session.
- **Elsewhere**: it prints the lines to add to the display manager's PAM file and to passwd.

The lines are `-auth optional`, `-session optional` and `-password optional`, with the module's full
path. The leading `-` means a missing module is skipped, and the module itself never returns a
failure, so a broken daemon can't stop a sign-in. The lines an earlier install appended straight into
gdm-password, passwd and myshell-switch are taken out the next time storage is turned on.

Without the daemon, apps' `"app"` folder isn't granted, and the items of apps' stacks show as not found.

For tests and development, `STILLWATER_STORAGE_DIR=/some/dir` makes the client use plain folders,
`<dir>/<app id>`, instead of the daemon. These folders are **not encrypted**. The headless probe
(`scripts/probe/plugin_install.sh`) runs this way.

## Installing apps (groundwork)

`stillwater-app --install IMAGE [--move]` is the system's installer (`tools/app-host/installer.cpp`).
It is a window the host draws; none of the package's code runs. In order:

1. **The review.** The package's name, version, author and description; whether it is signed, and a
   warning when nothing says that an update comes from the author of the installed one; each permission it asks for,
   in words (`plugins::permTitle`/`permDetail`, shared with Settings); the folders it will ask you to
   pick; the websites it may reach; and its own encrypted storage.
2. **Install.** The image is copied, or moved with `--move` (what Files does from Downloads), into
   ~/Applications or ~/Plugins. The package is turned on with exactly what the review showed (the
   consent Settings would otherwise ask for), and its storage is made then.
3. **Open.** Starts its first app.

Files opens a `.swapp` or `.swplugin` that isn't installed this way. Still to come:
- permissions asked for after installation, shown as a difference on update;
- uninstall removing its storage, after asking;
- apps as their own kind, not plugin packages with an app part.
