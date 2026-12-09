-- SEC-003: provision the server/engine S2S shared key with fresh random
-- entropy. This replaces the previously hardcoded seed key ('k0') and the
-- predictable auto-generated fallback key with a securely random 256-bit key.
--
-- Idempotent: for an existing install it retires any known hardcoded key ids
-- and installs a fresh key; for a fresh install it inserts the first key; and
-- on a repeat run it is a no-op because an active default key already exists.
DELETE FROM s2s_keys WHERE key_id IN ('k0', 'default_auto_gen_1');

INSERT INTO s2s_keys (key_id, key_b64, is_default_tx, active, created_ts)
SELECT 's2s-' || replace(gen_random_uuid()::text, '-', ''),
       encode(
         decode(replace(gen_random_uuid()::text || gen_random_uuid()::text,
                        '-', ''), 'hex'),
         'base64'),
       TRUE, TRUE, CURRENT_TIMESTAMP
WHERE NOT EXISTS (
  SELECT 1 FROM s2s_keys WHERE is_default_tx = TRUE AND active = TRUE
);
