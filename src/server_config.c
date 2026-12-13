#include "db/repo/repo_config.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <sys/socket.h>
#include <arpa/inet.h>
#include <pthread.h>
#include <signal.h>
#include <fcntl.h>
#include <sys/time.h>
#include <time.h>
#include <math.h>
#include <jansson.h>
#include <ctype.h>
#include <string.h>
#include <jansson.h>
/* local inlcudes */
#include "server_config.h"
#include "db/repo/repo_database.h"
#include "server_loop.h"
#include "errors.h"
#include "config.h"
#include "schemas.h"
#include "server_envelope.h"
#include "server_config.h"
#include "server_log.h"
#include "globals.h"		// Include globals.h for xp_align_config_t and g_xp_align declaration
#include "game_db.h"		// Include game_db.h
#include "db/db_api.h"		// Include generic DB API

server_config_t g_cfg;
json_t *g_capabilities;


// xp_align_config_t g_xp_align;   // REMOVED: Defined in globals.c


/* --------- static helpers (not visible to linker) --------- */
static void
config_set_defaults (void)
{
  memset (&g_cfg, 0, sizeof g_cfg);
  /* --- Legacy "config" table defaults --- */
  g_cfg.turnsperday = 120;
  g_cfg.maxwarps_per_sector = 6;
  g_cfg.startingcredits = 10000000;
  g_cfg.corporation_creation_fee = 1000;
  g_cfg.startingfighters = 10;
  g_cfg.startingholds = 20;
  g_cfg.engine.processinterval = 1;
  g_cfg.autosave = 5;
  g_cfg.max_ports = 200;
  g_cfg.max_planets_per_sector = 6;
  g_cfg.max_total_planets = 300;
  g_cfg.max_citadel_level = 6;
  g_cfg.number_of_planet_types = 8;
  g_cfg.max_ship_name_length = 50;
  g_cfg.ship_type_count = 8;
  g_cfg.hash_length = 128;
  g_cfg.default_nodes = 500;
  g_cfg.buff_size = 1024;
  g_cfg.max_name_length = 50;
  g_cfg.planet_type_count = 8;
  g_cfg.server_port = 1234;
  snprintf (g_cfg.server_bind_address, sizeof g_cfg.server_bind_address,
            "127.0.0.1");
  g_cfg.server_max_connections = 128;
  g_cfg.server_max_request_bytes = 65536;
  g_cfg.server_request_timeout_ms = 10000;
  g_cfg.server_requests_per_minute = 200;
  g_cfg.s2s.tcp_port = 4321;
  g_cfg.bank_alert_threshold_player = 1000000;
  g_cfg.bank_alert_threshold_corp = 5000000;
  g_cfg.genesis_enabled = 1;
  g_cfg.genesis_block_at_cap = 0;
  g_cfg.genesis_navhaz_delta = 0;
  g_cfg.genesis_class_weight_M = 10;
  g_cfg.genesis_class_weight_K = 10;
  g_cfg.genesis_class_weight_O = 10;
  g_cfg.genesis_class_weight_L = 10;
  g_cfg.genesis_class_weight_C = 10;
  g_cfg.genesis_class_weight_H = 10;
  g_cfg.genesis_class_weight_U = 5;
  g_cfg.shipyard_enabled = 1;
  g_cfg.shipyard_trade_in_factor_bp = 5000;
  g_cfg.shipyard_sale_factor_bp = 6000;
  g_cfg.shipyard_used_resale_factor_bp = 8000;
  /* System liquidity is injected only when explicitly configured. */
  g_cfg.galactic_exchange_liquidity_credits = 0;
  g_cfg.shipyard_require_cargo_fit = 1;
  g_cfg.shipyard_require_fighters_fit = 1;
  g_cfg.shipyard_require_shields_fit = 1;
  g_cfg.shipyard_require_hardware_compat = 1;
  g_cfg.shipyard_tax_bp = 1000;
  g_cfg.planet_market_buy_order_expiry_seconds = 86400;
  g_cfg.photon_effect_duration_seconds = 600;
  g_cfg.planet_detonation_fuse_seconds = 60;
  g_cfg.planet_detonation_disarm_percent = 25;
  g_cfg.planet_detonation_alignment_penalty = 50;
  g_cfg.toll_fighter_rate = 1;
  g_cfg.illegal_allowed_neutral = 1;
  g_cfg.illegal_min_experience = 400;
  /* --- Internal / Other defaults --- */
  g_cfg.engine.tick_ms = 50;
  g_cfg.engine.daily_align_sec = 0;
  g_cfg.batching.event_batch = 128;
  g_cfg.batching.command_batch = 64;
  g_cfg.batching.broadcast_batch = 128;
  g_cfg.priorities.default_command_weight = 100;
  g_cfg.priorities.default_event_weight = 100;
  snprintf (g_cfg.s2s.transport, sizeof g_cfg.s2s.transport, "tcp");
  snprintf (g_cfg.s2s.tcp_host, sizeof g_cfg.s2s.tcp_host, "127.0.0.1");
  g_cfg.s2s.frame_size_limit = 8 * 1024 * 1024;
  g_cfg.safety.connect_ms = 1500;
  g_cfg.safety.handshake_ms = 1500;
  g_cfg.safety.rpc_ms = 5000;
  g_cfg.safety.backoff_initial_ms = 100;
  g_cfg.safety.backoff_max_ms = 2000;
  g_cfg.safety.backoff_factor = 2.0;
  g_cfg.secrets.key_id[0] = '\0';
  g_cfg.secrets.key_len = 0;
  // Limpet Mine Configuration Defaults
  g_cfg.mines.limpet.enabled = true;
  g_cfg.mines.limpet.fedspace_allowed = false;
  g_cfg.mines.limpet.msl_allowed = false;
  g_cfg.mines.limpet.per_sector_cap = 250;
  g_cfg.mines.limpet.max_per_ship = 1;
  g_cfg.mines.limpet.allow_multi_owner = false;
  g_cfg.mines.limpet.limpet_ttl_days = 7;
  g_cfg.mines.limpet.scrub_cost = 5000;
  // Death Configuration Defaults (from design brief)
  g_cfg.death.max_per_day = 2;
  g_cfg.death.xp_loss_flat = 100;
  g_cfg.death.xp_loss_percent = 0;
  snprintf (g_cfg.death.drop_cargo, sizeof (g_cfg.death.drop_cargo), "all");
  snprintf (g_cfg.death.drop_credits_mode,
	    sizeof (g_cfg.death.drop_credits_mode), "all_ship");
  g_cfg.death.big_sleep_duration_seconds = 86400;
  g_cfg.death.big_sleep_clear_xp_below = 0;
  snprintf (g_cfg.death.escape_pod_spawn_mode,
	    sizeof (g_cfg.death.escape_pod_spawn_mode), "safe_path");
  // Combat Configuration Defaults
  g_cfg.combat.turn_cost = 1;
  g_cfg.combat.base_hit = 1.0;
  g_cfg.combat.offense_coeff = 1.0;
  g_cfg.combat.defense_coeff = 1.0;
  g_cfg.combat.flee.engine_weight = 1.0;
  g_cfg.combat.flee.mass_weight = 1.0;
  // Shield Regen Defaults
  g_cfg.regen.enabled = true;
  g_cfg.regen.shield_rate_pct_per_tick = 0.05;
  g_cfg.regen.tick_seconds = 60;
  /* Phase 4: Ship Types Defaults */
  snprintf (g_cfg.starter_shiptype_name, sizeof g_cfg.starter_shiptype_name, "Scout Marauder");
  // TLS Defaults
  g_cfg.tls_enabled = 0;
  g_cfg.tls_required = 0;
  g_cfg.tls_cert_path[0] = '\0';
  g_cfg.tls_key_path[0] = '\0';
}


typedef enum
{
  CFG_T_INT,
  CFG_T_BOOL,
  CFG_T_STRING,
  CFG_T_DOUBLE
} cfg_type_t;


static int
cfg_parse_double (const char *val_str, const char *type_str, double *out)
{
  if (strcmp (type_str, "double") != 0)
    {
      return -1;
    }
  char *endptr;


  errno = 0;
  double val = strtod (val_str, &endptr);


  if (errno != 0 || endptr == val_str || *endptr != '\0')
    {
      return -1;
    }
  *out = val;
  return 0;
}


static int
cfg_parse_int (const char *val_str, const char *type_str, int *out)
{
  if (strcmp (type_str, "int") != 0 && strcmp (type_str, "bool") != 0)
    {
      return -1;
    }
  char *endptr;


  errno = 0;
  long val = strtol (val_str, &endptr, 10);


  if (errno != 0 || endptr == val_str || *endptr != '\0')
    {
      return -1;
    }
  *out = (int) val;
  return 0;
}


static int
cfg_parse_int64 (const char *val_str, const char *type_str, int64_t *out)
{
  /* Treat as 'int' type from DB perspective, but parse to int64 */
  if (strcmp (type_str, "int") != 0)
    {
      return -1;
    }
  char *endptr;


  errno = 0;
  long long val = strtoll (val_str,
			   &endptr,
			   10);


  if (errno != 0 || endptr == val_str || *endptr != '\0')
    {
      return -1;
    }
  *out = (int64_t) val;
  return 0;
}


static int
validate_cfg (void)
{
  if (g_cfg.engine.tick_ms < 1)
    {
      LOGE ("ERROR config: engine.tick_ms must be >= 1 (got %d)\n",
	    g_cfg.engine.tick_ms);
      return 0;
    }
  if (strcasecmp (g_cfg.s2s.transport, "uds") != 0
      && strcasecmp (g_cfg.s2s.transport, "tcp") != 0)
    {
      LOGE
	("ERROR config: s2s.transport must be one of [uds|tcp] (got \"%s\")\n",
	 g_cfg.s2s.transport);
      return 0;
    }
  if (!strcasecmp (g_cfg.s2s.transport, "uds")
      && g_cfg.s2s.uds_path[0] == '\0')
    {
      LOGE ("ERROR config: s2s.uds_path required when s2s.transport=uds\n");
      return 0;
    }
  if (!strcasecmp (g_cfg.s2s.transport, "tcp") &&
      (g_cfg.s2s.tcp_host[0] == '\0' || g_cfg.s2s.tcp_port <= 0))
    {
      LOGE
	("ERROR config: s2s.tcp_host/tcp_port required when s2s.transport=tcp\n");
      return 0;
    }
  if (g_cfg.s2s.frame_size_limit > 8 * 1024 * 1024)
    {
      LOGE ("ERROR config: s2s.frame_size_limit exceeds 8 MiB (%d)\n",
	    g_cfg.s2s.frame_size_limit);
      return 0;
    }
  struct in_addr bind_addr;
  if (inet_pton (AF_INET, g_cfg.server_bind_address, &bind_addr) != 1)
    {
      LOGE ("ERROR config: server_bind_address must be a valid IPv4 address.\n");
      return 0;
    }
  if (g_cfg.server_port < 1 || g_cfg.server_port > 65535
      || g_cfg.server_max_connections < 1
      || g_cfg.server_max_connections > 10000
      || g_cfg.server_max_request_bytes < 256
      || g_cfg.server_max_request_bytes > 1048576
      || g_cfg.server_request_timeout_ms < 100
      || g_cfg.server_request_timeout_ms > 300000
      || g_cfg.server_requests_per_minute < 1
      || g_cfg.server_requests_per_minute > 100000)
    {
      LOGE ("ERROR config: invalid network security limits.\n");
      return 0;
    }
  if (g_cfg.tls_required && !g_cfg.tls_enabled)
    {
      LOGE ("ERROR config: tls_required needs tls_enabled.\n");
      return 0;
    }
  return 1;
}


/* --------- exported API --------- */
void
print_effective_config_redacted (void)
{
  printf ("INFO config: effective (secrets redacted)\n");
  printf ("{\"engine\":{\"tick_ms\":%d,\"daily_align_sec\":%d},",
	  g_cfg.engine.tick_ms, g_cfg.engine.daily_align_sec);
  printf
    ("\"batching\":{\"event_batch\":%d,\"command_batch\":%d,\"broadcast_batch\":%d},",
     g_cfg.batching.event_batch,
     g_cfg.batching.command_batch, g_cfg.batching.broadcast_batch);
  printf
    ("\"priorities\":{\"default_command_weight\":%d,\"default_event_weight\":%d},",
     g_cfg.priorities.default_command_weight,
     g_cfg.priorities.default_event_weight);
  printf
    ("\"s2s\":{\"transport\":\"%s\",\"uds_path\":\"%s\",\"tcp_host\":\"%s\",\"tcp_port\":%d,\"frame_size_limit\":%d},",
     g_cfg.s2s.transport,
     g_cfg.s2s.uds_path,
     g_cfg.s2s.tcp_host, g_cfg.s2s.tcp_port, g_cfg.s2s.frame_size_limit);
  printf ("\"safety\":{\"connect_ms\":%d,\"handshake_ms\":%d,\"rpc_ms\":%d,"
	  "\"backoff_initial_ms\":%d,\"backoff_max_ms\":%d,\"backoff_factor\":%.2f},",
	  g_cfg.safety.connect_ms,
	  g_cfg.safety.handshake_ms,
	  g_cfg.safety.rpc_ms,
	  g_cfg.safety.backoff_initial_ms,
	  g_cfg.safety.backoff_max_ms, g_cfg.safety.backoff_factor);
  printf ("\"secrets\":{\"key_id\":\"%s\",\"hmac\":\"********\"}}",
	  g_cfg.secrets.key_id[0] ? "********" : "");
  printf (",\"mines\":{\"limpet\":{"
	  "\"enabled\":%s,"
	  "\"fedspace_allowed\":%s,"
	  "\"msl_allowed\":%s,"
	  "\"per_sector_cap\":%d,"
	  "\"max_per_ship\":%d,"
	  "\"allow_multi_owner\":%s,"
	  "\"scrub_cost\":%d}}}",
	  g_cfg.mines.limpet.enabled ? "true" : "false",
	  g_cfg.mines.limpet.fedspace_allowed ? "true" : "false",
	  g_cfg.mines.limpet.msl_allowed ? "true" : "false",
	  g_cfg.mines.limpet.per_sector_cap,
	  g_cfg.mines.limpet.max_per_ship,
	  g_cfg.mines.limpet.allow_multi_owner ? "true" : "false",
	  g_cfg.mines.limpet.scrub_cost);
  // New death config printing
  printf (",\"death\":{"
	  "\"max_per_day\":%d,"
	  "\"xp_loss_flat\":%d,"
	  "\"xp_loss_percent\":%d,"
	  "\"drop_cargo\":\"%s\","
	  "\"drop_credits_mode\":\"%s\","
	  "\"big_sleep_duration_seconds\":%d,"
	  "\"big_sleep_clear_xp_below\":%d,"
	  "\"escape_pod_spawn_mode\":\"%s\"}}",
	  g_cfg.death.max_per_day,
	  g_cfg.death.xp_loss_flat,
	  g_cfg.death.xp_loss_percent,
	  g_cfg.death.drop_cargo,
	  g_cfg.death.drop_credits_mode,
	  g_cfg.death.big_sleep_duration_seconds,
	  g_cfg.death.big_sleep_clear_xp_below,
	  g_cfg.death.escape_pod_spawn_mode);
  printf (",\"combat\":{"
	  "\"turn_cost\":%d,"
	  "\"base_hit\":%.2f,"
	  "\"offense_coeff\":%.2f,"
	  "\"defense_coeff\":%.2f}}",
	  g_cfg.combat.turn_cost,
	  g_cfg.combat.base_hit,
	  g_cfg.combat.offense_coeff, g_cfg.combat.defense_coeff);
  printf (",\"regen\":{"
	  "\"enabled\":%s,"
	  "\"rate\":%.2f,"
	  "\"tick\":%d}}",
	  g_cfg.regen.enabled ? "true" : "false",
	  g_cfg.regen.shield_rate_pct_per_tick, g_cfg.regen.tick_seconds);
  printf ("\n");
}


int
xp_align_config_reload (db_t *db)
{
  (void) db;			// Unused now as we are using defaults until schema supports XP config
  // Set sensible defaults directly since config table doesn't have these keys
  g_xp_align.trade_xp_ratio = 10;
  g_xp_align.ship_destroy_xp_multiplier = 2;
  g_xp_align.illegal_base_align_divisor = 50000;
  g_xp_align.illegal_align_factor_good = 2.0;
  g_xp_align.illegal_align_factor_evil = 0.25;
  LOGI
    ("XP/Alignment config loaded (defaults): trade_xp_ratio=%d, ship_destroy_xp_multiplier=%d, "
     "illegal_base_align_divisor=%d, illegal_align_factor_good=%.2f, illegal_align_factor_evil=%.2f",
     g_xp_align.trade_xp_ratio,
     g_xp_align.ship_destroy_xp_multiplier,
     g_xp_align.illegal_base_align_divisor,
     g_xp_align.illegal_align_factor_good,
     g_xp_align.illegal_align_factor_evil);
  return 0;
}


static void
apply_db (db_t *db)
{
  db_res_t *res = NULL;
  db_error_t err;
  /* New Key-Value-Type Query */
  if (repo_config_get_all (db, &res) == 0)
    {
      while (db_res_step (res, &err))
	{
	  const char *key = db_res_col_text (res, 0, &err);
	  const char *val = db_res_col_text (res, 1, &err);
	  const char *type = db_res_col_text (res,
					      2,
					      &err);
	  /* ... logic ... */


	  if (!key || !val || !type)
	    {
	      continue;
	    }
	  /* --- Map keys to g_cfg fields --- */
	  /* Integers */
	  if (strcmp (key, "turnsperday") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.turnsperday);
	    }
	  else if (strcmp (key, "combat.turn_cost") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.combat.turn_cost);
	    }
	  else if (strcmp (key, "combat.base_hit") == 0)
	    {
	      cfg_parse_double (val, type, &g_cfg.combat.base_hit);
	    }
	  else if (strcmp (key, "combat.offense_coeff") == 0)
	    {
	      cfg_parse_double (val, type, &g_cfg.combat.offense_coeff);
	    }
	  else if (strcmp (key, "combat.defense_coeff") == 0)
	    {
	      cfg_parse_double (val, type, &g_cfg.combat.defense_coeff);
	    }
	  else if (strcmp (key, "combat.flee.engine_weight") == 0)
	    {
	      cfg_parse_double (val, type, &g_cfg.combat.flee.engine_weight);
	    }
	  else if (strcmp (key, "combat.flee.mass_weight") == 0)
	    {
	      cfg_parse_double (val, type, &g_cfg.combat.flee.mass_weight);
	    }
	  else if (strcmp (key, "regen.enabled") == 0)
	    {
	      int tmp;


	      if (cfg_parse_int (val, type, &tmp) == 0)
		{
		  g_cfg.regen.enabled = tmp;
		}
	    }
	  else if (strcmp (key, "regen.shield_rate_pct_per_tick") == 0)
	    {
	      cfg_parse_double (val, type,
				&g_cfg.regen.shield_rate_pct_per_tick);
	    }
	  else if (strcmp (key, "regen.tick_seconds") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.regen.tick_seconds);
	    }
	  else if (strcmp (key, "maxwarps_per_sector") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.maxwarps_per_sector);
	    }
	  else if (strcmp (key, "startingcredits") == 0)
	    {
	      cfg_parse_int64 (val, type, &g_cfg.startingcredits);	/* int64 */
	    }
	  else if (strcmp (key, "startingfighters") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.startingfighters);
	    }
	  else if (strcmp (key, "startingholds") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.startingholds);
	    }
	  else if (strcmp (key, "processinterval") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.engine.processinterval);
	    }
	  else if (strcmp (key, "autosave") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.autosave);
	    }
	  else if (strcmp (key, "max_ports") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.max_ports);
	    }
	  else if (strcmp (key, "max_planets_per_sector") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.max_planets_per_sector);
	    }
	  else if (strcmp (key, "max_total_planets") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.max_total_planets);
	    }
	  else if (strcmp (key, "max_citadel_level") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.max_citadel_level);
	    }
	  else if (strcmp (key, "number_of_planet_types") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.number_of_planet_types);
	    }
	  else if (strcmp (key, "max_ship_name_length") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.max_ship_name_length);
	    }
	  else if (strcmp (key, "ship_type_count") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.ship_type_count);
	    }
	  else if (strcmp (key, "hash_length") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.hash_length);
	    }
	  else if (strcmp (key, "default_nodes") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.default_nodes);
	    }
	  else if (strcmp (key, "buff_size") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.buff_size);
	    }
	  else if (strcmp (key, "max_name_length") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.max_name_length);
	    }
	  else if (strcmp (key, "planet_type_count") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.planet_type_count);
	    }
	  else if (strcmp (key, "server_port") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.server_port);
	    }
	  else if (strcmp (key, "server_bind_address") == 0)
	    {
	      snprintf (g_cfg.server_bind_address,
	                sizeof g_cfg.server_bind_address, "%s", val);
	    }
	  else if (strcmp (key, "server_max_connections") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.server_max_connections);
	    }
	  else if (strcmp (key, "server_max_request_bytes") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.server_max_request_bytes);
	    }
	  else if (strcmp (key, "server_request_timeout_ms") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.server_request_timeout_ms);
	    }
	  else if (strcmp (key, "server_requests_per_minute") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.server_requests_per_minute);
	    }
	  else if (strcmp (key, "s2s_port") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.s2s.tcp_port);
	    }
	  else if (strcmp (key, "bank_alert_threshold_player") == 0)
	    {
	      cfg_parse_int64 (val, type, &g_cfg.bank_alert_threshold_player);	/* int64 */
	    }
	  else if (strcmp (key, "bank_alert_threshold_corp") == 0)
	    {
	      cfg_parse_int64 (val, type, &g_cfg.bank_alert_threshold_corp);	/* int64 */
	    }
	  else if (strcmp (key, "corporation_creation_fee") == 0)
	    {
	      cfg_parse_int64 (val, type, &g_cfg.corporation_creation_fee);	/* int64 */
	    }
	  /* Genesis */
	  else if (strcmp (key, "genesis_enabled") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.genesis_enabled);
	    }
	  else if (strcmp (key, "genesis_block_at_cap") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.genesis_block_at_cap);
	    }
	  else if (strcmp (key, "genesis_navhaz_delta") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.genesis_navhaz_delta);
	    }
	  else if (strcmp (key, "genesis_class_weight_M") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.genesis_class_weight_M);
	    }
	  else if (strcmp (key, "genesis_class_weight_K") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.genesis_class_weight_K);
	    }
	  else if (strcmp (key, "genesis_class_weight_O") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.genesis_class_weight_O);
	    }
	  else if (strcmp (key, "genesis_class_weight_L") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.genesis_class_weight_L);
	    }
	  else if (strcmp (key, "genesis_class_weight_C") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.genesis_class_weight_C);
	    }
	  else if (strcmp (key, "genesis_class_weight_H") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.genesis_class_weight_H);
	    }
	  else if (strcmp (key, "genesis_class_weight_U") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.genesis_class_weight_U);
	    }
	  /* Shipyard */
	  else if (strcmp (key, "shipyard_enabled") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.shipyard_enabled);
	    }
          else if (strcmp (key, "shipyard_trade_in_factor_bp") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.shipyard_trade_in_factor_bp);
	    }
          else if (strcmp (key, "shipyard_sale_factor_bp") == 0)
	    {
	      int sale_factor = 6000;
	      cfg_parse_int (val, type, &sale_factor);
	      if (sale_factor >= 0 && sale_factor <= 10000)
	        g_cfg.shipyard_sale_factor_bp = sale_factor;
	      else
	        LOGW ("[config] Invalid shipyard sale factor; using 6000 basis points.");
	    }
          else if (strcmp (key, "galactic_exchange_liquidity_credits") == 0)
            {
              int64_t liquidity = 0;
              cfg_parse_int64 (val, type, &liquidity);
              if (liquidity >= 0)
                g_cfg.galactic_exchange_liquidity_credits = liquidity;
              else
                LOGW ("[config] Invalid Exchange liquidity; using zero.");
            }
          else if (strcmp (key, "shipyard_used_resale_factor_bp") == 0)
            {
              int factor = 8000;
              cfg_parse_int (val, type, &factor);
              if (factor >= 0 && factor <= 10000)
                g_cfg.shipyard_used_resale_factor_bp = factor;
              else
                LOGW ("[config] Invalid used hull resale factor; using 8000 basis points.");
            }
	  else if (strcmp (key, "shipyard_require_cargo_fit") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.shipyard_require_cargo_fit);
	    }
	  else if (strcmp (key, "shipyard_require_fighters_fit") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.shipyard_require_fighters_fit);
	    }
	  else if (strcmp (key, "shipyard_require_shields_fit") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.shipyard_require_shields_fit);
	    }
	  else if (strcmp (key, "shipyard_require_hardware_compat") == 0)
	    {
	      cfg_parse_int (val, type,
			     &g_cfg.shipyard_require_hardware_compat);
	    }
	  else if (strcmp (key, "shipyard_tax_bp") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.shipyard_tax_bp);
	    }
	  else if (strcmp (key, "planet_market.buy_order_expiry_seconds") == 0)
	    {
	      int expiry = 86400;
	      cfg_parse_int (val, type, &expiry);
	      if (expiry >= 60 && expiry <= 604800)
	        g_cfg.planet_market_buy_order_expiry_seconds = expiry;
	      else
	        LOGW ("[config] Invalid planet market buy order expiry; using 86400 seconds.");
	    }
          else if (strcmp (key, "combat.photon_effect_duration_seconds") == 0)
            {
              int duration = 600;
              cfg_parse_int (val, type, &duration);
              if (duration >= 1 && duration <= 86400)
                g_cfg.photon_effect_duration_seconds = duration;
              else
                LOGW ("[config] Invalid photon effect duration; using 600 seconds.");
            }
          else if (strcmp (key, "planet.detonation_fuse_seconds") == 0)
            {
              int seconds = 60;
              cfg_parse_int (val, type, &seconds);
              if (seconds >= 1 && seconds <= 86400)
                g_cfg.planet_detonation_fuse_seconds = seconds;
              else
                LOGW ("[config] Invalid planet detonation fuse; using 60 seconds.");
            }
          else if (strcmp (key, "planet.detonation_disarm_percent") == 0)
            {
              int percent = 25;
              cfg_parse_int (val, type, &percent);
              if (percent >= 0 && percent <= 100)
                g_cfg.planet_detonation_disarm_percent = percent;
              else
                LOGW ("[config] Invalid planet disarm probability; using 25 percent.");
            }
          else if (strcmp (key, "planet.detonation_alignment_penalty") == 0)
            {
              int penalty = 50;
              cfg_parse_int (val, type, &penalty);
              if (penalty >= 0 && penalty <= 1000000)
                g_cfg.planet_detonation_alignment_penalty = penalty;
              else
                LOGW ("[config] Invalid planet detonation alignment penalty; using 50.");
            }
	  else if (strcmp (key, "combat.toll_credits_per_fighter") == 0)
	    {
	      int rate = 1;
	      cfg_parse_int (val, type, &rate);
	      if (rate >= 0 && rate <= 1000000)
	        g_cfg.toll_fighter_rate = rate;
	      else
	        LOGW ("[config] Invalid toll fighter rate; using 1 credit.");
	    }
	  else if (strcmp (key, "illegal_allowed_neutral") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.illegal_allowed_neutral);
	    }
	  else if (strcmp (key, "illegal_min_experience") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.illegal_min_experience);
	    }
	  else if (strcmp (key, "max_cloak_duration") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.death.max_cloak_duration);
	    }
	  else if (strcmp (key, "neutral_band") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.combat.neutral_band);
	    }
	  /* --- NEW KEYS --- */
	  else if (strcmp (key, "num_sectors") == 0 || strcmp (key, "sectors") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.num_sectors);
	    }
	  else if (strcmp (key, "density") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.density);
	    }
	  else if (strcmp (key, "port_ratio") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.port_ratio);
	    }
	  else if (strcmp (key, "planet_ratio") == 0)
	    {
	      cfg_parse_double (val, type, &g_cfg.planet_ratio);
	    }
	  else if (strcmp (key, "port_size") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.port_size);
	    }
	  else if (strcmp (key, "tech_level") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.tech_level);
	    }
	  else if (strcmp (key, "port_credits") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.port_credits);
	    }
	  else if (strcmp (key, "min_tunnels") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.min_tunnels);
	    }
	  else if (strcmp (key, "min_tunnel_len") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.min_tunnel_len);
	    }
	  else if (strcmp (key, "limpet_ttl_days") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.mines.limpet.limpet_ttl_days);
	    }
	  else if (strcmp (key, "death.escape_pod_shiptype_id") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.escape_pod_shiptype_id);
	    }
	  else if (strcmp (key, "planet_treasury_interest_rate_bps") == 0)
	    {
	      cfg_parse_int (val, type,
			     &g_cfg.planet_treasury_interest_rate_bps);
	    }
	  else if (strcmp (key, "bank_min_balance_for_interest") == 0)
	    {
	      cfg_parse_int64 (val, type,
			       &g_cfg.bank_min_balance_for_interest);
	    }
	  else if (strcmp (key, "bank_max_daily_interest_per_account") == 0)
	    {
	      cfg_parse_int64 (val, type,
			       &g_cfg.bank_max_daily_interest_per_account);
	    }
	  else if (strcmp (key, "planet.slave_unrest_interval_days") == 0)
	    {
	      int64_t setting = 0;
	      if (cfg_parse_int64 (val, type, &setting) == 0 && setting >= 0)
		g_cfg.planet_slave_unrest_interval_days = setting;
	    }
	  else if (strcmp (key, "planet.slave_unrest_stoppage_cycles") == 0)
	    {
	      int64_t setting = 0;
	      if (cfg_parse_int64 (val, type, &setting) == 0 && setting >= 0)
		g_cfg.planet_slave_unrest_stoppage_cycles = setting;
	    }
	  else if (strcmp (key, "planet.slave_unrest_population_loss_percent") == 0)
	    {
	      int64_t setting = 0;
	      if (cfg_parse_int64 (val, type, &setting) == 0
                  && setting >= 0 && setting <= 100)
		g_cfg.planet_slave_unrest_population_loss_percent = setting;
	    }
	  else if (strcmp (key, "starter_shiptype_name") == 0)
	    {
	      snprintf (g_cfg.starter_shiptype_name, sizeof (g_cfg.starter_shiptype_name), "%s", val);
	    }
	  else if (strcmp (key, "tls_enabled") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.tls_enabled);
	    }
	  else if (strcmp (key, "tls_required") == 0)
	    {
	      cfg_parse_int (val, type, &g_cfg.tls_required);
	    }
	  else if (strcmp (key, "tls_cert_path") == 0)
	    {
	      snprintf (g_cfg.tls_cert_path, sizeof (g_cfg.tls_cert_path), "%s", val);
	    }
	  else if (strcmp (key, "tls_key_path") == 0)
	    {
	      snprintf (g_cfg.tls_key_path, sizeof (g_cfg.tls_key_path), "%s", val);
	    }
	  /* Log unknown keys as debug (ignore) */
	  else
	    {
	      LOGD ("[config] Unknown key in DB: '%s' (type=%s, val=%s)",
		    key, type, val);
	    }
	}
      db_res_finalize (res);
      LOGI ("[config] Configuration loaded from Key-Value-Type table.");
    }
  else
    {
      LOGW ("[config] Failed to prepare config query: %s", err.message);
    }

  // Secrets loading
  if (repo_config_get_default_s2s_key (db, &res) == 0)
    {
      if (db_res_step (res, &err))
	{
	  const char *kid = db_res_col_text (res, 0, &err);


	  snprintf (g_cfg.secrets.key_id,
		    sizeof g_cfg.secrets.key_id, "%s", kid ? kid : "");
	}
      db_res_finalize (res);
    }
}


static void
apply_env (void)
{
  const char *value = getenv ("TWCLONE_LISTEN_ADDRESS");
  if (value && *value && strlen (value) < sizeof g_cfg.server_bind_address)
    snprintf (g_cfg.server_bind_address, sizeof g_cfg.server_bind_address,
              "%s", value);
  value = getenv ("TWCLONE_LISTEN_PORT");
  if (value && *value)
    cfg_parse_int (value, "int", &g_cfg.server_port);
  value = getenv ("TWCLONE_MAX_CONNECTIONS");
  if (value && *value)
    cfg_parse_int (value, "int", &g_cfg.server_max_connections);
  value = getenv ("TWCLONE_MAX_REQUEST_BYTES");
  if (value && *value)
    cfg_parse_int (value, "int", &g_cfg.server_max_request_bytes);
  value = getenv ("TWCLONE_REQUEST_TIMEOUT_MS");
  if (value && *value)
    cfg_parse_int (value, "int", &g_cfg.server_request_timeout_ms);
  value = getenv ("TWCLONE_REQUESTS_PER_MINUTE");
  if (value && *value)
    cfg_parse_int (value, "int", &g_cfg.server_requests_per_minute);
  value = getenv ("TWCLONE_TLS_ENABLED");
  if (value && *value)
    cfg_parse_int (value, "int", &g_cfg.tls_enabled);
  value = getenv ("TWCLONE_TLS_REQUIRED");
  if (value && *value)
    cfg_parse_int (value, "int", &g_cfg.tls_required);
  value = getenv ("TWCLONE_TLS_CERT_PATH");
  if (value && strlen (value) < sizeof g_cfg.tls_cert_path)
    snprintf (g_cfg.tls_cert_path, sizeof g_cfg.tls_cert_path, "%s", value);
  value = getenv ("TWCLONE_TLS_KEY_PATH");
  if (value && strlen (value) < sizeof g_cfg.tls_key_path)
    snprintf (g_cfg.tls_key_path, sizeof g_cfg.tls_key_path, "%s", value);
}


int
load_bootstrap_config (const char *filename)
{
  json_error_t error;
  json_t *root = json_load_file (filename, 0, &error);
  if (!root)
    {
      LOGE ("Failed to load bootstrap config '%s': %s (line %d)",
	    filename, error.text, error.line);
      return -1;
    }

  const char *backend = json_string_value (json_object_get (root, "backend"));
  const char *app_conn_tmpl =
    json_string_value (json_object_get (root, "app"));
  const char *app_conn_env = getenv ("TWCLONE_DB_APP_CONNINFO");
  if (app_conn_env && *app_conn_env)
    app_conn_tmpl = app_conn_env;
  const char *db_name = json_string_value (json_object_get (root, "db"));

  if (backend && strcasecmp (backend, "postgres") != 0
      && strcasecmp (backend, "postgresql") != 0
      && strcasecmp (backend, "mysql") != 0
      && strcasecmp (backend, "mariadb") != 0)
    {
      LOGE ("Unsupported bootstrap database backend '%s'.", backend);
      json_decref (root);
      return -1;
    }

  snprintf (g_cfg.db_backend, sizeof (g_cfg.db_backend), "%s",
            backend && (strcasecmp (backend, "mysql") == 0
                        || strcasecmp (backend, "mariadb") == 0)
              ? "mysql" : "postgres");

  if (backend && (strcasecmp (backend, "mysql") == 0
                  || strcasecmp (backend, "mariadb") == 0))
    {
      const char *host = json_string_value (json_object_get (root, "mysql_host"));
      const char *user = json_string_value (json_object_get (root, "mysql_user"));
      const char *password = json_string_value (json_object_get (root, "mysql_password"));
      const char *socket = json_string_value (json_object_get (root, "mysql_unix_socket"));
      json_t *port = json_object_get (root, "mysql_port");

      if (!host || !*host || !user || !*user)
        {
          LOGE ("MySQL bootstrap requires nonempty mysql_host and mysql_user.");
          json_decref (root);
          return -1;
        }
      if (strlen (host) >= sizeof (g_cfg.mysql_host)
          || strlen (user) >= sizeof (g_cfg.mysql_user)
          || (password && strlen (password) >= sizeof (g_cfg.mysql_password))
          || (socket && strlen (socket) >= sizeof (g_cfg.mysql_unix_socket)))
        {
          LOGE ("A MySQL bootstrap setting exceeds its supported length.");
          json_decref (root);
          return -1;
        }
      if (!db_name || !*db_name)
        db_name = json_string_value (json_object_get (root, "mysql_database"));
      if (!db_name || !*db_name)
        {
          LOGE ("MySQL bootstrap requires 'db' or 'mysql_database'.");
          json_decref (root);
          return -1;
        }
      if (strlen (db_name) >= sizeof (g_cfg.mysql_database))
        {
          LOGE ("MySQL database name exceeds its supported length.");
          json_decref (root);
          return -1;
        }
      if (port && (!json_is_integer (port) || json_integer_value (port) < 0
                   || json_integer_value (port) > 65535))
        {
          LOGE ("mysql_port must be an integer between 0 and 65535.");
          json_decref (root);
          return -1;
        }
      snprintf (g_cfg.mysql_host, sizeof (g_cfg.mysql_host), "%s", host);
      snprintf (g_cfg.mysql_user, sizeof (g_cfg.mysql_user), "%s", user);
      snprintf (g_cfg.mysql_password, sizeof (g_cfg.mysql_password), "%s",
                password ? password : "");
      snprintf (g_cfg.mysql_database, sizeof (g_cfg.mysql_database), "%s", db_name);
      if (socket)
        snprintf (g_cfg.mysql_unix_socket, sizeof (g_cfg.mysql_unix_socket), "%s", socket);
      g_cfg.mysql_port = port ? (unsigned int) json_integer_value (port) : 0;
      LOGI ("Loaded MySQL bootstrap DB config (credentials redacted).");
      json_decref (root);
      return 0;
    }

  if (!app_conn_tmpl)
    {
      LOGE ("Bootstrap config missing 'app' connection string.");
      json_decref (root);
      return -1;
    }

  if (!db_name)
    {
      db_name = "twclone";	// Default
    }

  // Perform simple replacement of %DB% with db_name
  // We assume the string is roughly "dbname=%DB% ..."
  const char *marker = "%DB%";
  const char *found = strstr (app_conn_tmpl, marker);


  if (found)
    {
      size_t prefix_len = found - app_conn_tmpl;
      size_t suffix_len = strlen (found + strlen (marker));
      size_t db_len = strlen (db_name);


      if (prefix_len + db_len + suffix_len + 1 > sizeof (g_cfg.pg_conn_str))
	{
	  LOGE ("Connection string too long.");
	  json_decref (root);
	  return -1;
	}

      memcpy (g_cfg.pg_conn_str, app_conn_tmpl, prefix_len);
      memcpy (g_cfg.pg_conn_str + prefix_len, db_name, db_len);
      memcpy (g_cfg.pg_conn_str + prefix_len + db_len,
	      found + strlen (marker), suffix_len);
      g_cfg.pg_conn_str[prefix_len + db_len + suffix_len] = '\0';
    }
  else
    {
      snprintf (g_cfg.pg_conn_str,
		sizeof (g_cfg.pg_conn_str), "%s", app_conn_tmpl);
    }

  LOGI ("Loaded bootstrap DB config: %s (redacted)", "********");	// Do not log credentials
  json_decref (root);
  return 0;
}


int
load_eng_config (void)
{
  config_set_defaults ();
  db_t *db = game_db_get_handle ();	// Initialize g_db with the correct handle


  if (db)
    {
      apply_db (db);
      xp_align_config_reload (db);	// Call to load XP/Alignment specific config
    }
  apply_env ();			// ENV overrides DB
  return validate_cfg ();
}


// exported by server_loop.c
void loop_get_supported_commands (const cmd_desc_t ** out_tbl, size_t *out_n);


/*
   static int
   resolve_current_sector_from_info (json_t *info_obj, int fallback)
   {
   if (!json_is_object (info_obj))
    return fallback;

   // Preferred flat field
   json_t *j = json_object_get (info_obj, "current_sector");
   if (json_is_integer (j))
    return (int) json_integer_value (j);

   // Common alternates
   json_t *ship = json_object_get (info_obj, "ship");
   if (json_is_object (ship))
    {
      j = json_object_get (ship, "sector_id");
      if (json_is_integer (j))
        return (int) json_integer_value (j);
    }
   json_t *player = json_object_get (info_obj, "player");
   if (json_is_object (player))
    {
      j = json_object_get (player, "sector_id");
      if (json_is_integer (j))
        return (int) json_integer_value (j);
    }
   return fallback;
   }
 */


/////////////////////////// NEW
static json_t *
make_session_hello_payload (int is_authed, int player_id, int sector_id)
{
  json_t *payload = json_object ();
  json_object_set_new (payload, "protocol_version", json_string ("1.0"));
  json_object_set_new (payload, "server_time_unix",
		       json_integer ((json_int_t) time (NULL)));
  json_object_set_new (payload, "authenticated",
		       is_authed ? json_true () : json_false ());
  if (is_authed)
    {
      json_object_set_new (payload, "player_id", json_integer (player_id));
      json_object_set_new (payload, "current_sector",
			   sector_id >
			   0 ? json_integer (sector_id) : json_null ());
    }
  else
    {
      json_object_set_new (payload, "player_id", json_null ());
      json_object_set_new (payload, "current_sector", json_null ());
    }
  /* NEW: ISO-8601 UTC timestamp for clients that prefer strings */
  char iso[32];


  iso8601_utc (iso);
  json_object_set_new (payload, "server_time", json_string (iso));
  return payload;
}


/* ---------- system.hello ---------- */
int
cmd_system_hello (client_ctx_t *ctx, json_t *root)
{
  json_t *payload = json_object ();
  json_t *limits = json_object ();


  json_object_set_new (limits, "max_frame_size",
                       json_integer (g_cfg.server_max_request_bytes));
  json_object_set_new (limits, "max_req_per_min",
                       json_integer (g_cfg.server_requests_per_minute));

  json_object_set (payload, "capabilities", g_capabilities);
  json_object_set_new (payload, "limits", limits);
  json_object_set_new (payload, "server_version",
		       json_string ("tw-server/2.0.0"));

  send_response_ok_take (ctx, root, "system.welcome", &payload);
  return 0;
}


//////////////////
// Define the handler function
int
cmd_system_capabilities (client_ctx_t *ctx, json_t *root)
{
  send_response_ok_borrow (ctx, root, "system.capabilities", g_capabilities);
  return 0;
}


/* ---------- session.ping ---------- */
int
cmd_session_ping (client_ctx_t *ctx, json_t *root)
{
  /* Echo back whatever is in data (or {}) */
  json_t *jdata = json_object_get (root, "data");
  json_t *echo =
    json_is_object (jdata) ? json_incref (jdata) : json_object ();
  send_response_ok_take (ctx, root, "session.pong", &echo);
  return 0;
}


int
cmd_session_disconnect (client_ctx_t *ctx, json_t *root)
{
  json_t *data = json_object ();
  json_object_set_new (data, "message", json_string ("Goodbye"));
  send_response_ok_take (ctx, root, "system.goodbye", &data);
  shutdown (ctx->fd, SHUT_RDWR);
  close (ctx->fd);
  return 0;			/* or break your per-connection loop appropriately */
}


struct twconfig *
config_load (void)
{
  struct twconfig *c = calloc (1, sizeof (struct twconfig));
  if (!c)
    {
      return NULL;
    }

  c->turnsperday = g_cfg.turnsperday;
  c->startingcredits = (int) g_cfg.startingcredits;
  c->startingfighters = g_cfg.startingfighters;
  c->startingholds = g_cfg.startingholds;
  c->max_ship_name_length = g_cfg.max_ship_name_length;
  c->shipyard_sale_factor_bp = g_cfg.shipyard_sale_factor_bp;
  c->galactic_exchange_liquidity_credits = g_cfg.galactic_exchange_liquidity_credits;
  c->shipyard_used_resale_factor_bp = g_cfg.shipyard_used_resale_factor_bp;
  c->photon_effect_duration_seconds = g_cfg.photon_effect_duration_seconds;
  c->toll_fighter_rate = g_cfg.toll_fighter_rate;
  /* Keep the runtime starter-ship policy in the legacy config view used by
   * player provisioning.  Without this copy, spawn_starter_ship() receives
   * an empty type name even though g_cfg has the configured value. */
  snprintf (c->starter_shiptype_name, sizeof c->starter_shiptype_name, "%s",
            g_cfg.starter_shiptype_name);
  c->max_players = 200;
  c->max_ships = 1000;
  return c;
}
