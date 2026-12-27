# Editor Console

The Console combines structured engine logs with a command prompt. Open it from
the Level Editor status bar or the editor's window menu when it is hidden. A
newly opened Console starts at the latest visible record.

## Log History

The Console reads the logger's bounded structured history for the current
process session. It starts at sequence 1, so opening the panel after editor
startup still shows the oldest startup records that remain in the logger's
retained window. It does not load logs from previous process sessions.

Records are consumed in sequence order through a cursor. The editor reads at
most one bounded batch per frame and continues consuming while the panel is
hidden, so opening or closing the panel does not change which records are
observed. Sink thresholds only control terminal and file output; Console
history retention is unfiltered and can include Trace through Fatal.

Logger history and the Console display are separate bounded windows. The
logger retains 5,000 records by default; `Logging.HistoryCapacity` may configure
that window from 256 through 65,536 records. The Console keeps at most 5,000
combined log, command, result, gap-warning, and error records. If the Console's
cursor falls behind evicted logger history, it resumes at the oldest available
sequence and displays the cumulative number of skipped records. If the
asynchronous producer queue drops lower-priority records under overload, the
logger emits an ordered Warn summary when capacity becomes available.

## Commands

Command names are case-insensitive. The editor currently provides these
commands:

| Command | Usage | Description |
| --- | --- | --- |
| `help` | `help [command]` | Lists every registered command, or shows the description and usage of one command. |
| `clear` | `clear` | Clears records displayed in the Console. It does not delete or truncate the log file. |
| `viewport.camera.speed` | `viewport.camera.speed [unitsPerSecond]` | Queries or sets the editor viewport fly speed. |
| `viewport.camera.move` | `viewport.camera.move <forward> [right] [up]` | Moves the editor camera along its local axes. |
| `viewport.camera.position` | `viewport.camera.position [x y z]` | Queries or sets the editor camera world position. |
| `viewport.specular-aa` | `viewport.specular-aa [on\|off\|toggle]` | Queries or changes the session-local Specular AA state for the editor viewport. |

Other runtime or editor modules may register commands while they are loaded.
Use `help` in the Console for the authoritative list available in the current
session.

Examples:

```text
help
help clear
clear
viewport.specular-aa toggle
```

## Input And Navigation

- Press **Enter** to execute the current command. The submitted command is
  echoed with a `>` prefix, followed by its result or inline error. Command
  feedback remains local to the Console and is not duplicated into the
  application log.
- Press **Tab** to autocomplete a command name. When several commands match, the
  Console prints the candidates and completes their shared prefix.
- Press **Up** or **Down** to browse up to 100 commands from the current editor
  session.
- Arguments are separated by whitespace. Single or double quotes preserve
  whitespace, and a backslash escapes the following character.

```text
example plain "two words" 'three words' escaped\ value
```

## Output Controls

In the Mona Console, **Search logs** filters sources, messages and command
output as you type. The × clears the search and restores input focus. The
minimum level defaults to **Debug+**. A plus includes more severe levels.
The minimum leaves command output visible.

The amber and red buttons count warnings and errors matching the search,
regardless of the minimum level. Warnings include gaps in retained history.
Errors include fatal logs and failed commands. Select a count to isolate
that group. Select it again to restore the minimum, or choose another level
to leave the group. The prompt shows the visible count against the total.

By default, each log shows its full level name in a fixed-width column
beside the message. Trace uses muted text. Debug uses a blue label and
secondary text. Info uses a green label and normal text. Warn uses amber.
Error and Fatal use red, with bold text for Fatal. All levels share the same
font size and line spacing. Command echoes and results use the full row.

Open the **⋯** menu to toggle **Show time** and **Show source** independently. The source
appears in brackets before the message. **Wrap lines** is on by default.
Turn it off to keep each record on one line. These choices last for the
session. Hover a record for the timestamp, full level, category and available
module, thread and source details. Hidden sources remain searchable and
copies retain the metadata. Select a row and
choose **⋯ → Copy row** for the full record. **Copy visible** includes
all matching records, including those outside the viewport. The trash button
clears the session display without deleting the log file.

**Follow** starts on. Scroll up to pause following. While away from the
bottom, the button changes to **Latest**, then shows the number of new
matching records as they arrive. Select it to jump back and resume. Scrolling to the bottom
also resumes following. Turn off **Follow** to hold the current position.

### Legacy ImGui Console

- **Search output** filters log messages, command echoes, results, and errors.
- Log records use compact colored `T`, `D`, `I`, `W`, `E`, and `F` level
  initials centered in one fixed-width slot with a slightly emphasized weight.
  Source and Message follow naturally without
  padded columns. Info uses the theme's success green, while Debug, Warn, and
  Error/Fatal use the theme's info blue, warning amber, and error red. Hover a
  level for its full name, or a Source value to inspect its module, thread, and
  source location.
- The toolbar's **Level** dropdown selects the minimum visible log level:
  Trace, Debug, Info, Warn, Error, or Fatal. It defaults to Trace (all logs).
  Selecting Error shows Error and Fatal; selecting Warn also includes Warn.
  Selection applies immediately and closes the dropdown. The level filter does
  not hide command results. Options contains Auto Scroll; level selection is
  available directly on the toolbar.
- **Auto Scroll** keeps the view at the newest record while the user is already
  at the bottom. Scrolling upward temporarily suspends following for incoming
  logs; submitting a command still reveals its echo and result. Its checkbox
  in Options applies immediately and keeps the popup open when toggled.
- The down-arrow toolbar action jumps to the latest visible record on demand.
- Long records wrap to the available panel width instead of requiring
  horizontal scrolling. Large histories retain variable-height viewport
  clipping so wrapping does not require drawing every retained record.
- Right-click an output record and choose **Copy Record** to copy that record,
  including any text that wraps onto additional display lines.
- The toolbar's copy button and the context menu's **Copy Visible** copy all
  records matching the current filters. **Clear** is available in both places
  and has the same behavior as the `clear` command.

**Clear** removes the Console's currently displayed records but does not rewind
its logger cursor, delete retained logger history, or truncate the log file.
Already consumed records are therefore not replayed after a clear; new records
continue from the current sequence. Log files continue to use the normal
runtime log path documented in `Documentation/Development/Build/BuildAndRun.md`.

## Registering A Command

Runtime modules register commands through `FConsoleCommandRegistry` in Core and
must unregister their handle during shutdown:

```cpp
const FConsoleCommandHandle Handle = FConsoleCommandRegistry::Get().RegisterCommand({
    "example",
    "Prints an example result.",
    "example [value]",
    [](std::span<const std::string> Args) {
        return FConsoleCommandResult::Success(Args.empty() ? "Example" : Args.front());
    }
});

FConsoleCommandRegistry::Get().UnregisterCommand(Handle);
```

Callbacks execute synchronously on the thread that calls `Execute`; the editor
prompt executes them on the main thread. Long-running commands should schedule
their own work instead of blocking the callback.
