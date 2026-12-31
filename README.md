# orex

![orex with sessions on two machines in the list, tabs and panes named after their agents and directories, a tab waiting on a question, and tiled and floating panes](docs/screenshot.png)

Rex on Omarchy, shortened to orex. [Rex](https://superlogical.com) keeps
terminal sessions running on a server, and its Mac app shows them. Rex has
no Linux client yet, so orex is one for [Omarchy](https://omarchy.org): it shows
the sessions of this machine's Rex server and of the other hosts in `rex hosts`,
with their tabs, splits, and floating panes, and keeps them in step with whatever
the Mac app does to the same sessions.

> orex is an unofficial client. It isn't made by or affiliated with Superlogical.
> It speaks the API that Rex servers document at `/llms.txt`, which is still in
> beta and may change under it.

The terminal is [libghostty-vt](https://ghostty.org), the core Rex itself uses, so
orex reads Rex's terminal snapshots directly and draws what the program in each pane
draws. Colors follow the Omarchy theme, and orex hands that palette to Rex, so
programs that ask the terminal for its colors get the ones you see.

## Use

```sh
rex new work        # if the server has no sessions yet
orex                # opens the first session
orex work           # opens the session labeled "work"
orex ~/code         # a new tab in ~/code, in the orex already running if there is one
```

`rex app [FOLDER]` opens orex the same way, through `$REX_APP`. The package
sets that for the Rex server's shells with a drop-in for `rex.service`, which
takes effect the next time the server restarts.

orex connects to `$REX_SERVER`, or to the local server's socket at
`/run/user/$UID/rex/server.sock`.

The hosts in `rex hosts` show up in the session list too. A host's address can
be `https://`, as Rex's Tailscale and login servers give, or
`ssh://[USER@]HOST[:PORT]`, the way the rex CLI takes it: orex runs your own
`ssh`, so `~/.ssh/config` aliases, keys, and the agent apply, starts the Rex
server over there if it isn't running, and forwards its socket. ssh has to log
in without asking for a password. A host's ⋯ menu, or Settings › Remote
hosts, can disconnect it, as when that machine is asleep; orex stops trying to
reach it until you connect it again, also after a restart.

A pane has one size, that of the app you're using it in. orex takes the panes it
shows when you type, click, scroll or move the pointer in it, and gives them back
when it closes. So orex can stay open on one computer, on any session, while you
use the same session from orex on another or from the Mac app; the one nobody is
using leaves the panes alone. A pane keeps its size while a mouse button is held
on it, so a selection isn't cut short.

If the connection drops, such as when the network goes away or a laptop sleeps
for a moment, orex keeps the panes on screen and picks up where it left off
once it's back, without missing any output. After more than a minute, or when
the server has restarted, it starts the session over.

## Keys

Ctrl+Shift+P lists every action with its key, so you can search for one.

![The command palette](docs/palette.png)

| Key | Does |
|---|---|
| Ctrl+Shift+] / Ctrl+Shift+[ | Next / previous tab |
| Ctrl+Shift+Down / Ctrl+Shift+Up | Next / previous session |
| Ctrl+Shift+1…9 | Go to session 1–9, numbered down the session switcher |
| Ctrl+Shift+PageUp / Ctrl+Shift+PageDown | Move the tab left / right |
| Ctrl+Shift+T / Ctrl+Shift+N | New tab / new session |
| Ctrl+Shift+Z | Reopen the pane, tab, or session you just closed |
| Ctrl+Shift+Left / Ctrl+Shift+Right | Back to the pane you were in before, in any tab or session, and forward again |
| Ctrl+Alt+F | Filter the tabs in the session list |
| Ctrl+Shift+. | Turn Activity on or off |

Every shortcut can be changed in Settings › Keyboard shortcuts: click one and press the new keys.
| Ctrl+Shift+B | Show or hide the session list |
| Ctrl+Shift+C | Copy the selection |
| Ctrl+Shift+V, Shift+Insert | Paste the clipboard |
| Middle click | Paste the primary selection |
| Shift+PageUp / Shift+PageDown | Scroll back / forward a page |
| Shift+drag | Select, even when the program uses the mouse |
| Ctrl+Alt+drag, Alt+drag | Select a block of columns, even when the program uses the mouse |
| Alt+Shift+arrows | Move the focused pane's border that way |
| Ctrl+= / Ctrl+- / Ctrl+0 | Bigger / smaller / default text |

Programs that report their status (Claude Code does, with OSC 7501) show it
on their pane's border, in the session list, and on the tab: working is the
accent color, blocked is red, done is green. When one needs you or finishes and you aren't
looking at it, orex sends a desktop notification; its Open button takes you
there. Click the bell on a session in the list to mute its notifications (🔕),
or mute one pane from its right-click menu; its status still shows in orex.
When [irex](https://github.com/Unayung/irex)'s irex-push runs on the same
machine, orex and irex share one list of muted sessions and panes. Ctrl+Shift+A lists every pane running an agent
on every host, the ones that need you first; pick one to go there.

The overview (Ctrl+Shift+G, or the grid button above the list) shows tabs from
any of your machines side by side, such as an agent here and a build on your
Mac. Right-click a tab in the list and pick Pin to Overview, or a session for
all its other tabs on one card; orex remembers what's pinned. A card shows a pane,
live, with a border in its program's status color, and, when there are several,
a row of them to pick which one it shows. Click a card to type in it, or
press Ctrl+Alt+arrow to move between cards; selecting, pasting, scrolling, and
programs that use the mouse work as in a tab. A pane takes its card's size
while the overview is open. Drag a card by its title bar onto another to put it
on that side, or in the middle to swap the two, and drag the border between
cards to resize them; Ctrl+Alt+Shift+arrow and Alt+Shift+arrow do the same, and
orex remembers the arrangement. The button on a card, or
Ctrl+Shift+Enter, goes to the pane itself. Ctrl+Shift+G closes the overview, as
does Esc while you aren't typing in a card. A card whose machine is asleep says
so, and carries on once it's back.

The session list works like Rex's sidebar: each machine, its sessions as
headings, and each session's tabs on one card, a row per tab. A tab split into
several panes gets a row per pane instead, so every agent's task shows; when
shell titles are preferred, each such row adds its directory, since agents on
one task can share a title. A session folds with its chevron, and orex
remembers which are folded. The field at the bottom filters tabs by title
(Ctrl+Alt+F). The eye (Ctrl+Shift+.) turns on Activity, which lists every pane
whose program reports a status, grouped as Rex groups it by priority: Blocked,
Done, then Working. A finished program stays under Done until you visit its pane,
as in Rex, and comes back when it finishes again. Each row names its session and
shows the program's message,
scrolling when it's long (Settings › Activity › Scroll long messages turns that
off). The menu next to the eye groups by session instead and
includes idle programs; both are in Settings › Activity too.

Tabs and pane headers are named the way Rex names them: a tab you or an agent
labeled keeps its label; any other tab takes the running program and its
directory, such as "Claude Code ~/code/storefront", or the question a blocked
program asks. Turn off "Prefer generated titles" in Settings to see the
titles shells set instead. Agents name sessions after their task through
Rex's own session hook (`rex skill setup --session-naming`); orex shows the
label the server holds.

As in Rex, the tab bar shows only while the sidebar is hidden (Ctrl+Shift+B).
The sidebar button at its left end shows the sidebar again. Next to it is the
session on screen; click it to change sessions, as in Rex: every host with its
sessions, numbered for Ctrl+Shift+1…9, a + on each host for a new one there,
and a field that filters them, or starts a session with the name you type.

![The tab bar with the session switcher open: sessions on two machines, numbered, with their statuses](docs/switcher.png)

The + at the end of the tab bar opens a tab, the + on a session's heading
opens one there, and New Session in a machine's ⋯ menu starts a session on
it. Close a tab with its ×, a middle click, or its menu; a closed pane, tab,
or session can be brought back for a minute with Undo or Ctrl+Shift+Z
(Settings › Behavior › Undo Close sets how long, up to 10 minutes, or turns it
off). Closing a session's last tab closes the session, unless "Keep a session
when its last tab closes" is on; then it stays, empty, with a New Tab button.

The focused pane's header, or the one under the pointer, has buttons to split
it right or down, float it, zoom it, and close it, as Rex's pane headers do.
Right-click a pane for copy, paste, split, float, zoom, and close; they act on
that pane. With other hosts in `rex hosts`, the menu can also split the pane or
open a tab on one of them (Split Right on m5, New Tab on m5), and a pane on
another host has that host's name in its header. Open File Browser puts Rex's
file browser next to the pane, in its directory; drag files from it onto
another pane of the session to type their paths there, copied over first if
that pane is on another machine. A pane that
orex can't draw, such as one only Rex's Mac app knows, shows a card instead. Click a pane to focus it. Everything else goes to the program in the pane.
Right-click a session or tab in the list, or a tab in the tab bar, to rename it.

Click a link that a program marks as one (OSC 8) to open it in your browser.
`rex open URL-or-file`, and programs that open a browser through `$BROWSER`
(Rex terminals set it to `rex-open`), open it on the machine orex runs on: a
web or mail link in your browser, a file in the desktop's app for it, fetched
first if it's on another host. A link to localhost on another host opens
through a forward to it (`rex forward open`), which stays until orex quits, so
a dev server or a sign-in page there opens here; Close Port Forward in the
command palette ends one sooner. orex won't open a file that
could run a program, such as a script or a `.desktop` file.
Point at a file or folder path a program printed, such as an agent's `docs/report.md`,
and it's underlined, with a look at it if it's an image. Click it to open it in
a pane beside that one, in Rex's file viewer or whatever your Rex config opens
its type with; the next file you click takes that pane's place. Ctrl+click fetches it from the pane's machine, so a pane on
another host works too, and opens it with the desktop's app for it. A plain
click does that as well on servers older than API revision 64, and in a pane
that `--host` runs on another machine. While a program uses the mouse, as
Claude Code does, hold Shift too; the hint by the pointer says so.
Drop files or folders on a pane to copy them to that pane's machine; their
paths are typed in once they arrive, and a file browser puts them in its
folder. While they copy, the pane's header shows how much has gone; click it
to cancel one. Servers older than API revision 52 take files but not folders. A program's progress (OSC 9;4) shows as a line under
its pane's title bar, its own notifications (OSC 9 and 777) pop up like the
status ones, and a bell in a pane you aren't looking at marks it with 🔔 until
you focus it. Images that programs show with the Kitty graphics protocol, as
`kitten icat` and chafa do, appear in the pane. A scrollbar shows at the
right edge while you look back through the scrollback, or when the pointer is
there; drag it to move through the history. New tabs, splits, and sessions
start in the directory of the pane you're in.

![The right-click menu of a pane](docs/menu.png)

With more than one pane, a pane's title bar is its handle. Drag it onto
another pane: near an edge puts it on that side, the middle swaps the two.
Panes move between the layout and floating windows the same way. Drag the
border between two panes to resize them, or move the focused pane's border with
Alt+Shift and the arrows.

Tabs and panes trade places by dragging too. Drag a pane's title bar onto the
tabs, the tab bar or the sidebar, and it becomes a tab of its own. Drag
another tab, its pill or its row in the sidebar, onto a pane and the tab joins
the one on screen, split on the side you drop it on.

![Dragging a pane by its title bar, with a preview under the pointer](docs/drag.png)

## Settings

The gear at the bottom of the session list (or Ctrl+,) opens every setting:
text size, list width, the cursor's thickness and rounded corners, bold text
in bright colors, generated titles, focus following the mouse, desktop
notifications, copying selections to the clipboard, the folder new sessions
start in, opening orex at login, keeping empty sessions, how long Undo Close
lasts, remote hosts, pairing another device, muted sessions, and keyboard
shortcuts. Changes apply right away.

Pair… under Other devices does what `rex pair` does: it shows a pairing link
as a QR code for Rex on an iPhone, iPad, or Mac to scan, or to copy for
`rex pair LINK` on another computer. The link works for five minutes. When the
device asks, orex shows the code it should show too; allow it only if they
match. Use the Tailscale Address shows this machine's tailnet address instead,
as `rex server tailscale pair` does, for a device on the same tailnet. A
server running Rex's built-in Tailscale gives its address itself; for one
reached through a login server, type the login server's address there once,
such as `https://pc.tail1234.ts.net:7297`.

![The settings panel](docs/settings.png)

## Themes

orex takes its colors from the current Omarchy theme and follows it while it
runs. Switch themes and the session list, tabs, pane borders, status colors, and
the terminals change with it, light themes included. Corners follow Hyprland's
rounding. Without Omarchy, orex uses a dark default.

![orex in tokyo-night, gruvbox, rose-pine, and catppuccin-latte](docs/themes.png)

## Build

orex needs Qt 6 (base, declarative, wayland), libghostty-vt 1.0 or later
(the `libghostty-vt` package), and libqrencode (the `qrencode` package).

```sh
bin/build           # build/orex
bin/install         # builds the package and installs it, so orex is in the launcher
```

## Agent icons

The session list marks panes running a coding agent with its icon. Claude,
OpenAI (Codex), GitHub Copilot, Google Gemini, OpenCode, and Kimi come from
[Simple Icons](https://simpleicons.org) (CC0), and Antigravity (`agy`) from
[LobeHub Icons](https://github.com/lobehub/lobe-icons) (MIT, © LobeHub); the
marks belong to their owners. Hermes uses the icon its desktop app installs,
when it's there.

## License

MIT. See [LICENSE](LICENSE).
