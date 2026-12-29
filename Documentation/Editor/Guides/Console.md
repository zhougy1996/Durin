# Editor Console

The Console combines structured engine logs with a command prompt. Open it from
the Level Editor status bar or the editor's window menu when it is hidden. A
newly opened Console starts at the latest visible record.

## Log History

MainFrame keeps the latest 5,000 logs, commands, results and diagnostics
in a single Console history. The drawer and separate window share it.
MainFrame collects logs and command results even when both are closed.
The status bar counts unread warnings, errors and fatal logs. Viewing or clearing the Console resets
this count. Command errors and skipped-record notices appear in the issue
filters without adding to the unread count. Terminal and file
thresholds do not filter Console records.

Editor startup enables a buffer for 5,000 unread records before MainFrame
starts. MainFrame takes all pending records each frame. If the buffer fills,
it keeps the newest records and the Console shows a warning with the number
skipped in that batch. The warning ages out like any other entry. The separate
producer queue reports overload to stderr.

## Commands

Console and registry command names are case-insensitive. Tool addresses
are case-sensitive.

| Command | Usage | Description |
| --- | --- | --- |
| `help` | `help [command]` | Lists available commands and tools or shows usage for one name. |
| `clear` | `clear` | Clears displayed records and unread counts immediately, keeping command history and log files. |
| `asset.fixup_redirectors` | `asset.fixup_redirectors [rewrite-only\|rewrite-and-delete]` | Repairs project references. Use `rewrite-only` to keep redirectors. The default `rewrite-and-delete` removes successfully repaired redirectors. |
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

- Moving the Console between the drawer and its window keeps the current
  command and display options. Changing focus never executes a command.
- Press **Enter** to execute the current command. The submitted command is
  echoed with a `>` prefix, followed by its result or inline error. Command
  feedback remains local to the Console and is not duplicated into the
  application log.
- Press **Tab** to complete a name using its registered spelling. For example,
  `EDITOR.PIE/STA` can complete to `editor.pie/status`. When several names match,
  the Console prints the candidates and completes their shared prefix.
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
regardless of the minimum level. Warnings include skipped log records.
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
session. Hover a record for the timestamp, level, module, thread and source
details. Search the module or message, including topic prefixes such as `[GC]`. Hidden sources remain searchable and
copies retain the metadata. Select a row and
choose **⋯ → Copy row** for the full record. **Copy visible** includes
all matching records, including those outside the viewport. The trash button
clears Console history without deleting the log file.

**Follow** starts on. Scroll up to pause following. While away from the
bottom, the button changes to **Latest**, then shows the number of new
matching records as they arrive. Select it to jump back and resume. Scrolling to the bottom
also resumes following. Turn off **Follow** to hold the current position.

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
