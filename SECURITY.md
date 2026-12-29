# Security Policy

## Reporting a vulnerability

Please report security issues privately. **Do not open a public issue for a
vulnerability.**

Email **hi@velyn.dev** with:

- a description of the issue and its impact,
- steps to reproduce (or a proof of concept),
- the app version (Settings > About shows it, or the release tag) and your Windows version.

You can expect an acknowledgement within a few days. Please give a reasonable
window to ship a fix before any public disclosure.

## Supported versions

Only the latest release on the [Releases](../../releases) page receives fixes.

## How your data is protected

- **Encrypted vault.** Every account secret (Steam password, refresh tokens,
  Steam Guard `shared_secret` / `identity_secret`, session data, per-account proxies)
  and the mailbox for email codes, with its password, live in `vault.bin`, encrypted with
  **AES-256-GCM**. The key is derived from your
  master password with **PBKDF2-HMAC-SHA256, 600,000 iterations**.
- **No recovery path.** The master password is never stored (unless you opt into
  the DPAPI cache below). If you lose it, the vault cannot be decrypted. There is
  no backdoor.
- **Local only.** The vaults, settings, and logs stay on your machine, under
  `%LOCALAPPDATA%\steam-account-manager` (in a `data` folder next to the executable in
  portable mode, or in the data folder you moved them to). Nothing is uploaded.
- **No telemetry.** The app talks to Steam for what you ask for or turn on (refreshing
  account data, signing in, confirmations, trades, CS2 data, the Steam time sync for
  codes, and the background checks you enable). Besides Steam it contacts GitHub for the
  release check at launch (off in Settings > About), for the new exe if you turned on
  [automatic updates](#automatic-updates), for the corrected translation file of the
  language you use (off in Settings > Appearance; English fetches none) and for the CS2 item names on
  `raw.githubusercontent.com` (SteamDatabase GameTracking-CS2 and ByMykel CSGO-API), and
  `api.ipify.org` when you press Test the proxy. Store prices come from the Steam store
  (`store.steampowered.com/api/appdetails` and `IStoreBrowseService/GetItems`), which get
  game ids and a region, no account. Find items reads each account's inventory from
  `steamcommunity.com/inventory` with that account's own web session, as the trade offers
  screen does. With a mailbox set up, the app connects to that mailbox's IMAP server.

## Automatic updates

Off unless you turn them on (Settings > About, or the question an update from an older version
asks once). Without them the app downloads no program: it tells you about a new release and you
get it yourself. With them:

- The release check at launch finds a newer release. Its `steam-account-manager.exe` is
  downloaded from this repository's releases over HTTPS and kept, hidden, next to the running
  exe as `<exe>.update`.
- It is used only if its SHA-256 is the one GitHub lists for that file and its version is the
  one of the release. The checksum is checked again right before the file is put in place.
- When you close the app, press **Restart now** or shut Windows down, the running exe is renamed
  to `<exe>.previous` and the new one takes its name. The new version then opens and deletes the
  old file. If the app is to stay closed, the new exe starts for a moment without a window only to
  delete it; after a shutdown it does so at your next sign-in, through a one-time entry in your
  user's `RunOnce` registry key.
- If the exe is on your desktop, the app asks Explorer to put the new one where the old one was.
- If a step fails, the old exe stays or comes back and the app tells you at the next start.

**What this does not protect against:** the exe is not signed. The checksum proves that you got
the file GitHub has, not who put it there. Someone who takes over this project's GitHub account
could publish a release that every app with automatic updates installs, with the rights the app
runs with, and that then sees your vault when you unlock it. If that risk is too high for you, leave
the option off and check each release yourself.

## What is not encrypted

Only `vault.bin` is encrypted. These files sit next to it as plain text, readable by
anyone with access to your Windows account or the data folder:

- **`settings.json`**, one for the app and one per vault. The vault's file holds the
  **Steam Web API key** and the **single proxy address, including its user name and
  password** when you enter them. The app's file holds a copy of that proxy address
  too, because the update check runs before a vault is open. Both also hold saved
  trade links and the rest of your settings.
- **`conf_audit.json`** and **`trade_audit.json`** in each vault's folder: the history
  of confirmation decisions and of sent trade offers, with account logins.
- **`notifications.json`** in each vault's folder: detected ban and cooldown changes.
- **`item_catalog.json`** in each vault's folder: the CS2 items each account held when Find
  items last checked its inventory, by the app's own account id (no login, no Steam ID).
- **`vaults\registry.json`**: vault names, colors and icon file names.
- **`store_prices.json`** in the data folder: store prices of the games in your libraries,
  by game id and store region, shared by every vault. It names no account; which games each
  account owns stays in the vault.

Use per-account proxies (stored in the vault) instead of the single proxy if the proxy
credentials must not sit in plain text.

## Trade-offs to understand

- **DPAPI auto-unlock.** Enabling "Open the vault without the password" caches the
  master password with Windows DPAPI so the vault opens without a prompt. This trades
  protection for convenience: anyone signed in as the same Windows user on that machine
  can then open the vault without knowing the master password. Leave it off if that is
  not acceptable. The background refresh at Windows logon turns it on, because it has
  to open the vault unattended.
- **Administrator elevation.** On by default, and can be turned off in
  Settings > General. Three things need it: the Windows-logon task, writing into a
  Steam folder your account has no write access to, and controlling a Steam that is
  itself running elevated. Everything else (sign-in, Steam Guard, confirmations,
  trades, the CS2 tools) works without it. Steam's own settings live under
  `HKEY_CURRENT_USER`, so no part of the login flow needs elevation.
- **Mailbox for email codes.** The vault holds the password of the mailbox you set up,
  so whoever opens the vault can read that mailbox too. Use an app password: the provider
  lets you revoke it on its own, and it opens nothing but the mailbox. The app connects
  over TLS on the port you set (993 by default), leaves the trust decision to Windows (the
  server's certificate chain and name are checked as for any Windows program, before the
  password is sent), opens the folder read only, and marks nothing read. The connection
  is direct: the account proxies do not apply to it.
- **Open in browser.** Each window gets a browser profile of its own under `cache\browser` in
  the data folder. It holds that account's Steam session (not its password or its long-lived
  login), protected only as the browser protects any profile. The app deletes the profile once
  the window is closed: at the next such window, when the app closes or when it starts. While
  the window is open, its browser accepts remote control from programs on this PC (a port on
  127.0.0.1); the app uses that to place the session.
- **Exports.** A bundle is encrypted like the vault (AES-256-GCM, PBKDF2-HMAC-SHA256 with
  600,000 iterations) under the passphrase you choose for it; a `.maFile` export uses SDA's
  own format. Anyone with the file and its passphrase gets what you included, so keep them
  apart. A bundle carries only accounts, never the vault's mailbox, and you choose which
  secrets go with them; the recovery code can remove the authenticator from the account.
- **Auto-approve.** With auto-approve on (Settings > Steam Guard), market listings
  and phone number changes, whichever you enable, are approved as soon as they are
  fetched, with no chance to check them. Trades are never approved automatically.
- **No code signing.** Release binaries are unsigned, so Windows SmartScreen warns
  on first run. Verify the SHA-256 published with each release if you want to
  confirm the download.
- **The tracer cleaner deletes permanently.** Nothing it removes is backed up and
  there is no undo, so the keep list in Settings > Cleaner is the only thing standing
  between an account and a wipe: anything not ticked there is signed out of this PC,
  and under Full Wipe loses its `userdata` folder (cloud saves, game settings, CS2
  configs, controller bindings, screenshots). It is off by default, every trigger is
  opt-in, and a run is only offered after Preview has listed exactly what it deletes.
  It only touches Steam's folders, Steam-related crash dumps under
  `%LOCALAPPDATA%\CrashDumps`, and `HKEY_CURRENT_USER`, never the vault.

This tool ships no cheats, scripts, or game modifications. The optional "launch CS2
with an external loader" method only runs a loader executable that you supply and
point it at; nothing of the sort is bundled or downloaded.
