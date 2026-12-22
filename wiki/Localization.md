# Localization

Everything the mod draws, the caster menus and the in-game overlay, uses one language setting and one lookup. Two languages exist: English and Japanese.

## Files

| File | Holds |
| --- | --- |
| [Tr.h](../src/i18n/Tr.h), [Tr.cpp](../src/i18n/Tr.cpp) | the language state and the lookup functions |
| [TrTableJa.inc](../src/i18n/TrTableJa.inc) | the generated Japanese table, do not edit by hand |
| `tools/make_translation_table.py` | generates the table from a JSON list of `{"en", "ja"}` pairs |

The caster and the overlay are separate binaries that share no symbol, so the i18n unit is compiled into both.

## English is the key

`tr("Save state")` looks the English text up and returns the Japanese. It returns the English pointer unchanged when the language is English, when the string is not in the table, or when anything is wrong. It never returns null; a null argument comes straight back. The returned pointer has static lifetime: it is either the caller's literal or a table row.

Consequences:

- A missing translation shows English, never an identifier.
- Tests that pin user-facing English text keep passing, because the literal in the source is still the English string.
- Adding a UI string cannot break the build. It shows in English until the table has it.

## The table

The table is generated and sorted by the UTF-8 bytes of the English key, because the lookup is a `strcmp` binary search over static data. It allocates nothing and has no startup cost. Sorting by anything other than bytes makes entries unfindable without any error. Entries whose translation equals the English are left out; a miss already returns the key.

The generator writes non-ASCII bytes as hex escapes and closes and reopens the literal where a hex escape is followed by a hex digit, so the digit is not swallowed into the escape.

`translationCount()` reports how many rows the active language has, for diagnostics and for the test that proves the table is wired in.

## Built text

`tr()` is an exact lookup, so it only translates a string that exists as one literal. Many rows are built by concatenation, for example a label plus a value. `trText()` translates such a row in segments:

1. English returns the text unchanged.
2. An exact match returns the table value.
3. Otherwise it finds the longest table key that is a prefix of the text and is label-shaped, translates it, and repeats on the rest.

A key is label-shaped when its last non-space character is `:`, `(`, `=` or `-`. This punctuation rule is the safety: without it an ordinary key would translate the head of any longer row that happens to begin with it. A row such as "label: value" therefore needs two ordinary keys, the label including its trailing spaces and the value, and no change at the call site.

A segment that is not in the table is kept verbatim. A row degrades one fragment at a time: a translated label beside an English value.

The prefix search walks backwards from the lower bound and stops when the first byte differs, so it scans one first-byte bucket. The number of segments per row is capped as a backstop against a key that translates to text beginning with itself.

## Where translation happens

In the caster, translation happens at the edge of the UI layer, not at call sites. `menu()`, `message()` and `statusLine()` translate before they compose, which lets a modal wrap the Japanese text. `draw()` and `menuTick()` translate the rows a screen assembled span by span. Call sites pass English. This keeps `tr()` away from strings that must never be translated: log lines, ini keys, wire tokens.

Rules for writing UI text:

- Write the English text as a literal. Translate whole sentences, including format specifiers.
- A row label that precedes a value ends in label punctuation and keeps its trailing spaces as part of the key.
- A label must itself be translated, never written bilingually. Japanese bytes hard-coded in a label draw as boxes in English, where the font has no Japanese glyphs.
- The name of a language is always shown in that language.

## Choosing the language

The caster stores `language` in its ini (0 English, 1 Japanese). `setLanguageFromIniValue` refuses unknown values and leaves the current language untouched, so a hand-edited ini cannot select a language that does not exist.

The caster applies the language before the first frame on both the menu path and the CLI path, and applies a change from the Settings row immediately. At every launch it writes the value into `ddraw_wrapper.ini` in the game folder, because the overlay cannot read the caster's ini and the game folder may have been replaced or restored since the last launch.

## Fonts

Changing language is also a font decision.

- The console UI switches the console face to a Japanese-capable one and restores the player's face for English. The check runs at draw time, so every path that can change the language is covered. The font size is kept.
- The SDL view remembers which language its font was chosen for and rebuilds when the language changes. In Japanese a preferred face without CJK glyphs is replaced by a capable one, and the replacement is recorded.

See [Caster](Caster.md) for both frontends.
