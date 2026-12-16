# Languages

openPR06 supports PREY's four official languages across its retained menus, HUD notices, and openPR06-specific settings: **English**, **French**, **Italian**, and **Spanish**.

Change your language at any time in **Options > Game Options > General > Language**. Retained menus switch immediately without restarting.

| Language | `sys_lang` | What is translated |
| --- | --- | --- |
| English | `english` | All menus, openPR06 settings, HUD, and retail game text |
| French | `french` | All menus, openPR06 settings, and retail text (voices and localized textures when retail `pak_fr_*` packs are installed) |
| Italian | `italian` | All menus, openPR06 settings, and retail text (voices and localized textures when retail `pak_it_*` packs are installed) |
| Spanish | `spanish` | All menus, openPR06 settings, and retail text (voices and localized textures when retail `pak_es_*` packs are installed) |

All four openPR06 string tables (`basepr/strings/{english,french,italian,spanish}_openpr06.lang`) maintain identical key coverage (verified automatically by `tools/tests/prey_lang_parity.py`).

## First launch and command line

On first launch, openPR06 checks your system locale and selects English, French, Italian, or Spanish if matched; afterwards your selection is stored in `sys_lang`. You can also launch in a specific language from the command line:

```text
openPR06-client_x64 +set r_fullscreen 0 +set sys_lang french
```

## Spoken dialogue and retail language packs

Character voice acting and localized in-world textures come from your retail PREY installation, not from openPR06:

- Consolidated digital installs store language assets in paired packs such as `pak_en_v.pk4` / `pak_en_t.pk4`, `pak_fr_v.pk4` / `pak_fr_t.pk4`, `pak_it_v.pk4` / `pak_it_t.pk4`, and `pak_es_v.pk4` / `pak_es_t.pk4`.
- CD/DVD installs include the language packs shipped with that regional release.

If your retail `base/` folder does not include the voice pack for the language you select, menus and subtitles still switch while spoken dialogue falls back to English.

## Fonts

openPR06 ships scalable TrueType fonts (`r_useTrueTypeFonts 1`, enabled by default) covering Western European accented characters needed for French, Italian, and Spanish across the retained UI, HUD notices, and console (`bigchars.ttf`).

## Reporting a translation issue

If a string looks wrong, is truncated, or overflows a button in any language, please file an issue on the [openPR06 issue tracker](https://github.com/themuffinator/openPR06/issues) with the language, screen name, and a screenshot if possible.
