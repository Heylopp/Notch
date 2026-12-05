# Capability and permission model

`Capability.h` defines the extension boundary between a user request and an operation. Each provider supplies an identifier, a risk classification, a request matcher, and one narrowly scoped executor. The registry resolves the best matching provider; callers do not turn arbitrary user text into a shell command.

## Current providers

| Provider | Trigger | Operation | Risk |
|---|---|---|---|
| `windows.open_application` | `open …`, `launch …`, or `start …` | Resolves an installed app through an exact Start Menu shortcut or PATH entry, or opens an existing file by full path. It does not parse command-line arguments | Reversible |
| `windows.past_powershell_command` | `suggest a past command` (or the supported phrasing in `Capability.h`) | Reads the current user's PSReadLine history on demand, skips comments, long lines, and entries containing common secret keywords, then copies the newest distinct remaining command to the clipboard | Reversible |

The history provider uses `%APPDATA%\Microsoft\Windows\PowerShell\PSReadLine\ConsoleHost_history.txt`. It does not monitor terminal windows or read history in the background. The command is never executed. This covers PowerShell history; classic `cmd.exe` does not keep a comparable persistent history file by default.

The existing reply learner remains a local suggestion feature. It learns sanitized reply examples from user activity and uses them to draft suggestions; a reply is not sent unless the user accepts it or has explicitly enabled the existing auto-send option.

## The assistant provider (`assistant.command`)

`AssistantActions.h` registers one provider that handles the whole "talk to your computer" vocabulary (see `ASSISTANT.md`). `Assistant.h`
turns the text into a structured Intent (kind + arguments); the provider executes it with one fixed Win32 operation. Risk is decided per
request: `power.shutdown`, `power.restart`, `power.signout`, `recyclebin.empty` and `app.kill` are Consequential (the bubble asks "yes?" first);
everything else is Reversible. Other guardrails: URLs only on an allow-listed set of schemes; file search is read-only and executable-type
files are revealed rather than launched; the only programs started with arguments are `shutdown.exe` (fixed flags) and PowerShell for
laptop brightness (integer-only). A local language model may later propose Intents through `assistant::setPlanner()`; they pass the same gate.

## Adding a provider

Register a `capability::Provider` with a unique ID, a matcher that returns a confidence score and fills a `Proposal`, and an executor that accepts only that proposal. Use `Risk::Consequential` for actions that send, delete, purchase, publish, or otherwise create hard-to-reverse effects. `Registry::invoke` refuses those unless the caller passes explicit approval. Do not map free-form text to `cmd.exe`, PowerShell, or another general command interpreter.

Matching is provider-owned, so integrations can be added without expanding a central list of user phrases. The current router uses deterministic local matching. When no local provider matches, the app explains that the requested action is not available and does not send the prompt anywhere. (The assistant's web-search fallback only opens a search in the browser, and only for question-shaped text.) A richer language planner could be added later while keeping the same provider and risk boundaries.

## Data and limitations

- Reply and behavior learning stays local in this app and uses the existing DPAPI-protected store.
- PowerShell history is read only after an explicit request. The keyword filter is a guardrail, not a guarantee that every sensitive command is recognized.
- This project cannot perform an operation for which no local provider or operating-system capability exists.
- Consequential providers need a confirmation UI before they can be useful from the overlay. No consequential provider is currently registered.
