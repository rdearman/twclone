-- SEC-003: provision the server/engine S2S shared key with fresh random
-- entropy, replacing the previously hardcoded seed key ('k0').
--
-- One-time migration: ledger-guarded so subsequent deployments never re-rotate
-- the key. The schema_migrations table is created by 194; the IF NOT EXISTS
-- keeps this file self-contained if applied in isolation.
CREATE TABLE IF NOT EXISTS schema_migrations (
    name text PRIMARY KEY,
    applied_at timestamptz NOT NULL DEFAULT now()
);

DO $$
BEGIN
  IF NOT EXISTS (SELECT 1 FROM schema_migrations WHERE name = '195_provision_s2s_key') THEN
    DELETE FROM s2s_keys WHERE key_id IN ('k0', 'default_auto_gen_1');

    INSERT INTO s2s_keys (key_id, key_b64, is_default_tx, active, created_ts)
    SELECT 's2s-' || replace(gen_random_uuid()::text, '-', ''),
           encode(decode(replace(gen_random_uuid()::text || gen_random_uuid()::text,
                                '-', ''), 'hex'), 'base64'),
           TRUE, TRUE, CURRENT_TIMESTAMP
    WHERE NOT EXISTS (
      SELECT 1 FROM s2s_keys WHERE is_default_tx = TRUE AND active = TRUE
    );

    INSERT INTO schema_migrations (name) VALUES ('195_provision_s2s_key');
  END IF;
END $$;
