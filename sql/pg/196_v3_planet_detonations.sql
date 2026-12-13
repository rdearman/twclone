BEGIN;

CREATE TABLE IF NOT EXISTS planet_detonations (
    detonation_id bigserial PRIMARY KEY,
    request_id text NOT NULL,
    actor_player_id integer NOT NULL REFERENCES players(player_id),
    planet_id integer NOT NULL,
    placement_ship_id integer NOT NULL,
    sector_id integer NOT NULL REFERENCES sectors(sector_id),
    placed_at bigint NOT NULL,
    detonates_at bigint NOT NULL,
    detonators_remaining integer NOT NULL CHECK (detonators_remaining >= 0),
    disarm_roll integer NOT NULL CHECK (disarm_roll BETWEEN 0 AND 99),
    disarm_percent integer NOT NULL CHECK (disarm_percent BETWEEN 0 AND 100),
    alignment_penalty integer NOT NULL CHECK (alignment_penalty >= 0),
    status text NOT NULL DEFAULT 'pending'
      CHECK (status IN ('pending','disarmed','destroyed','cancelled')),
    resolved_at bigint,
    outcome text,
    UNIQUE(actor_player_id, request_id)
);

CREATE INDEX IF NOT EXISTS planet_detonations_due
  ON planet_detonations(detonates_at, detonation_id) WHERE status='pending';

INSERT INTO config(key,value,type) VALUES
  ('planet.detonation_fuse_seconds','60','int'),
  ('planet.detonation_disarm_percent','25','int'),
  ('planet.detonation_alignment_penalty','50','int')
ON CONFLICT(key) DO NOTHING;

/* Keep completed/cancelled construction history when its planet is destroyed. */
ALTER TABLE planet_port_constructions
  DROP CONSTRAINT IF EXISTS planet_port_constructions_planet_id_fkey;

INSERT INTO cron_tasks(name,schedule,last_run_at,next_due_at,enabled,payload)
VALUES('planet_detonation_resolution','every:1s',NULL,CURRENT_TIMESTAMP,TRUE,NULL)
ON CONFLICT(name) DO UPDATE SET enabled=TRUE;

COMMIT;
