-- SEC-001: invalidate every session token issued before the secure-token fix.
--
-- One-time migration: a schema_migrations ledger records that this ran, so
-- subsequent deployments never re-invalidate newly issued (secure) sessions.
CREATE TABLE IF NOT EXISTS schema_migrations (
    name text PRIMARY KEY,
    applied_at timestamptz NOT NULL DEFAULT now()
);

DO $$
BEGIN
  IF NOT EXISTS (SELECT 1 FROM schema_migrations WHERE name = '194_invalidate_sessions') THEN
    DELETE FROM sessions;
    INSERT INTO schema_migrations (name) VALUES ('194_invalidate_sessions');
  END IF;
END $$;
