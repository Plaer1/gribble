Ladybird built-in redirect resources

redirect-resources.json is a version 1 resource pack for the native content-blocker adapter. It contains nine uBlock Origin resources: an empty JavaScript body, empty CSS/text resources, transparent GIF/PNG pixels, and noop MP3/MP4 media. Payload bytes are copied unchanged from the pinned upstream resource paths listed in redirect-resources-provenance.json.

Names and aliases use the safe ASCII identifier grammar supported by the adapter. uBO aliases containing a colon or path separator are not emitted. No aliases collide within this pack. Exact source revisions, paths, hashes, and license are in redirect-resources-provenance.json.

This pack does not include function/template scriptlets, executable JavaScript snippets, dependencies, or elevated permissions. It does not enable privileged script execution or expand trust. The pinned Brave resource catalog was inspected but not imported because it contains JavaScript resources, outside this redirect-only inert data set.

The imported uBlock Origin materials are GPL-3.0-or-later; see redirect-resources-ublock-origin-LICENSE.txt.
