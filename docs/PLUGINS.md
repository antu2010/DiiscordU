# Writing a plugin

A plugin is a small C++ class. It overrides the hooks it cares about; the app calls the hooks of every plugin that is **switched on**
in *Settings > Plugins*. Plugins are always off until the user turns them on, and the settings page is generated from the registry, so
a plugin needs **no UI code and no settings code**: its on/off state is saved in `settings.json` under `"plugins"`, keyed by its id.

Everything lives in `src/plugins/`:

| File | What |
|---|---|
| `plugin.h` | the `Plugin` base class, `OutgoingContext`, and the `Registry` |
| `registry.cpp` | runs the hooks of the enabled plugins, in registration order |
| `builtin.cpp` | the plugins that come with the app, and `registerBuiltins()` |
| `plugins.h/.cpp` | text helpers they share (`clearUrls`, `fakeEmoji`, ...) |

## The smallest plugin

```cpp
// in builtin.cpp
class Shout : public Plugin {
public:
    const char* id() const override { return "shout"; }            // lower-case letters, digits, '_' : the key in settings.json. Never change it.
    const char* name() const override { return "Shout"; }          // the title on the page
    const char* description() const override { return "Everything you send is UPPER CASE."; }

    std::string outgoingText(const OutgoingContext&, const std::string& text) override {
        std::string o = text;
        for (char& c : o) if (c >= 'a' && c <= 'z') c = (char)(c - 32);
        return o;
    }
};
```

Then add one line to `registerBuiltins()` at the bottom of `builtin.cpp`:

```cpp
r.add(std::unique_ptr<Plugin>(new Shout()));
```

That is all: rebuild, and "Shout" appears in Settings > Plugins. (A new `.cpp` file of your own must be added to `CMakeLists.txt`
and, for the host tests, to `tests/host/run_tests.sh`.)

## Hooks

Override any of these; the defaults do nothing. A hook of a plugin that is off is never called.

| Hook | When | Return / effect |
|---|---|---|
| `bool allowTyping()` | before "is typing..." is sent | `false` = do not send it |
| `std::string outgoingText(ctx, text)` | a message or a picture caption is about to be sent | the text to send instead |
| `void sendOptions(ctx, SendOptions&)` | the message JSON is built | set `silent` (no notification) or `noReplyPing` |
| `std::string uploadName(name, seed)` | a picture is uploaded | the file name to use (keep the extension) |
| `bool keepDeletedMessages() const` | a message is deleted by someone else | `true` = keep it in the chat, marked "(deleted)" |
| `bool stickerTab() const` | the emoji picker opens | `true` = add a Stickers tab |
| `bool allServersEmojiTab() const` | the emoji picker opens | `true` = add an "All servers" tab |

`OutgoingContext` tells you where the message goes: `channelId`, `isDm`, `isReply`, and `usableEmojiIds` (the custom emoji the user
may use here without Nitro).

Several plugins can be on at once. `outgoingText` runs through all of them in registration order (each gets the previous one's
result); the boolean hooks combine as "any plugin says so" (`keepDeletedMessages`, the tabs) or "every plugin agrees"
(`allowTyping`).

## Rules for hooks

* **Any thread.** Hooks run on the UI, REST or gateway thread. Keep them quick (no network, no waiting) and guard any state of your own
  with a mutex. Plain functions of their arguments, like the examples, are always safe.
* **Never throw** and never assume the text is clean: it is whatever the user typed (UTF-8).
* **Do not change what a message means without telling the user**; put that in `description()`.
* **Be defensive about the file name** returned by `uploadName`: it is sanitised again afterwards, but it should keep a `.png`/`.jpg` ending.

## A warning before it is switched on

If a plugin does something Discord does not allow, or anything else the user should think about, return a headline from `warning()`:

```cpp
const char* warning() const override { return "Breaks Discord's Terms of Service"; }
```

The first press on its toggle then only shows the warning (a red card, "Your account could get banned. Press again to turn it on.");
a second press within a few seconds turns it on. Moving to another row, or waiting, cancels it. Turning a plugin off never asks.
Fake emoji and Fake stickers use this.

## Testing

`tests/host/test_plugins.cpp` shows the pattern: build a `Registry`, `add()` your plugin, `setEnabled("shout", true)`, and call the
runner (`reg.outgoingText(ctx, "hello")`). It also checks that every registered plugin has a unique, well-formed id and a name.
Run it with `ONLY=test_plugins bash tests/host/run_tests.sh`.

## What a plugin cannot do (yet)

The hooks are the points listed above. A plugin cannot draw its own UI, add settings of its own beyond on/off, or see incoming
messages. New hook points are small to add: a virtual with a default in `plugin.h`, a runner in `registry.cpp`, and one call where the
app does the thing.


## A plugin the UI reads by id

Most hooks are called by the app for you. A plugin can also be a plain switch the UI looks up: *Markdown preview*
(`markdown_preview`) overrides no hook; `AppUi::finishCompose` checks `plugins::Registry::isOn(prefs.plugins, "markdown_preview")` and
shows the rendered message before sending. For a feature like that, register a `Plugin` with just `id()`, `name()` and `description()`.
