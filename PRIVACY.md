# Privacy

emuGBDS runs on your PC. It has no accounts, no ads and no telemetry, and it installs no background service. Nobody
gets usage statistics, crash reports or a list of your games. Playing never needs the internet.

This page describes version 0.6.0.

## When it goes online

Only for updates, and only to GitHub:

| When | What happens |
| --- | --- |
| On the start page, once a day unless you choose otherwise | It asks GitHub whether there is a new version. |
| You choose **Check Now** | The same, right away. |
| You choose **Download & Restart**, or turned on automatic downloads (off at first) | It downloads the new version. |
| You choose **Release Notes** | Your browser opens the page on GitHub. The browser's own rules apply from there. |

It never starts a check during a game. Builds without update keys cannot check at all.

GitHub can see your **IP address**, the time and which file was requested over HTTPS. The request names the program ("emuGBDS"). It carries no cookies, no account, no ID, and nothing about your
games, settings or PC. While connecting, Windows may look up GitHub's address, use your proxy and check
certificates. GitHub handles its side under the
[GitHub Privacy Statement](https://docs.github.com/en/site-policy/privacy-policies/github-general-privacy-statement).

To stay offline, turn off **Settings → General → Check for updates** and avoid the manual update buttons.
Turning off checks requests cancellation of an automatic check or download in progress. A request already sent
can still finish. If you started a download yourself, use **Cancel** to stop it. Games work offline.

## Local wireless

DS wireless connects emulator windows on the same PC. While a DS game runs, emuGBDS listens on one UDP port from 7064
to 7071, on this PC's loopback address (127.0.0.1) only. Other devices cannot reach it, but other programs on your PC could.
Turn it off in **Settings → Nintendo DS**.

## Microphone

Off until you turn on **Settings → Nintendo DS → Use the PC microphone**. It is then open only while a DS game runs and is
not paused. The sound goes to the game. emuGBDS makes no recording, but a game can keep what it hears in its own save
or memory, as on a real DS, so it can end up in a save state.

## What is kept on your PC

These files are not encrypted, and emuGBDS sends none of them. Beside `emugbds.exe`:

| File or folder | What is in it |
| --- | --- |
| `emugbds.ini` | Settings, the recent and pinned games, playing time per game, the last folder, the window's place. Games and BIOS files are listed with their full paths. |
| `emugbds.log`, `emugbds.log.old` | When it started, and errors. Messages can name files and folders. A log past 256 KB becomes the `.old` one. |
| `states` | Save states: the console's memory, a small picture and the playing time. |
| `screenshots`, `dumps`, `reports` | Only what you make yourself. |
| `rescued-saves` | Copies of saves that could not be written to their place. |
| `emugbds-update` | A downloaded update, and the previous version until the new one has started. |

Beside each game: its save (`.sav`), up to 20 earlier versions in `.sav.vault` (five at first), and a `.sav.lock` while it
is in use. Beside a DS firmware file: a `.sav` with what the DS menu saves, such as the user name and birthday set there.

**Clear list** in **File → Open recent** forgets the recent games that are not pinned. It does not remove their playing
time, own settings or remembered cartridges. To forget all of that, close emuGBDS and delete `emugbds.ini`; your saves stay.
If the folder is synchronized or backed up by another program, such as OneDrive, that program copies these files too.

## Reports, memory and performance

- **Tools → Diagnostic report** describes your PC (Windows, processor threads, memory, graphics card), settings and speed,
  and the size and save chip of the game. The game's title and code are added only if you tick the box. File names and folders
  are left out. You see all of it first. It stays on your PC until you copy or save it and pass it on yourself.
- **Tools → Dump memory** writes a part of the console's memory to `dumps`. It can hold names you typed in the game and parts of
  the game itself. Look at it before you share it. The same goes for save states.
- **Tools → Memory viewer** only shows memory. It writes nothing.
- **Performance monitor**, in the CPU / IO panel (`F1`), reads emuGBDS's own processor time and memory, and the battery, once a
  second while it is open. The last two minutes stay in memory and are gone when emuGBDS closes.

## Checking this

The source is open. `python tools/privacy-check.py --exe emugbds.exe` checks which files use the network, which addresses are
built in and which libraries the program loads. It runs with the other tests.
