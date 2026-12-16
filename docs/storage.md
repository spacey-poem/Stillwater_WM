# App storage: each app's own encrypted space

Each app gets its own space for its files. The space is an encrypted image that opens when you sign
in with your password. The system's own programs can see inside it (stillwater-app for that app, and
Files), while other apps can't.

| Part | Where | What it does |
|---|---|---|
| `stillwater-storaged` | `system/storage/storaged.cpp`, root, socket-activated | Keeps each person's storage key while they are signed in, and makes, opens, trims and closes the images |
| `pam_stillwater_storage.so` | `system/storage/pam_stillwater_storage.cpp` | Sends your password to the daemon when a session opens, and tells it when the session closes or the password changes |
| the key store | `system/storage/keystore.{hpp,cpp}` (libcrypto 3 or 4 and libargon2, opened at run time) | Wraps the storage key with Argon2id and AES-256-GCM, and derives each image's key from it |
| the client | `libs/plugins/plugins/storage_client.{hpp,cpp}` | Lets stillwater-app, Files and `stillwater-storage` ask the daemon |
| apps | folder id `"app"` in `files.wit` | The app's own storage. It is granted without asking and needs no `files` permission |
| Files | `tools/files-neo/app_storage.cpp` | Shows a "Protected" section: "Private" (Files' own space) and one entry per app |
| `stillwater-storage` | `system/storage/storage_cli.cpp` | `status`, `unlock`, `lock`, `rekey` and `list` from a terminal |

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
- **No password at sign-in** (autologin, a fingerprint): the session is counted but storage stays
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
- **Files** browses the space as `/proc/self/fd/<n>`.

What this protects:
- **At rest.** With you signed out, the machine off or the disk taken out, the images are ciphertext,
  and the key file needs your password.
- **Other people on the machine.** The images and key files are root's (0700), and their mounts are
  in the daemon's namespace.
- **Apps from each other.** A wasm app only ever reaches its own `"app"`. The host gives it no other
  space and no path.
- **Your own other programs, mostly.** `OPEN` and `LIST` answer only `stillwater-app` and
  `stillwater-files-neo` from `/usr/local/bin` or `/usr/bin` (more with `client /path` lines in
  `/etc/stillwater/storage.conf`). The program must be run without `LD_PRELOAD`. Once a program
  holds a folder it makes itself non-dumpable, so other processes of yours can't follow
  `/proc/<pid>/fd` or ptrace it. `STILLWATER_APP_DUMPABLE=1` keeps gdb working.

What it doesn't protect yet:
- A program running as you that is determined to get in. It could start `stillwater-app` with
  another app's id, or exploit one of the two trusted programs. Closing that gap takes per-app
  identities (a uid or a user namespace per app, Landlock), which come with apps becoming their own
  kind ("Apps as applications" below).
- The program check reads `/proc/<pid>/exe` when the request arrives, so a race on pid reuse is
  possible (SO_PEERPIDFD would close it).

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
| `OPEN <app id>` | the system's programs | `OK` plus the folder's descriptor |
| `CLOSE <app id>` | the system's programs | Unmounts that image |
| `LIST` | the system's programs | `OK <app id> ...` |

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
system/storage/install.sh            # the daemon, socket, CLI and PAM module ($PREFIX/lib/stillwater/pam/)
system/storage/install.sh --pam      # also unlock at sign-in (stillwater-system-setup pam on)
stillwater-system-setup pam on|off|status
```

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

Without the daemon, apps' `"app"` folder isn't granted, and Files shows no Protected section.

For tests and development, `STILLWATER_STORAGE_DIR=/some/dir` makes the client use plain folders,
`<dir>/<app id>`, instead of the daemon. These folders are **not encrypted**. The headless probe
(`scripts/probe/plugin_install.sh`) runs this way.

## Installing apps (groundwork)

`stillwater-app --install IMAGE [--move]` is the system's installer (`tools/app-host/installer.cpp`).
It is a window the host draws; none of the package's code runs. In order:

1. **The review.** The package's name, version, author and description; each permission it asks for,
   in words (`plugins::permTitle`/`permDetail`, shared with Settings); the folders it will ask you to
   pick; the websites it may reach; and its own encrypted storage.
2. **Install.** The image is copied, or moved with `--move` (what Files does from Downloads), into
   ~/Applications or ~/Plugins. The package is turned on with exactly what the review showed (the
   consent Settings would otherwise ask for), and its storage is made then.
3. **Open.** Starts its first app.

Files opens a `.swapp` or `.swplugin` that isn't installed this way. Still to come:
- a signature on the image and the publisher's identity on the review;
- permissions asked for after installation, shown as a difference on update;
- uninstall removing its storage, after asking;
- apps as their own kind, not plugin packages with an app part.
