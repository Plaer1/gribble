# Gribble pairing policy

Use gribble_pairing.h from trusted native code only. Build the static library
with Cargo --locked and link SQLite 3, or enable the bundled feature when the
target lacks a suitable SQLite. Each call is synchronous and may wait on disk.
Pass a private absolute database path per profile, excluded from backups.
Treat null, invalid responses, and any response without ok=true as failure.
Free each returned string once. Never log the request or response.

The JSON envelopes below belong to the adapter. Never let the network, a page,
or a renderer supply the operation, binding, capabilities, or database path.

- validate takes body, the raw wire JSON encoded as a string. Run before
  decoding with a parser that might silently discard duplicate keys. Checks
  syntax and size only. The adapter checks the specific response schema.
- enroll, read, grants, revoke take binding. Only enroll after local consent.
  grants requires browser and alarms booleans. Success includes policy,
  browser, alarms and revoked. Revocation is permanent for that binding.
- begin, check and finish take binding, command (the exact C1 object) and
  capabilities (array of enabled method names). Only a successful begin
  reserves work. Never continue an old reservation after restart. Recheck
  immediately before effect with check. Before releasing results call finish
  with state succeeded, failed, cancelled or unknown_outcome. Suppress results
  on failure. Replays return ok=false, error=unknown_outcome and the prior
  state when available. Changed commands with the same ID return id_conflict.
- cancel takes binding and id. It can precede delivery. Cancellation cannot
  undo an effect already performed. Journal entries retain a digest and state,
  never the result or command body, through deadline plus 24 hours.

Serialize local policy changes with dispatch. Separately check authenticated
account and profile, document lifetime, scope of opaque handles, navigation
targets including redirects, and data redaction at each boundary. Never fall
back to the current tab. Keep all secrets in the platform credential store.
