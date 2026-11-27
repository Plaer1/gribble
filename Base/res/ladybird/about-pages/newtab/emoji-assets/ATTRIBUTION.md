# Emoji Kitchen artwork attribution

The 96 WebP files in `kitchen/` are selected combinations from Google Emoji Kitchen, decoded from the pinned local reference pack `static/vendor/google-emoji/emoji-assets.pack` (pack SHA-256 `42adf0a79e4012ae71be7f5b3c348b51cdbfddc254a02829547cb60a58a4074c`; source commit `062ffca53643d36946336cdc2c7655e2576f0a42`). The reference attribution identifies Google Emoji Kitchen and Xavier Salazar's `emoji-kitchen` combination catalogue. The source repositories did not provide a verified artwork redistribution license; this notice records attribution and does not assert one. The Noto Emoji Apache license in `standard/LICENSE` does not apply to these Kitchen files.

## Optional Notomoji runtime pack

Generate `notomoji.pack` in this directory with `Meta/build-notomoji-assets.py`. The converter accepts the Notomoji Kitchen SQLite database or, with `--open-clank`, the raster blobs from Open Clank's runtime bundle. Generated packs retain the source artwork's attribution and are distributed as separate assets.

Gribble includes the local pack in its runtime when present. Configure with `-DGRIBBLE_INCLUDE_NOTOMOJI_PACK=OFF` for a build that uses system emoji backgrounds.
