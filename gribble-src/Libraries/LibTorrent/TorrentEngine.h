#pragma once

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GribbleTorrentEngine GribbleTorrentEngine;

GribbleTorrentEngine* gribble_torrent_create(void);
void gribble_torrent_destroy(GribbleTorrentEngine*);
// UTF-8 JSON. Caller must release each non-null response with gribble_torrent_free.
char* gribble_torrent_request(GribbleTorrentEngine*, char const* request);
void gribble_torrent_free(char* response);

#ifdef __cplusplus
}
#endif
