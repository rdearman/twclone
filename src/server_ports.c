/* src/server_ports.c */
#include <string.h>
#include <ctype.h>
#include <jansson.h>
#include <stdlib.h>

static int json_equal_strict (json_t *a, json_t *b);

/* V2 trade schemas require data.idempotency_key. Root and envelope metadata
 * copies remain accepted as aliases when they agree with the canonical key. */
static int
trade_get_idempotency_key (json_t *root, json_t *data, const char **key_out)
{
  json_t *meta = json_object_get (root, "meta");
  json_t *values[] = {
    json_object_get (data, "idempotency_key"),
    meta ? json_object_get (meta, "idempotency_key") : NULL,
    json_object_get (root, "idempotency_key")
  };
  const char *key = NULL;
  for (size_t i = 0; i < sizeof values / sizeof values[0]; ++i)
    {
      if (!values[i])
        continue;
      if (!json_is_string (values[i]))
        return -1;
      const char *candidate = json_string_value (values[i]);
      if (!candidate || !*candidate || strlen (candidate) > 128)
        return -1;
      if (key && strcmp (key, candidate) != 0)
        return -1;
      key = candidate;
    }
  /* The v2 trade schema requires the key in data. Other placements are
   * tolerated as aliases only when they agree with that canonical value. */
  if (!json_is_string (values[0]))
    return -1;
  *key_out = key;
  return key ? 0 : -1;
}

/* Key placement is envelope metadata, not part of the trade itself.  Store
 * and compare a normalized payload so retries remain identical when a client
 * moves the same key from the legacy data field to meta. */
static json_t *
trade_request_fingerprint (json_t *data, const char *direction)
{
  if (!json_is_object (data))
    return NULL;
  json_t *copy = json_deep_copy (data);
  if (copy)
    {
      json_object_del (copy, "idempotency_key");
      json_object_set_new (copy, "__twclone_trade_direction",
                           json_string (direction));
    }
  return copy;
}

static int
trade_fingerprint_matches (json_t *stored, json_t *incoming,
                           const char *direction, json_t *stored_response)
{
  json_t *stored_normalized = stored ? json_deep_copy (stored) : NULL;
  json_t *incoming_normalized = incoming ? json_deep_copy (incoming) : NULL;
  json_t *stored_direction = stored_normalized
    ? json_object_get (stored_normalized, "__twclone_trade_direction") : NULL;
  int has_direction = json_is_string (stored_direction);
  int direction_matches = has_direction
    ? strcmp (json_string_value (stored_direction), direction) == 0 : 0;
  if (stored_normalized)
    {
      json_object_del (stored_normalized, "idempotency_key");
      json_object_del (stored_normalized, "__twclone_trade_direction");
    }
  if (incoming_normalized)
    {
      json_object_del (incoming_normalized, "idempotency_key");
      json_object_del (incoming_normalized, "__twclone_trade_direction");
    }
  int same = stored_normalized && incoming_normalized
    && json_equal_strict (stored_normalized, incoming_normalized);
  if (same && has_direction)
    same = direction_matches;
  else if (same)
    {
      /* Rows written before direction was part of the fingerprint remain
       * replayable in their original direction. Receipt shape identifies
       * their operation without changing old persisted request records. */
      const char *receipt_field = strcmp (direction, "buy") == 0
        ? "total_cost" : "total_item_value";
      same = stored_response && json_is_object (stored_response)
        && json_object_get (stored_response, receipt_field) != NULL;
    }
  if (stored_normalized) json_decref (stored_normalized);
  if (incoming_normalized) json_decref (incoming_normalized);
  return same;
}
#include <time.h>		// For snprintf
#include <stdio.h>		// For snprintf
#include <string.h>		// For strcasecmp, strdup etc.
#include <math.h>		// For pow() function
#include <stddef.h>		// For size_t
#include <limits.h>		// For INT_MAX
/* local includes */
#include "server_ports.h"
#include "server_bank.h"
#include "server_combat.h"

#define UUID_STR_LEN 37
#define TX_TYPE_TRADE_SELL "TRADE_SELL"
#define TX_TYPE_TRADE_BUY "TRADE_BUY"

void free_trade_lines (TradeLine * lines, size_t n);

#include "db/repo/repo_database.h"
#include "db/repo/repo_ports.h"
#include "db/repo/repo_combat.h"
#include "db/repo/repo_players.h"
#include "db/repo/repo_clusters.h"
#include "db/repo/repo_commodities.h"
#include "db/repo/repo_cargo.h"
#include "db/repo/repo_trade_offers.h"
#include "db/repo/repo_port_rules.h"
#include "db/repo/repo_market_dynamic.h"
#include "repo_cmd.h"
#include "errors.h"
#include "config.h"
#include "server_envelope.h"
#include "server_cmds.h"
#include "server_ships.h"
#include "server_rules.h"
#include "server_loop.h"
#include "server_sector_notices.h"
#include "server_players.h"
#include "server_cron.h"
#include "server_log.h"
#include "common.h"
#include "globals.h"
#include "server_universe.h"
#include "repo_player_settings.h"
#include "server_clusters.h"
#include "db/db_api.h"
#include "db/sql_driver.h"
#include "game_db.h"


#ifndef UNUSED
#define UNUSED(x) (void)(x)
#endif
void idemp_fingerprint_json (json_t * obj, char out[17]);
void iso8601_utc (char out[32]);
/* Forward declarations for static helper functions */

int h_calculate_port_buy_price (db_t * db, int port_id,
				const char *commodity);
#define RULE_REFUSE(_code,_msg, \
                    _hint_json) do { send_response_refused_steal (ctx, \
                                                                  root, \
                                                                  ( \
                                                                    _code), \
                                                                  ( \
                                                                    _msg), \
                                                                  ( \
                                                                    _hint_json)); \
                                     goto refuse_buy; } while (0)
#define RULE_REFUSE_SELL(_code,_msg, \
                         _hint_json) do { send_response_refused_steal (ctx, \
                                                                       root, \
                                                                       (_code), \
                                                                       (_msg), \
                                                                       ( \
                                                                         _hint_json)); \
                                          goto refuse_sell; } while (0)

const char *commodity_to_code (db_t * db, const char *commodity);


/* Helpers */

#include <jansson.h>
#include <stdlib.h>


int
parse_trade_lines (json_t *jitems, TradeLine **out_lines, size_t *out_n)
{
  if (!out_lines || !out_n)
    {
      return -1;
    }

  *out_lines = NULL;
  *out_n = 0;

  if (!jitems || !json_is_array (jitems))
    {
      return -1;
    }

  size_t n = json_array_size (jitems);


  if (n == 0)
    {
      return -1;
    }

  TradeLine *lines = calloc (n, sizeof (*lines));


  if (!lines)
    {
      return -1;
    }

  for (size_t i = 0; i < n; i++)
    {
      json_t *it = json_array_get (jitems, i);


      if (!it || !json_is_object (it))
	{
	  free_trade_lines (lines, i);
	  return -1;
	}

      json_t *jcom = json_object_get (it, "commodity");


      if (!jcom || !json_is_string (jcom))
	{
	  free_trade_lines (lines, i);
	  return -1;
	}

      const char *com = json_string_value (jcom);


      if (!com || !*com)
	{
	  free_trade_lines (lines, i);
	  return -1;
	}

      /* quantity (buy) or amount (sell) */
      int qty = 0;
      json_t *jq = json_object_get (it, "quantity");


      if (jq && json_is_integer (jq))
	{
	  qty = (int) json_integer_value (jq);
	  lines[i].quantity = qty;
	  lines[i].amount = 0;
	}
      else
	{
	  json_t *ja = json_object_get (it, "amount");


	  if (ja && json_is_integer (ja))
	    {
	      qty = (int) json_integer_value (ja);
	      lines[i].amount = qty;
	      lines[i].quantity = 0;
	    }
	  else
	    {
	      free_trade_lines (lines, i);
	      return -1;
	    }
	}

      if (qty <= 0)
	{
	  free_trade_lines (lines, i);
	  return -1;
	}

      /* optional */
      lines[i].unit_price = 0;
      {
	json_t *jup = json_object_get (it, "unit_price");


	if (jup && json_is_integer (jup))
	  {
	    int up = (int) json_integer_value (jup);


	    if (up < 0)
	      {
		free_trade_lines (lines, i);
		return -1;
	      }
	    lines[i].unit_price = up;
	  }
      }

      lines[i].line_cost = 0;

      lines[i].commodity = strdup (com);
      if (!lines[i].commodity)
	{
	  free_trade_lines (lines, i);
	  return -1;
	}
    }

  *out_lines = lines;
  *out_n = n;
  return 0;
}


int
h_update_entity_stock (db_t *db,
		       const char *entity_type,
		       int entity_id,
		       const char *commodity_code,
		       int quantity_delta, int *new_quantity_out)
{
  int current_quantity = 0;
  /* Get current quantity (ignore error if not found, assume 0) */
  db_ports_get_stock_quantity (db, entity_type, entity_id, commodity_code,
			       &current_quantity);

  int new_quantity;
  if (__builtin_add_overflow
      (current_quantity, quantity_delta, &new_quantity))
    {
      /* Overflow: clamp to INT_MAX or 0 depending on sign */
      new_quantity = (quantity_delta > 0) ? INT_MAX : 0;
    }


  if (new_quantity < 0)
    {
      new_quantity = 0;
    }

  if (db_ports_upsert_stock
      (db, entity_type, entity_id, commodity_code, new_quantity,
       (int64_t) time (NULL)) != 0)
    {
      return -1;
    }

  if (new_quantity_out)
    {
      *new_quantity_out = new_quantity;
    }
  return 0;
}


static int
h_port_buys_commodity (db_t *db, int port_id, const char *commodity)
{
  if (!db || port_id <= 0 || !commodity || !*commodity)
    {
      return 0;
    }

  char *canonical_commodity_code = (char *) commodity_to_code (db, commodity);


  if (!canonical_commodity_code)
    {
      return 0;			/* Invalid or unsupported commodity */
    }

  int current_quantity = 0;
  int max_capacity = 0;
  bool buys = false;

  /* Enforce the generated port_trade B/S pattern as well as capacity. */
  if (db_ports_get_commodity_details
      (db, port_id, canonical_commodity_code, &current_quantity,
       &max_capacity, &buys, NULL) != 0)
    {
      free (canonical_commodity_code);
      return 0;
    }

  int can_buy = buys && current_quantity < max_capacity;

  free (canonical_commodity_code);
  return can_buy;
}


// Helper to get entity stock quantity (generic)
int
h_get_entity_stock_quantity (db_t *db,
			     const char *entity_type,
			     int entity_id,
			     const char *commodity_code, int *qty_out)
{
  if (!db || !entity_type || !*entity_type || !commodity_code ||
      !*commodity_code || !qty_out)
    {
      return ERR_DB_MISUSE;
    }

  return db_ports_get_stock_quantity (db, entity_type, entity_id,
				      commodity_code, qty_out);
}


const char *
commodity_to_code (db_t *db, const char *commodity)
{
  char *result = NULL;
  db_ports_get_commodity_code (db, commodity, &result);
  return result;
}


/////////// Player-to-player offers ///////////////////////
static json_t *
trade_offer_json (const trade_offer_t *offer)
{
  json_t *out = json_object ();
  if (!out)
    return NULL;
  json_object_set_new (out, "offer_id", json_integer (offer->offer_id));
  json_object_set_new (out, "sender_player_id",
                       json_integer (offer->sender_player_id));
  json_object_set_new (out, "recipient_player_id",
                       json_integer (offer->recipient_player_id));
  json_object_set_new (out, "commodity", json_string (offer->commodity_code));
  json_object_set_new (out, "mode", json_string (offer->mode));
  json_object_set_new (out, "quantity", json_integer (offer->quantity));
  json_object_set_new (out, "unit_price", json_integer (offer->unit_price));
  json_object_set_new (out, "status", json_string (offer->status));
  json_object_set_new (out, "created_at", json_string (offer->created_at));
  json_object_set_new (out, "expires_at", json_string (offer->expires_at));
  return out;
}

static int
trade_offer_require_auth (client_ctx_t *ctx, json_t *root)
{
  if (ctx && ctx->player_id > 0)
    return 1;
  send_response_error (ctx, root, ERR_NOT_AUTHENTICATED,
                       "Authentication required");
  return 0;
}

static void
trade_offer_send_current_state (client_ctx_t *ctx, json_t *root,
                                const char *type,
                                const trade_offer_t *offer)
{
  json_t *payload = trade_offer_json (offer);
  if (payload)
    send_response_ok_take (ctx, root, type, &payload);
  else
    send_response_error (ctx, root, ERR_SERVER_ERROR, "Out of memory");
}

int
cmd_trade_offer (client_ctx_t *ctx, json_t *root)
{
  if (!trade_offer_require_auth (ctx, root))
    return 0;
  db_t *db = game_db_get_handle ();
  json_t *data = json_object_get (root, "data");
  json_t *j_recipient = json_object_get (data, "to_player_id");
  json_t *j_commodity = json_object_get (data, "commodity");
  json_t *j_quantity = json_object_get (data, "quantity");
  json_t *j_price = json_object_get (data, "price");
  json_t *j_mode = json_object_get (data, "mode");
  json_t *j_key = json_object_get (data, "idempotency_key");
  json_t *j_ttl = json_object_get (data, "expires_in");

  if (!db || !json_is_integer (j_recipient) || !json_is_string (j_commodity)
      || !json_is_integer (j_quantity) || !json_is_integer (j_price)
      || !json_is_string (j_mode)
      || (j_key && !json_is_string (j_key))
      || (j_ttl && !json_is_integer (j_ttl)))
    {
      send_response_error (ctx, root, ERR_BAD_REQUEST,
                           "Invalid trade offer fields");
      return 0;
    }

  json_int_t recipient_raw = json_integer_value (j_recipient);
  json_int_t quantity_raw = json_integer_value (j_quantity);
  json_int_t ttl_raw = j_ttl ? json_integer_value (j_ttl) : 86400;
  if (recipient_raw <= 0 || recipient_raw > INT_MAX
      || quantity_raw <= 0 || quantity_raw > INT_MAX
      || ttl_raw < 60 || ttl_raw > 604800)
    {
      send_response_error (ctx, root, ERR_INVALID_ARG,
                           "Trade offer values are out of range");
      return 0;
    }

  int recipient_id = (int) recipient_raw;
  int quantity = (int) quantity_raw;
  int64_t unit_price = json_integer_value (j_price);
  const char *mode = json_string_value (j_mode);
  const char *commodity_input = json_string_value (j_commodity);
  const char *idempotency_key = j_key ? json_string_value (j_key) : NULL;
  char rpc_idempotency_key[128] = { 0 };
  if (!idempotency_key)
    {
      json_t *request_id = json_object_get (root, "id");
      if (json_is_string (request_id))
        snprintf (rpc_idempotency_key, sizeof rpc_idempotency_key, "rpc:%s",
                  json_string_value (request_id));
      else if (json_is_integer (request_id))
        snprintf (rpc_idempotency_key, sizeof rpc_idempotency_key, "rpc:%lld",
                  (long long) json_integer_value (request_id));
      if (rpc_idempotency_key[0])
        idempotency_key = rpc_idempotency_key;
    }
  int ttl = (int) ttl_raw;

  if (recipient_id <= 0 || recipient_id == ctx->player_id || quantity <= 0
      || unit_price < 0 || (strcmp (mode, "buy") != 0
                            && strcmp (mode, "sell") != 0)
      || strlen (commodity_input) != 3 || ttl < 60 || ttl > 604800
      || (idempotency_key && (strlen (idempotency_key) == 0
                              || strlen (idempotency_key) > 128)))
    {
      send_response_error (ctx, root, ERR_INVALID_ARG,
                           "Trade offer values are out of range");
      return 0;
    }

  char commodity[4];
  for (int i = 0; i < 3; ++i)
    commodity[i] = (char) toupper ((unsigned char) commodity_input[i]);
  commodity[3] = '\0';

  trade_offer_t offer;
  if (idempotency_key)
    {
      int existing_rc = repo_trade_offer_find_idempotent (
        db, ctx->player_id, recipient_id, commodity, mode, quantity,
        unit_price, idempotency_key, &offer);
      if (existing_rc == 0)
        {
          trade_offer_send_current_state (ctx, root,
                                          "trade.offer.created_v1", &offer);
          return 0;
        }
      if (existing_rc != ERR_DB_NOT_FOUND)
        {
          send_response_error (ctx, root,
                               existing_rc == ERR_INVALID_ARG ?
                               ERR_INVALID_ARG : ERR_SERVER_ERROR,
                               existing_rc == ERR_INVALID_ARG ?
                               "Idempotency key reused with different offer data" :
                               "Could not check trade offer idempotency");
          return 0;
        }
    }

  int exists = 0;
  if (repo_players_check_exists (db, recipient_id, &exists) != 0 || !exists)
    {
      send_response_error (ctx, root, ERR_USER_NOT_FOUND,
                           "Trade recipient not found");
      return 0;
    }

  int max_holds = -1;
  if (repo_commodities_get_max_holds_per_ship (db, commodity,
                                               &max_holds) != 0)
    {
      send_response_error (ctx, root, ERR_INVALID_ARG,
                           "Unknown commodity");
      return 0;
    }
  (void) max_holds;

  if (unit_price > 0 && quantity > LLONG_MAX / unit_price)
    {
      send_response_error (ctx, root, ERR_INVALID_ARG,
                           "Trade offer total is too large");
      return 0;
    }
  int64_t total_price = unit_price * quantity;
  int sender_ship = h_get_active_ship_id (db, ctx->player_id);
  if (sender_ship <= 0)
    {
      send_response_error (ctx, root, ERR_NO_ACTIVE_SHIP,
                           "No active ship found");
      return 0;
    }
  if (strcmp (mode, "sell") == 0)
    {
      int64_t held = 0;
      if (repo_cargo_get (db, sender_ship, commodity, &held) != 0
          || held < quantity)
        {
          send_response_error (ctx, root, ERR_BAD_STATE,
                               "Insufficient commodity cargo for offer");
          return 0;
        }
    }
  else
    {
      long long credits = 0;
      if (repo_players_get_credits (db, ctx->player_id, &credits) != 0
          || credits < total_price)
        {
          send_response_error (ctx, root, ERR_INSUFFICIENT_FUNDS,
                               "Insufficient credits for offer");
          return 0;
        }
    }

  int64_t expires_at = (int64_t) time (NULL) + ttl;
  int created = 0;
  int rc = repo_trade_offer_create (db, ctx->player_id, recipient_id,
                                   commodity, mode, quantity, unit_price,
                                   expires_at, idempotency_key, &offer,
                                   &created);
  if (rc != 0)
    {
      send_response_error (ctx, root, rc == ERR_INVALID_ARG ?
                           ERR_INVALID_ARG : ERR_SERVER_ERROR,
                           rc == ERR_INVALID_ARG ?
                           "Idempotency key reused with different offer data" :
                           "Could not create trade offer");
      return 0;
    }

  (void) created;
  trade_offer_send_current_state (ctx, root, "trade.offer.created_v1", &offer);
  return 0;
}

static int
trade_offer_settle (db_t *db, const trade_offer_t *offer)
{
  int buyer_id = strcmp (offer->mode, "sell") == 0 ?
    offer->recipient_player_id : offer->sender_player_id;
  int seller_id = strcmp (offer->mode, "sell") == 0 ?
    offer->sender_player_id : offer->recipient_player_id;
  int buyer_ship = h_get_active_ship_id (db, buyer_id);
  int seller_ship = h_get_active_ship_id (db, seller_id);
  if (buyer_ship <= 0 || seller_ship <= 0 || buyer_ship == seller_ship)
    return ERR_NO_ACTIVE_SHIP;
  int lock_rc = repo_cargo_lock_ships_for_update (db, buyer_ship, seller_ship);
  if (lock_rc != 0)
    return lock_rc;

  if (offer->quantity <= 0 || offer->unit_price < 0
      || (offer->unit_price > 0
          && offer->quantity > LLONG_MAX / offer->unit_price))
    return ERR_INVALID_ARG;
  int64_t total_price = offer->unit_price * offer->quantity;
  long long buyer_credits = 0;
  int64_t seller_cargo = 0;
  if (repo_players_get_credits (db, buyer_id, &buyer_credits) != 0
      || buyer_credits < total_price)
    return ERR_INSUFFICIENT_FUNDS;
  if (repo_cargo_get (db, seller_ship, offer->commodity_code,
                      &seller_cargo) != 0 || seller_cargo < offer->quantity)
    return ERR_BAD_STATE;

  int rc = repo_cargo_add (db, seller_ship, offer->commodity_code,
                           -offer->quantity, NULL);
  if (rc != 0)
    return rc;
  rc = repo_cargo_add (db, buyer_ship, offer->commodity_code,
                       offer->quantity, NULL);
  if (rc != 0)
    return rc;
  rc = repo_players_update_credits_safe (db, buyer_id, -total_price, NULL);
  if (rc != 0)
    return ERR_INSUFFICIENT_FUNDS;
  rc = repo_players_update_credits_safe (db, seller_id, total_price, NULL);
  return rc == 0 ? 0 : rc;
}

int
cmd_trade_accept (client_ctx_t *ctx, json_t *root)
{
  if (!trade_offer_require_auth (ctx, root))
    return 0;
  db_t *db = game_db_get_handle ();
  json_t *data = json_object_get (root, "data");
  json_t *j_id = json_object_get (data, "offer_id");
  if (!j_id)
    j_id = json_object_get (data, "trade_id");
  int64_t offer_id = json_is_integer (j_id) ? json_integer_value (j_id) : 0;
  if (!db || offer_id <= 0)
    {
      send_response_error (ctx, root, ERR_BAD_REQUEST, "offer_id required");
      return 0;
    }

  db_error_t err;
  if (!db_tx_begin (db, DB_TX_IMMEDIATE, &err))
    {
      send_response_error (ctx, root, ERR_DB_BUSY, "Could not lock offer");
      return 0;
    }
  trade_offer_t offer;
  int rc = repo_trade_offer_get (db, offer_id, 1, &offer);
  if (rc != 0)
    {
      db_tx_rollback (db, &err);
      send_response_error (ctx, root, ERR_NOT_FOUND, "Trade offer not found");
      return 0;
    }
  if (ctx->player_id != offer.recipient_player_id)
    {
      db_tx_rollback (db, &err);
      send_response_error (ctx, root, ERR_INVALID_ARG,
                           "Only the recipient can accept this offer");
      return 0;
    }
  if (strcmp (offer.status, "accepted") == 0)
    {
      db_tx_commit (db, &err);
      trade_offer_send_current_state (ctx, root,
                                     "trade.offer.accepted_v1", &offer);
      return 0;
    }
  if (strcmp (offer.status, "expired") == 0)
    {
      db_tx_commit (db, &err);
      trade_offer_send_current_state (ctx, root,
                                     "trade.offer.expired_v1", &offer);
      return 0;
    }
  if (strcmp (offer.status, "pending") != 0)
    {
      db_tx_rollback (db, &err);
      send_response_error (ctx, root, ERR_BAD_STATE,
                           "Trade offer is no longer pending");
      return 0;
    }

  int changed = 0;
  int64_t now_s = (int64_t) time (NULL);
  rc = repo_trade_offer_transition (db, offer_id, "expired", now_s, &changed);
  if (rc != 0)
    {
      db_tx_rollback (db, &err);
      send_response_error (ctx, root, ERR_SERVER_ERROR,
                           "Could not check offer expiry");
      return 0;
    }
  if (changed)
    {
      db_tx_commit (db, &err);
      snprintf (offer.status, sizeof offer.status, "expired");
      trade_offer_send_current_state (ctx, root,
                                      "trade.offer.expired_v1", &offer);
      return 0;
    }

  rc = trade_offer_settle (db, &offer);
  if (rc != 0)
    {
      db_tx_rollback (db, &err);
      send_response_error (ctx, root, rc, "Trade offer cannot be settled");
      return 0;
    }
  rc = repo_trade_offer_transition (db, offer_id, "accepted", now_s,
                                    &changed);
  if (rc != 0 || !changed)
    {
      db_tx_rollback (db, &err);
      send_response_error (ctx, root, ERR_BAD_STATE,
                           "Trade offer state changed");
      return 0;
    }
  if (!db_tx_commit (db, &err))
    {
      db_tx_rollback (db, &err);
      send_response_error (ctx, root, ERR_SERVER_ERROR,
                           "Could not commit trade settlement");
      return 0;
    }

  snprintf (offer.status, sizeof offer.status, "accepted");
  trade_offer_send_current_state (ctx, root, "trade.offer.accepted_v1",
                                  &offer);
  return 0;
}

int
cmd_trade_cancel (client_ctx_t *ctx, json_t *root)
{
  if (!trade_offer_require_auth (ctx, root))
    return 0;
  db_t *db = game_db_get_handle ();
  json_t *data = json_object_get (root, "data");
  json_t *j_id = json_object_get (data, "offer_id");
  if (!j_id)
    j_id = json_object_get (data, "trade_id");
  int64_t offer_id = json_is_integer (j_id) ? json_integer_value (j_id) : 0;
  if (!db || offer_id <= 0)
    {
      send_response_error (ctx, root, ERR_BAD_REQUEST, "offer_id required");
      return 0;
    }

  db_error_t err;
  if (!db_tx_begin (db, DB_TX_IMMEDIATE, &err))
    {
      send_response_error (ctx, root, ERR_DB_BUSY, "Could not lock offer");
      return 0;
    }
  trade_offer_t offer;
  int rc = repo_trade_offer_get (db, offer_id, 1, &offer);
  if (rc != 0)
    {
      db_tx_rollback (db, &err);
      send_response_error (ctx, root, ERR_NOT_FOUND, "Trade offer not found");
      return 0;
    }
  if (ctx->player_id != offer.sender_player_id)
    {
      db_tx_rollback (db, &err);
      send_response_error (ctx, root, ERR_INVALID_ARG,
                           "Only the sender can cancel this offer");
      return 0;
    }
  if (strcmp (offer.status, "cancelled") == 0)
    {
      db_tx_commit (db, &err);
      trade_offer_send_current_state (ctx, root,
                                      "trade.offer.cancelled_v1", &offer);
      return 0;
    }
  if (strcmp (offer.status, "expired") == 0)
    {
      db_tx_commit (db, &err);
      trade_offer_send_current_state (ctx, root,
                                     "trade.offer.expired_v1", &offer);
      return 0;
    }
  if (strcmp (offer.status, "pending") != 0)
    {
      db_tx_rollback (db, &err);
      send_response_error (ctx, root, ERR_BAD_STATE,
                           "Trade offer is no longer pending");
      return 0;
    }

  int changed = 0;
  int64_t now_s = (int64_t) time (NULL);
  rc = repo_trade_offer_transition (db, offer_id, "expired", now_s, &changed);
  if (rc != 0)
    {
      db_tx_rollback (db, &err);
      send_response_error (ctx, root, ERR_SERVER_ERROR,
                           "Could not check offer expiry");
      return 0;
    }
  if (changed)
    {
      db_tx_commit (db, &err);
      snprintf (offer.status, sizeof offer.status, "expired");
      trade_offer_send_current_state (ctx, root,
                                      "trade.offer.expired_v1", &offer);
      return 0;
    }

  rc = repo_trade_offer_transition (db, offer_id, "cancelled", now_s,
                                    &changed);
  if (rc != 0 || !changed)
    {
      db_tx_rollback (db, &err);
      send_response_error (ctx, root, ERR_BAD_STATE,
                           "Trade offer state changed");
      return 0;
    }
  if (!db_tx_commit (db, &err))
    {
      db_tx_rollback (db, &err);
      send_response_error (ctx, root, ERR_SERVER_ERROR,
                           "Could not commit offer cancellation");
      return 0;
    }

  snprintf (offer.status, sizeof offer.status, "cancelled");
  trade_offer_send_current_state (ctx, root, "trade.offer.cancelled_v1",
                                  &offer);
  return 0;
}

int
cmd_trade_offers (client_ctx_t *ctx, json_t *root)
{
  if (!trade_offer_require_auth (ctx, root))
    return 0;
  db_t *db = game_db_get_handle ();
  if (!db)
    {
      send_response_error (ctx, root, ERR_DB_BUSY, "Database unavailable");
      return 0;
    }
  trade_offer_list_t list;
  int rc = repo_trade_offer_list_for_player (db, ctx->player_id, &list);
  if (rc != 0)
    {
      send_response_error (ctx, root, rc, "Could not list player offers");
      return 0;
    }
  json_t *offers = json_array ();
  for (int i = 0; i < list.count; ++i)
    json_array_append_new (offers, trade_offer_json (&list.items[i]));
  json_t *payload = json_object ();
  json_object_set_new (payload, "offers", offers);
  send_response_ok_take (ctx, root, "trade.offers_v1", &payload);
  return 0;
}


//////////////////////////////////////////////////
// --- helpers ---------------------------------------------------------------
static int
json_equal_strict (json_t *a, json_t *b)
{
  // serialise to canonical strings to compare (simplest reliable check)
  char *sa = json_dumps (a, JSON_COMPACT | JSON_SORT_KEYS);
  char *sb = json_dumps (b, JSON_COMPACT | JSON_SORT_KEYS);
  int same = (sa && sb && strcmp (sa, sb) == 0);
  free (sa);
  free (sb);
  return same;
}


int
h_entity_calculate_sell_price (db_t *db,
			       const char *entity_type,
			       int entity_id, const char *commodity)
{
  if (strcmp (entity_type, ENTITY_TYPE_PORT) == 0)
    {
      return h_calculate_port_sell_price (db, entity_id, commodity);
    }
  return 0;			// Unknown entity
}


int
h_entity_calculate_buy_price (db_t *db,
			      const char *entity_type,
			      int entity_id, const char *commodity)
{
  if (strcmp (entity_type, ENTITY_TYPE_PORT) == 0)
    {
      return h_calculate_port_buy_price (db, entity_id, commodity);
    }
  return 0;			// Unknown entity
}


int
h_calculate_port_sell_price (db_t *db, int port_id, const char *commodity)
{
  // LOGD("h_calculate_port_sell_price: Entering with port_id=%d, commodity=%s", port_id, commodity);
  if (!db || port_id <= 0 || !commodity || !*commodity)
    {
      LOGW
	("h_calculate_port_sell_price: Invalid input: db=%p, port_id=%d, commodity=%s",
	 db, port_id, commodity);
      return 0;
    }

  /* Assume commodity is already canonical code */
  const char *canonical_commodity = commodity;

  int base_price = 0;
  int quantity = 0;
  int max_capacity = 0;
  int techlevel = 0;
  double price_elasticity = 0.0;
  double volatility_factor = 0.0;

  if (db_ports_get_price_info
      (db, port_id, canonical_commodity, &base_price, &quantity,
       &max_capacity, &techlevel, &price_elasticity, &volatility_factor) != 0)
    {
      return 0;
    }

  if (base_price <= 0)
    {
      LOGW
	("h_calculate_port_sell_price: Base price is zero or less for canonical_commodity %s at port %d",
	 canonical_commodity, port_id);
      return 0;
    }

  double price_multiplier = 1.0;


  if (max_capacity > 0)
    {
      double fill_ratio = (double) quantity / max_capacity;


      if (fill_ratio < 0.5)
	{
	  price_multiplier = 1.0 + (1.0 - fill_ratio) * price_elasticity *
	    volatility_factor;
	}
      else
	{
	  price_multiplier = 1.0 - (fill_ratio - 0.5) * price_elasticity *
	    volatility_factor;
	}
    }

  /* Adjust for techlevel (higher techlevel means better prices for the port, so higher sell price) */
  price_multiplier *= (1.0 + (techlevel - 1) * 0.05);

  int shock_bps = 10000;
  if (repo_market_shock_multiplier_bps (db, port_id, canonical_commodity,
                                         &shock_bps) == 0)
    price_multiplier *= (double) shock_bps / 10000.0;

  return (int) ceil (base_price * price_multiplier);
}


/**
 * @brief Checks if a port is selling a specific commodity.
 *
 * Uses ports.* columns:
 *   - product_ore, product_organics, product_equipment
 * A port is "selling" a commodity if product_X > 0.
 *
 * Returns:
 *   1 if selling, 0 otherwise (including errors / unknown commodity).
 */
static int
h_port_sells_commodity (db_t *db, int port_id, const char *commodity)
{
  if (!db || port_id <= 0 || !commodity || !*commodity)
    {
      return 0;
    }
  int quantity = 0;
  int max_capacity = 0;
  bool sells = false;
  int rc = db_ports_get_commodity_details (db, port_id, commodity,
                                            &quantity, &max_capacity,
                                            NULL, &sells);


  if (rc == 0 && sells && quantity > 0)
    {
      return 1;
    }
  return 0;
}


/* New Helpers for Illegal Goods and Cluster Alignment */


/**
 * @brief Checks if a commodity is marked as illegal in the commodities table.
 * @param db The database handle.
 * @param commodity_code The canonical code of the commodity.
 * @return True if the commodity is illegal, false otherwise.
 */
static bool
h_is_illegal_commodity (db_t *db, const char *commodity_code)
{
  bool illegal = false;
  db_ports_get_illegal_status (db, commodity_code, &illegal);
  return illegal;
}

/* Slave acquisition is narrower than generic illegal trading: neutral players
 * may be allowed other illegal trades by configuration, but only evil players
 * may acquire slaves under POP-02/POP-003. Fail closed if alignment cannot be
 * authoritatively resolved. */
static bool
h_player_is_evil_aligned (db_t *db, int player_id)
{
  int alignment = 0;
  int is_evil = 0;
  if (!db || player_id <= 0
      || db_player_get_alignment (db, player_id, &alignment) != 0
      || db_alignment_band_for_value (db, alignment, NULL, NULL, NULL,
                                      NULL, &is_evil, NULL, NULL) != 0)
    return false;
  return is_evil != 0;
}


static bool
h_can_trade_commodity (db_t *db,
		       int port_id, int player_id, const char *commodity_code)
{
  if (!db || port_id <= 0 || player_id <= 0 || !commodity_code)
    {
      return false;
    }

  // 1. Check if the commodity is even one a port is designed to store (e.g., no 'FOOD' in ports)
  // Use h_get_port_commodity_quantity to check if the commodity exists in entity_stock for this port
  int dummy_qty;		// No need to read the actual quantity here, just existence
  int rc_get_qty = h_get_port_commodity_quantity (db,
						  port_id,
						  commodity_code,
						  &dummy_qty);


  if (rc_get_qty != 0 && rc_get_qty != ERR_DB_NOT_FOUND)
    {
      LOGE
	("h_can_trade_commodity: Error checking commodity existence for port %d, commodity %s (rc=%d)",
	 port_id, commodity_code, rc_get_qty);
      return false;		// Error reading DB
    }

  // If not found in entity_stock, assume port doesn't trade this commodity (or it's not present)
  if (rc_get_qty == ERR_DB_NOT_FOUND)
    {
      return false;
    }

  bool illegal_commodity_status = h_is_illegal_commodity (db, commodity_code);


  LOGD
    ("h_can_trade_commodity: Port %d, Player %d, Cmd %s: illegal_commodity_status=%d",
     port_id, player_id, commodity_code, illegal_commodity_status);

  // 2. If commodity is not illegal, allow (subject to existing rules)
  if (!illegal_commodity_status)
    {
      return true;
    }

  // From here, we know it's an illegal commodity.
  int player_xp = db_get_player_xp (db, player_id);
  int minimum_illegal_xp = db_get_config_int (db, "illegal_min_experience", 400);
  if (player_xp < minimum_illegal_xp)
    {
      LOGI
	("h_can_trade_commodity: Port %d, Player %d: insufficient experience (%d < %d) for illegal trade.",
	 port_id, player_id, player_xp, minimum_illegal_xp);
      return false;
    }

  // 3. Get port's sector and its cluster alignment
  int sector_id = 0;
  if (db_ports_get_port_sector (db, port_id, &sector_id) != 0)
    {
      sector_id = 0;
    }


  if (sector_id == 0)
    {
      LOGD ("h_can_trade_commodity: Port %d not linked to a sector.",
	    port_id);
      return false;		// Port not linked to a sector?
    }

  // Check if this is a black market port (type = 10)
  // Black market ports can always trade illegal goods (with player alignment restrictions)
  db_res_t *port_type_res = NULL;
  db_error_t err = {0};
  int port_type = 0;
  
  if (db_query (db, "SELECT type FROM ports WHERE port_id = {1};",
		(db_bind_t[]){db_bind_i64 (port_id)}, 1, &port_type_res, &err) == 0
      && db_res_step (port_type_res, &err) == 0)
    {
      port_type = (int)db_res_col_i64 (port_type_res, 0, &err);
      db_res_finalize (port_type_res);
      
      if (port_type == 10)
	{
	  LOGD
	    ("h_can_trade_commodity: Port %d is a black market port, allowing illegal trade.",
	     port_id);
	  // Still need to check player alignment below
	  goto check_player_alignment;
	}
    }
  else if (port_type_res)
    {
      db_res_finalize (port_type_res);
    }

  int cluster_align_band_id = 0;


  h_get_cluster_alignment_band (db, sector_id, &cluster_align_band_id);
  int cluster_is_evil = 0;
  int cluster_is_good = 0;


  db_alignment_band_for_value (db,
			       cluster_align_band_id,
			       NULL,
			       NULL,
			       NULL,
			       &cluster_is_good,
			       &cluster_is_evil, NULL, NULL);

  LOGD
    ("h_can_trade_commodity: Port %d, Sector %d (Cluster Band %d): cluster_is_good=%d, cluster_is_evil=%d",
     port_id,
     sector_id, cluster_align_band_id, cluster_is_good, cluster_is_evil);

  // 4. Check cluster alignment for illegal trade
  if (cluster_is_good)
    {
      // Good cluster – no illegal trade
      LOGD
	("h_can_trade_commodity: Port %d, Cmd %s: Refused because cluster is good.",
	 port_id, commodity_code);
      return false;
    }

check_player_alignment:

  // 5. Check player alignment band properties
  int player_alignment = 0;	// Declare player_alignment


  db_player_get_alignment (db, player_id, &player_alignment);	// Retrieve player's raw alignment score
  int player_align_band_id = 0;
  int player_is_good = 0;
  int player_is_evil = 0;


  db_alignment_band_for_value (db,
			       player_alignment,
			       &player_align_band_id,
		       NULL, NULL, &player_is_good, &player_is_evil, NULL, NULL);


  LOGD
    ("h_can_trade_commodity: Port %d, Player %d (Alignment %d, Band %d): player_is_good=%d, player_is_evil=%d, xp=%d/%d",
     port_id,
     player_id,
     player_alignment,
     player_align_band_id, player_is_good, player_is_evil,
     player_xp, minimum_illegal_xp);

  // Good alignment is blocked; neutral and evil are handled separately below.
  if (player_is_good)
    {
      LOGI
	("h_can_trade_commodity: Port %d, Player %d, Cmd %s: Player is good-aligned. Refused illegal trade.",
	 port_id, player_id, commodity_code);
      return false;
    }

  if (!player_is_evil)
    {
      // If player is not evil (i.e., neutral), then check 'illegal_allowed_neutral' config
      if (!db_get_config_bool (db, "illegal_allowed_neutral", true))
	{
	  LOGI
	    ("h_can_trade_commodity: Port %d, Player %d, Cmd %s: Player alignment is neutral, and neutral illegal trade is disallowed. Refused.",
	     port_id, player_id, commodity_code);
	  return false;
	}
    }

  LOGI
    ("h_can_trade_commodity: Port %d, Player %d, Cmd %s: All conditions met. Allowed.",
     port_id, player_id, commodity_code);
  return true;			// Evil player in an evil cluster, trading illegal goods is permitted
}


/**
 * @brief Updates the quantity of a commodity in entity_stock for a given port.
 * @param db The SQLite database handle.
 * @param port_id The ID of the port.
 * @param commodity_code The canonical code of the commodity.
 * @param quantity_delta The amount to add or subtract from the current quantity.
 * @param new_quantity_out Pointer to an integer to store the new quantity.
 * @return 0 on success, or an SQLite error code.
 */
int
h_update_port_stock (db_t *db,
		     int port_id,
		     const char *commodity_code, int delta, int *new_qty_out)
{

  /* Port inventory is part of the trade settlement.  Do not let the
   * generic entity-stock helper silently clamp an invalid settlement: that
   * would mint cargo when a buy exceeds stock, or overfill a port when a
   * sell exceeds capacity. */
  int current_quantity = 0;
  int max_capacity = 0;
  if (db_ports_get_market_move_info (db, port_id, commodity_code,
                                     &current_quantity, &max_capacity) != 0)
    return ERR_DB_NOT_FOUND;

  int new_quantity = 0;
  if (__builtin_add_overflow (current_quantity, delta, &new_quantity)
      || new_quantity < 0 || new_quantity > max_capacity)
    return ERR_DB_CONSTRAINT;

  return h_update_entity_stock (db,
				ENTITY_TYPE_PORT,
				port_id, commodity_code, delta, new_qty_out);
}


/**
 * @brief Adjusts a port's stock for market settlement purposes.
 *
 * Explicitly enforces that the resulting quantity stays within [0, max_capacity].
 * Does NOT generate logs or messages (other than debug/error logs).
 *
 * @param db Database handle.
 * @param port_id The ID of the port.
 * @param commodity_code The canonical code of the commodity.
 * @param quantity_delta The amount to add (positive) or subtract (negative).
 * @return 0 on success, or an ERR_DB_* code (or backend-mapped err.code).
 */
int
h_market_move_port_stock (db_t *db,
			  int port_id,
			  const char *commodity_code, int quantity_delta)
{
  if (!db || port_id <= 0 || !commodity_code)
    {
      return ERR_DB_MISUSE;
    }

  if (quantity_delta == 0)
    {
      return 0;
    }
  if (quantity_delta == INT_MIN)
    return ERR_INVALID_ARG;

  /* Serialize all port capacity checks and additions on the port row. */
  int lock_rc = db_ports_lock_for_update (db, port_id);
  if (lock_rc != 0)
    return lock_rc;

  if (quantity_delta < 0)
    return db_ports_decrement_stock (db, ENTITY_TYPE_PORT, port_id,
                                     commodity_code, -quantity_delta,
                                     (int64_t) time (NULL));

  /* 1. Get current quantity and port size (for max capacity) */
  int current_quantity = 0;
  int max_capacity = 0;

  if (db_ports_get_market_move_info
      (db, port_id, commodity_code, &current_quantity, &max_capacity) != 0)
    {
      return ERR_DB_NOT_FOUND;
    }

  /* 2. Calculate new quantity with overflow and bounds checking */
  int new_quantity;
  if (__builtin_add_overflow
      (current_quantity, quantity_delta, &new_quantity))
    {
      /* Overflow: clamp based on delta direction */
      new_quantity = (quantity_delta > 0) ? INT_MAX : 0;
    }


  /* A settlement outside the port's inventory bounds is a refusal, not a
   * clamped success.  Clamping here used to grant cargo that the port did
   * not own when a buy raced or requested more than available stock. */
  if (new_quantity < 0 || new_quantity > max_capacity)
    return ERR_DB_CONSTRAINT;

  /* 3. Update DB */
  return h_update_entity_stock (db,
				ENTITY_TYPE_PORT,
				port_id,
				commodity_code,
				new_quantity - current_quantity, NULL);
}


void
free_trade_lines (TradeLine *lines, size_t n)
{
  if (!lines)
    {
      return;
    }
  for (size_t i = 0; i < n; i++)
    {
      if (lines[i].commodity)
	{
	  free (lines[i].commodity);
	  lines[i].commodity = NULL;
	}
    }
  free (lines);
}


int
cmd_trade_quote (client_ctx_t *ctx, json_t *root)
{
  db_t *db = game_db_get_handle ();
  json_t *data = json_object_get (root, "data");
  json_t *payload = NULL;
  const char *commodity = NULL;
  char *commodity_code = NULL;	/* NOTE: owned */
  int port_id = 0;
  int quantity = 0;

  if (ctx->player_id <= 0)
    {
      send_response_refused_steal (ctx, root, ERR_SECTOR_NOT_FOUND,
				   "Not authenticated", NULL);
      return 0;
    }

  if (!json_is_object (data))
    {
      send_response_error (ctx, root, 400, "Missing data object.");
      return 0;
    }

  json_t *jport_id = json_object_get (data, "port_id");


  if (json_is_integer (jport_id))
    {
      port_id = (int) json_integer_value (jport_id);
    }

  json_t *jcommodity = json_object_get (data, "commodity");


  if (json_is_string (jcommodity))
    {
      commodity = json_string_value (jcommodity);
    }

  json_t *jquantity = json_object_get (data, "quantity");


  if (json_is_integer (jquantity))
    {
      quantity = (int) json_integer_value (jquantity);
    }

  if (port_id <= 0 || !commodity || quantity <= 0)
    {
      send_response_error (ctx, root, 400,
			   "port_id, commodity, and quantity are required.");
      return 0;
    }

  /* Validate commodity using commodity_to_code (returns strdup()’d string) */
  commodity_code = (char *) commodity_to_code (db, commodity);
  if (!commodity_code)
    {
      send_response_error (ctx, root, 400, "Invalid commodity.");
      return 0;
    }

  /* Calculate prices */
  int player_buy_price_per_unit =
    h_entity_calculate_sell_price (db, ENTITY_TYPE_PORT, port_id,
				   commodity_code);
  long long total_player_buy_price =
    (long long) player_buy_price_per_unit * quantity;

  int player_sell_price_per_unit =
    h_entity_calculate_buy_price (db, ENTITY_TYPE_PORT, port_id,
				  commodity_code);
  long long total_player_sell_price =
    (long long) player_sell_price_per_unit * quantity;


  payload = json_object ();
  json_object_set_new (payload, "port_id", json_integer (port_id));
  json_object_set_new (payload, "commodity", json_string (commodity));
  json_object_set_new (payload, "quantity", json_integer (quantity));
  json_object_set_new (payload, "buy_price",
		       json_real ((double) player_buy_price_per_unit));
  json_object_set_new (payload, "sell_price",
		       json_real ((double) player_sell_price_per_unit));
  json_object_set_new (payload, "total_buy_price",
		       json_integer (total_player_buy_price));
  json_object_set_new (payload, "total_sell_price",
		       json_integer (total_player_sell_price));

  send_response_ok_take (ctx, root, "trade.quote", &payload);

  free (commodity_code);
  return 0;
}


int
cmd_trade_history (client_ctx_t *ctx, json_t *root)
{
  db_t *db = game_db_get_handle ();
  json_t *data = json_object_get (root, "data");

  if (ctx->player_id <= 0)
    {
      send_response_refused_steal (ctx,
				   root,
				   ERR_SECTOR_NOT_FOUND,
				   "Not authenticated", NULL);
      return 0;
    }

  /* 1. Get parameters */
  const char *cursor = NULL;
  int limit = 0;


  if (json_is_object (data))
    {
      json_t *jcursor = json_object_get (data, "cursor");


      if (json_is_string (jcursor))
	{
	  cursor = json_string_value (jcursor);
	}

      json_t *jlimit = json_object_get (data, "limit");


      if (json_is_integer (jlimit))
	{
	  limit = (int) json_integer_value (jlimit);
	}
    }

  if (limit <= 0 || limit > 50)
    {
      limit = 20;		/* Default or maximum */
    }

  /* 2. Prepare the query and cursor parameters */
  long long cursor_ts = 0;
  long long cursor_id = 0;


  /* Parse cursor safely: expected format "<ts>_<id>" */
  if (cursor && cursor[0])
    {
      char buf[128];
      size_t n = strlen (cursor);


      if (n < sizeof (buf))
	{
	  memcpy (buf, cursor, n + 1);
	  char *sep = strchr (buf, '_');


	  if (sep)
	    {
	      *sep = '\0';
	      cursor_ts = atoll (buf);
	      cursor_id = atoll (sep + 1);
	    }
	}
    }

  json_t *history_array = NULL;
  const bool use_cursor = (cursor_ts > 0 && cursor_id > 0);

  if (!use_cursor)
    {
      if (db_ports_get_trade_history
	  (db, ctx->player_id, limit + 1, &history_array) != 0)
	{
	  send_response_error (ctx, root, ERR_PLANET_NOT_FOUND,
			       "Database error");
	  return 0;
	}
    }
  else
    {
      if (db_ports_get_trade_history_cursor
	  (db, ctx->player_id, limit + 1, cursor_ts, cursor_id,
	   &history_array) != 0)
	{
	  send_response_error (ctx, root, ERR_PLANET_NOT_FOUND,
			       "Database error");
	  return 0;
	}
    }

  /* 4. Process results for pagination */
  int count = json_array_size (history_array);
  long long last_ts = 0;
  long long last_id = 0;

  if (count > limit)
    {
      /* next page exists; remove the (limit + 1)th element */
      json_t *last_visible = json_array_get (history_array, limit - 1);
      last_ts =
	json_integer_value (json_object_get (last_visible, "timestamp"));
      last_id = json_integer_value (json_object_get (last_visible, "id"));
      json_array_remove (history_array, limit);
      count = limit;
    }

  /* 5. Build and send response */
  json_t *payload = json_object ();


  json_object_set_new (payload, "history", history_array);

  if (count == limit && last_id > 0)
    {
      char next_cursor[64];


      snprintf (next_cursor, sizeof (next_cursor), "%lld_%lld", last_ts,
		last_id);
      json_object_set_new (payload, "next_cursor", json_string (next_cursor));
    }

  send_response_ok_take (ctx, root, "trade.history", &payload);
  return 0;
}


int
cmd_dock_status (client_ctx_t *ctx, json_t *root)
{
  db_t *db = game_db_get_handle ();
  int player_ship_id = 0;
  int resolved_port_id = 0;
  char *player_name = NULL;
  char *ship_name = NULL;
  char *port_name = NULL;
  json_t *payload = NULL;

  if (!ctx || !root)
    {
      return -1;
    }


  if (!db)
    {
      send_response_error (ctx, root, 500, "No database handle.");
      return -1;
    }

  if (ctx->player_id <= 0)
    {
      send_response_refused_steal (ctx,
				   root,
				   ERR_NOT_AUTHENTICATED,
				   "Not authenticated", NULL);
      return 0;
    }

  player_ship_id = h_get_active_ship_id (db, ctx->player_id);
  if (player_ship_id <= 0)
    {
      send_response_refused_steal (ctx,
				   root,
				   ERR_NO_ACTIVE_SHIP,
				   "No active ship found.", NULL);
      return 0;
    }

  /* Resolve port ID in current sector */
  resolved_port_id = db_get_port_id_by_sector (db, ctx->sector_id);

  const char *action = NULL;
  json_t *j_action =
    json_object_get (json_object_get (root, "data"), "action");


  if (json_is_string (j_action))
    {
      action = json_string_value (j_action);
    }

  int new_ported_status = resolved_port_id;
  int previous_ported_status = 0;


  if (action && strcasecmp (action, "undock") == 0)
    {
      new_ported_status = 0;
    }
  else if (action && strcasecmp (action, "dock") == 0)
    {
      new_ported_status = resolved_port_id;
    }
  else if (action)
    {
      /* Leave behaviour unchanged (ignore unknown action). */
    }

  if (action)
    {
      if (db_ports_get_ported_status (db, player_ship_id,
                                      &previous_ported_status) != 0)
        {
          send_response_error (ctx, root, ERR_DB, "Database error.");
          return -1;
        }

      if (new_ported_status > 0 && !cluster_can_trade (db,
						       ctx->sector_id,
						       ctx->player_id))
	{
	  send_response_refused_steal (ctx,
				       root,
				       REF_TURN_COST_EXCEEDS,
				       "Port refuses docking: You are banned in this cluster.",
				       NULL);
	  return 0;
	}

      /* Phase D1: Enforcement gate - check wanted_level in lawful clusters */
      if (new_ported_status > 0)
	{
	  cluster_info_t cluster_info = {0};
	  int cluster_rc = repo_clusters_get_cluster_info_for_sector (db, ctx->sector_id,
	                                                               &cluster_info);
	  
	  /* If cluster exists and is lawful, check enforcement threshold */
	  if (cluster_rc == 0 && cluster_info.law_severity > 0)
	    {
	      int suspicion = 0;
	      int wanted_level = 0;
	      if (repo_clusters_get_player_suspicion_wanted (db, cluster_info.cluster_id,
	                                                     ctx->player_id,
	                                                     &suspicion, &wanted_level) == 0)
	        {
	          if (wanted_level >= ENFORCE_WANTED_THRESHOLD)
	            {
	              /* INTERCEPT: Block docking, return enforcement response */
	              json_t *enforcement_obj = json_object ();
	              json_object_set_new (enforcement_obj, "cluster_id",
	                                    json_integer (cluster_info.cluster_id));
	              json_object_set_new (enforcement_obj, "wanted_level",
	                                    json_integer (wanted_level));
	              json_t *options = json_array ();
	              json_array_append_new (options, json_string ("surrender"));
	              json_array_append_new (options, json_string ("bribe"));
	              json_object_set_new (enforcement_obj, "options", options);

	              json_t *error_obj = json_object ();
	              json_object_set_new (error_obj, "code",
	                                    json_string ("ENFORCEMENT_INTERCEPT"));
	              json_object_set_new (error_obj, "msg",
	                                    json_string ("You are wanted in this cluster."));
	              
	              payload = json_object ();
	              json_object_set_new (payload, "ok", json_boolean (false));
	              json_object_set_new (payload, "error", error_obj);
	              json_object_set_new (payload, "enforcement", enforcement_obj);
	              
	              send_response_ok_take (ctx, root, "dock.status_v1", &payload);
	              return 0;  /* Do not dock */
	            }
	        }
	    }
	}

      /* Update ships.ported status (and clear onplanet) */
      if (db_ports_set_ported_status (db, player_ship_id, new_ported_status)
	  != 0)
	{
	  send_response_error (ctx, root, ERR_DB, "Database error.");
	  return -1;
	}

      /* StarDock Decontamination - #354 */
      if (new_ported_status > 0)
	{
	  json_t *port_obj = NULL;
	  int port_size = 0;
	  if (db_ports_get_header_by_id (db, new_ported_status, &port_obj,
					 &port_size) == 0)
	    {
	      int port_type =
		(int) json_integer_value (json_object_get (port_obj, "type"));
	      if (port_type == 9)
		{
		  db_combat_remove_all_limpets_from_ship (db, player_ship_id);
		}
	      json_decref (port_obj);
	    }
	}

      /* Generate System Notice if successfully docked at a port */
      if (new_ported_status > 0)
	{
	  /* Record player knowledge and visit */
	  repo_players_record_port_knowledge (db, ctx->player_id,
					      new_ported_status);
	  repo_players_record_visit (db, ctx->player_id, ctx->sector_id);

	  db_get_ship_name (db, player_ship_id, &ship_name);
	  db_get_port_name (db, new_ported_status, &port_name);
	  db_player_name (db, ctx->player_id, &player_name);

	  char notice_body[512];


	  snprintf (notice_body,
		    sizeof (notice_body),
		    "Player %s (ID: %d)'s ship '%s' (ID: %d) docked at port '%s' (ID: %d) in Sector %d.",
		    player_name ? player_name : "Unknown",
		    ctx->player_id,
		    ship_name ? ship_name : "Unknown",
		    player_ship_id,
		    port_name ? port_name : "Unknown",
		    new_ported_status, ctx->sector_id);

	  db_notice_create (db, "Docking Log", notice_body, "info",
			    time (NULL) + (86400 * 7));

          if (previous_ported_status != new_ported_status)
            {
              json_t *details = json_object ();
              json_object_set_new (details, "port_id",
                                   json_integer (new_ported_status));
              server_sector_notice_publish (ctx, root, ctx->sector_id,
                                            "docked", details);
              json_decref (details);
            }
	}

      /* Use new status for response */
      resolved_port_id = new_ported_status;
    }
  else
    {
      /* Status check only - fetch actual status from DB */
      db_ports_get_ported_status (db, player_ship_id, &resolved_port_id);
    }

  payload = json_object ();
  if (!payload)
    {
      send_response_error (ctx, root, ERR_SERVER_ERROR, "Out of memory.");
      goto cleanup;
    }

  json_object_set_new (payload, "port_id", json_integer (resolved_port_id));
  json_object_set_new (payload, "sector_id", json_integer (ctx->sector_id));
  json_object_set_new (payload, "docked",
		       json_boolean (resolved_port_id > 0));

  send_response_ok_take (ctx, root, "dock.status_v1", &payload);
  payload = NULL;		/* Ownership transferred */

cleanup:
  if (player_name)
    {
      free (player_name);
    }
  if (ship_name)
    {
      free (ship_name);
    }
  if (port_name)
    {
      free (port_name);
    }
  if (payload)
    {
      json_decref (payload);
    }
  return 0;
}


int
h_calculate_port_buy_price (db_t *db, int port_id, const char *commodity)
{
  // LOGD("h_calculate_port_buy_price: Entering with port_id=%d, commodity=%s", port_id, commodity);
  if (!db || port_id <= 0 || !commodity || !*commodity)
    {
      LOGW
	("h_calculate_port_buy_price: Invalid input: db=%p, port_id=%d, commodity=%s",
	 db, port_id, commodity);
      return 0;
    }

  // Assume commodity is already canonical code
  const char *canonical_commodity = commodity;

  int base_price = 0;
  int quantity = 0;
  int max_capacity = 0;
  int techlevel = 0;
  double price_elasticity = 0.0;
  double volatility_factor = 0.0;

  if (db_ports_get_price_info
      (db, port_id, canonical_commodity, &base_price, &quantity,
       &max_capacity, &techlevel, &price_elasticity, &volatility_factor) != 0)
    {
      return 0;
    }

  if (quantity >= max_capacity)
    {
      return 0;			// Port is full, it won't buy.
    }

  if (base_price <= 0)
    {
      LOGW
	("h_calculate_port_buy_price: Base price is zero or less for canonical_commodity %s at port %d",
	 canonical_commodity, port_id);
      return 0;
    }

  double price_multiplier = 1.0;


  if (max_capacity > 0)
    {
      double fill_ratio = (double) quantity / max_capacity;


      // Port buys (player sells): price is lower when supply is high
      if (fill_ratio > 0.5)
	{
	  price_multiplier = 1.0 - (fill_ratio - 0.5) * price_elasticity *
	    volatility_factor;
	}
      else
	{
	  price_multiplier = 1.0 + (0.5 - fill_ratio) * price_elasticity *
	    volatility_factor;
	}
    }

  // Adjust for techlevel (higher techlevel means better prices for the port, so lower buy price)
  price_multiplier *= (1.0 - (techlevel - 1) * 0.02);	// Port wants to buy low

  int shock_bps = 10000;
  if (repo_market_shock_multiplier_bps (db, port_id, canonical_commodity,
                                         &shock_bps) == 0)
    price_multiplier *= (double) shock_bps / 10000.0;

  long long price = (long long) (base_price * price_multiplier + 0.999999);	/* ceil */


  if (price < 1)
    {
      price = 1;
    }
  if (price > 2000000000LL)
    {
      price = 2000000000LL;
    }
  return (int) price;
}


int
cmd_trade_port_info (client_ctx_t *ctx, json_t *root)
{
  db_t *db = game_db_get_handle ();
  json_t *port = NULL;
  json_t *payload = NULL;
  json_t *commodities_array = NULL;

  int port_id_val = 0;
  int port_size = 0;		/* Stored for calculating max_quantity */
  int requested_port_id = 0;
  int sector_id = 0;

  int ok = 0;			/* 0 = success path; set to -1 on failure */

  if (!ctx || ctx->player_id <= 0)
    {
      send_response_refused_steal (ctx,
				   root,
				   ERR_NOT_AUTHENTICATED,
				   "Not authenticated", NULL);
      return 0;
    }


  if (!db)
    {
      send_response_error (ctx, root, ERR_DB, "No database handle");
      return 0;
    }

  sector_id = (ctx->sector_id > 0) ? ctx->sector_id : 0;

  json_t *data = json_object_get (root, "data");


  if (json_is_object (data))
    {
      json_t *jport_id = json_object_get (data, "port_id");


      if (json_is_integer (jport_id))
	{
	  requested_port_id = (int) json_integer_value (jport_id);
	}

      json_t *jsec = json_object_get (data, "sector_id");


      if (json_is_integer (jsec))
	{
	  sector_id = (int) json_integer_value (jsec);
	}
    }

  if (requested_port_id > 0)
    {
      if (db_ports_get_header_by_id (db, requested_port_id, &port, &port_size)
	  != 0)
	{
	  send_response_refused_steal (ctx, root, ERR_PORT_NOT_FOUND,
				       "No port found.", NULL);
	  ok = -1;
	  goto cleanup;
	}
      port_id_val = requested_port_id;
    }
  else if (sector_id > 0)
    {
      if (db_ports_get_header_by_sector (db, sector_id, &port, &port_size) !=
	  0)
	{
	  send_response_refused_steal (ctx, root, ERR_PORT_NOT_FOUND,
				       "No port found.", NULL);
	  ok = -1;
	  goto cleanup;
	}
      port_id_val = (int) json_integer_value (json_object_get (port, "id"));
    }
  else
    {
      send_response_refused_steal (ctx, root, ERR_MISSING_FIELD,
				   "Missing port_id or sector_id", NULL);
      return 0;
    }

  /* Port stock and trade modes are only observable while physically in the
   * port's sector. Use the resolved port location, never the caller's sector
   * argument, as the authority for this check. */
  int port_sector_id = (int) json_integer_value (json_object_get (port, "sector"));
  if (port_sector_id <= 0 || port_sector_id != ctx->sector_id)
    {
      send_response_error (ctx, root, ERR_FORBIDDEN_IN_SECTOR,
                           "Port information is available only in its sector");
      ok = -1;
      goto cleanup;
    }
  sector_id = port_sector_id;

  /* --- Retrieve commodities from entity_stock --- */
  {
    if (db_ports_get_commodities (db, port_id_val, &commodities_array) != 0)
      {
	send_response_error (ctx, root, ERR_DB, "Database error.");
	ok = -1;
	goto cleanup;
      }

    /* Post-processing commodities for illegal filtering */
    size_t index;
    json_t *commodity_obj;
    json_array_foreach (commodities_array, index, commodity_obj)
    {
      const char *commodity_code =
	json_string_value (json_object_get (commodity_obj, "code"));
      int illegal =
	(int) json_integer_value (json_object_get (commodity_obj, "illegal"));
      json_t *capacity_value=json_object_get(commodity_obj,"max_quantity");
      int max_quantity=json_is_integer(capacity_value)?(int)json_integer_value(capacity_value):port_size*1000;
      json_object_set_new (commodity_obj, "max_quantity",json_integer(max_quantity));
      json_object_set_new (commodity_obj, "illegal", json_boolean (illegal));

      /* The stock table's `price` is a legacy single-price field.  The
       * playable trade contract has separate player-facing prices: buying
       * from the port uses the port sell price, while selling to the port
       * uses the port buy price.  Publish both here so port screens do not
       * have to display one price as both directions. */
      int player_buy_price = h_entity_calculate_sell_price
        (db, ENTITY_TYPE_PORT, port_id_val, commodity_code);
      int player_sell_price = h_entity_calculate_buy_price
        (db, ENTITY_TYPE_PORT, port_id_val, commodity_code);
      json_object_set_new (commodity_obj, "buy_price",
                           json_integer (player_buy_price > 0 ? player_buy_price : 0));
      json_object_set_new (commodity_obj, "sell_price",
                           json_integer (player_sell_price > 0 ? player_sell_price : 0));

      if (illegal
	  && !h_can_trade_commodity (db, port_id_val, ctx->player_id,
				     commodity_code))
	{
	  json_array_remove (commodities_array, index);
	  index--;		/* compensate for removal */
	}
    }
  }

  json_object_set_new (port, "commodities", commodities_array);
  commodities_array = NULL;	/* Ownership transferred to port object */

  payload = json_object ();
  if (!payload)
    {
      LOGE ("cmd_trade_port_info: Out of memory for payload object.");
      ok = -1;
      goto cleanup;
    }

  json_object_set_new (payload, "port", port);
  port = NULL;			/* Ownership transferred to payload */

  /* Only persist knowledge after the complete response has been assembled.
   * A refused or failed information request must not leave a visit/knowledge
   * side effect behind. */
  repo_players_record_port_knowledge (db, ctx->player_id, port_id_val);
  if (sector_id > 0)
    {
      repo_players_record_visit (db, ctx->player_id, sector_id);
    }

  send_response_ok_take (ctx, root, "trade.port_info", &payload);
  payload = NULL;		/* Ownership transferred */

  ok = 0;

cleanup:
  if (port)
    {
      json_decref (port);
    }
  if (commodities_array)
    {
      json_decref (commodities_array);
    }
  if (payload)
    {
      json_decref (payload);
    }

  return (ok == 0) ? 0 : -1;
}


int
cmd_trade_jettison (client_ctx_t *ctx, json_t *root)
{
  db_t *db = game_db_get_handle ();
  json_t *data = json_object_get (root, "data");
  json_t *payload = NULL;
  const char *commodity = NULL;
  char commodity_code[16] = { 0 };
  int quantity = 0;
  int player_ship_id = 0;
  int rc = 0;

  if (ctx->player_id <= 0)
    {
      send_response_refused_steal (ctx,
				   root,
				   ERR_SECTOR_NOT_FOUND,
				   "Not authenticated", NULL);
      return 0;
    }

  player_ship_id = h_get_active_ship_id (db, ctx->player_id);
  if (player_ship_id <= 0)
    {
      send_response_refused_steal (ctx,
				   root,
				   REF_AUTOPILOT_RUNNING,
				   "No active ship found.", NULL);
      return 0;
    }

  if (!json_is_object (data))
    {
      send_response_error (ctx, root, 400, "Missing data object.");
      return 0;
    }

  /* ship.jettison's V3 request schema uses the canonical commodity ID,
   * whereas the legacy trade.jettison alias uses a commodity code. Resolve
   * the ID through the catalogue so both contracts use the same cargo path. */
  json_t *jcommodity_id = json_object_get (data, "commodity_id");
  if (json_is_integer (jcommodity_id))
    {
      db_res_t *commodity_res = NULL;
      db_error_t commodity_err;
      char commodity_sql[256];
      if (sql_build (db,
                     "SELECT code FROM commodities WHERE commodities_id = {1};",
                     commodity_sql, sizeof commodity_sql) != 0
          || !db_query (db, commodity_sql,
                        (db_bind_t[]){ db_bind_i64 (json_integer_value (jcommodity_id)) },
                        1, &commodity_res, &commodity_err))
        {
          if (commodity_res)
            db_res_finalize (commodity_res);
          send_response_error (ctx, root, ERR_DB,
                               "Unable to resolve cargo commodity.");
          return 0;
        }
      if (db_res_step (commodity_res, &commodity_err))
        {
          const char *resolved = db_res_col_text (commodity_res, 0,
                                                   &commodity_err);
          if (resolved)
            snprintf (commodity_code, sizeof commodity_code, "%s", resolved);
        }
      db_res_finalize (commodity_res);
      if (commodity_code[0] == '\0')
        {
          send_response_error (ctx, root, ERR_COMMODITY_UNKNOWN,
                               "Unknown commodity ID.");
          return 0;
        }
      commodity = commodity_code;
    }
  else
    {
      json_t *jcommodity = json_object_get (data, "commodity");
      if (json_is_string (jcommodity))
        commodity = json_string_value (jcommodity);
    }

  json_t *jquantity = json_object_get (data, "quantity");


  if (json_is_integer (jquantity))
    {
      quantity = (int) json_integer_value (jquantity);
    }

  if (!commodity || quantity <= 0)
    {
      send_response_error (ctx,
			   root,
			   400,
			   "commodity and quantity are required, and quantity must be positive.");
      return 0;
    }

  /* Check current cargo */
  int cur_ore, cur_org, cur_eq, cur_holds, cur_colonists;
  int cur_slaves, cur_weapons, cur_drugs;


  if (h_get_ship_cargo_and_holds (db, player_ship_id,
                                  &cur_ore, &cur_org, &cur_eq,
				  &cur_colonists, &cur_slaves,
				  &cur_weapons, &cur_drugs, &cur_holds) != 0)
    {
      send_response_error (ctx, root, 500, "Could not read ship cargo.");
      return 0;
    }

  int have = 0;


  if (strcasecmp (commodity, "ore") == 0
      || strcasecmp (commodity, "ORE") == 0)
    {
      have = cur_ore;
    }
  else if (strcasecmp (commodity, "organics") == 0
	   || strcasecmp (commodity, "ORG") == 0)
    {
      have = cur_org;
    }
  else if (strcasecmp (commodity, "equipment") == 0
	   || strcasecmp (commodity, "EQU") == 0)
    {
      have = cur_eq;
    }
  else if (strcasecmp (commodity, "colonists") == 0
           || strcasecmp (commodity, "COL") == 0)
    {
      have = cur_colonists;
    }
  else if (strcasecmp (commodity, "slaves") == 0
           || strcasecmp (commodity, "SLV") == 0)
    {
      have = cur_slaves;
    }
  else if (strcasecmp (commodity, "weapons") == 0)
    {
      have = cur_weapons;
    }
  else if (strcasecmp (commodity, "drugs") == 0)
    {
      have = cur_drugs;
    }
  else
    {
      send_response_refused_steal (ctx,
				   root,
				   ERR_AUTOPILOT_PATH_INVALID,
				   "Unknown commodity.", NULL);
      return 0;
    }

  if (have < quantity)
    {
      send_response_refused_steal (ctx,
				   root,
				   REF_NOT_ENOUGH_COMMODITY,
				   "You do not carry enough of that commodity to jettison.",
				   NULL);
      return 0;
    }

  /* Validate first, then make the turn, cargo, and population-alignment
   * changes one atomic operation. */
  h_decloak_ship (db, player_ship_id);
  db_error_t tx_err = { 0 };
  if (!db_tx_begin (db, DB_TX_IMMEDIATE, &tx_err))
    {
      send_response_error (ctx, root, ERR_DB_BUSY, "Database busy.");
      return 0;
    }

  TurnConsumeResult tc = h_consume_player_turn (db, ctx, 1);
  if (tc != TURN_CONSUME_SUCCESS)
    {
      db_tx_rollback (db, &tx_err);
      return handle_turn_consumption_error (ctx, tc, "ship.jettison", root,
						    NULL);
    }

  /* Update ship cargo (jettisoning means negative delta). */
  int new_qty = 0;


  /* The session's cached ship_id can lag after a ship switch. The cargo read
   * above uses the authoritative active ship, so the write must target that
   * same ship or a successful jettison can mutate a different hull. */
  rc = h_update_ship_cargo (db, player_ship_id, commodity, -quantity, &new_qty);

  LOGD ("cmd_trade_jettison: Ship cargo updated. new_qty=%d", new_qty);

  if (rc != 0)
    {
      db_tx_rollback (db, &tx_err);
      send_response_error (ctx, root, 500, "Failed to update ship cargo.");
      return 0;
    }

  int updated_alignment = 0;
  bool is_population = strcasecmp (commodity, "colonists") == 0
    || strcasecmp (commodity, "COL") == 0
    || strcasecmp (commodity, "slaves") == 0
    || strcasecmp (commodity, "SLV") == 0;
  if (is_population)
    {
      /* Use an expression based on the locked row so concurrent jettisons
       * cannot overwrite one another's alignment penalty. */
      const char *alignment_sql =
        "UPDATE players SET alignment = alignment - {1} "
        "WHERE player_id = {2};";
      char alignment_query[512];
      if (sql_build (db, alignment_sql, alignment_query,
                     sizeof alignment_query) != 0
          || !db_exec (db, alignment_query,
                       (db_bind_t[]){ db_bind_i64 (quantity),
                                      db_bind_i64 (ctx->player_id) },
                       2, &tx_err))
        {
          db_tx_rollback (db, &tx_err);
          send_response_error (ctx, root, ERR_DB,
                               "Failed to update player alignment.");
          return 0;
        }
    }

  if (db_player_get_alignment (db, ctx->player_id, &updated_alignment) != 0)
    {
      db_tx_rollback (db, &tx_err);
      send_response_error (ctx, root, ERR_DB, "Failed to read player alignment.");
      return 0;
    }

  /* Construct response with remaining cargo */
  payload = json_object ();
  json_t *remaining_cargo_array = json_array ();


  /* Re-fetch current cargo to ensure accurate remaining_cargo */
  if (h_get_ship_cargo_and_holds (db, player_ship_id,
                                  &cur_ore, &cur_org, &cur_eq,
				  &cur_colonists, &cur_slaves,
				  &cur_weapons, &cur_drugs, &cur_holds) == 0)
    {
      if (cur_ore > 0)
	{
	  json_t *it = json_object ();


	  json_object_set_new (it, "commodity", json_string ("ore"));
	  json_object_set_new (it, "quantity", json_integer (cur_ore));
	  json_array_append_new (remaining_cargo_array, it);
	}
      if (cur_org > 0)
	{
	  json_t *it = json_object ();


	  json_object_set_new (it, "commodity", json_string ("organics"));
	  json_object_set_new (it, "quantity", json_integer (cur_org));
	  json_array_append_new (remaining_cargo_array, it);
	}
      if (cur_eq > 0)
	{
	  json_t *it = json_object ();


	  json_object_set_new (it, "commodity", json_string ("equipment"));
	  json_object_set_new (it, "quantity", json_integer (cur_eq));
	  json_array_append_new (remaining_cargo_array, it);
	}
      if (cur_colonists > 0)
	{
	  json_t *it = json_object ();


	  json_object_set_new (it, "commodity", json_string ("colonists"));
	  json_object_set_new (it, "quantity", json_integer (cur_colonists));
	  json_array_append_new (remaining_cargo_array, it);
	}
      if (cur_slaves > 0)
	{
	  json_t *it = json_object ();


	  json_object_set_new (it, "commodity", json_string ("slaves"));
	  json_object_set_new (it, "quantity", json_integer (cur_slaves));
	  json_array_append_new (remaining_cargo_array, it);
	}
      if (cur_weapons > 0)
	{
	  json_t *it = json_object ();


	  json_object_set_new (it, "commodity", json_string ("weapons"));
	  json_object_set_new (it, "quantity", json_integer (cur_weapons));
	  json_array_append_new (remaining_cargo_array, it);
	}
      if (cur_drugs > 0)
	{
	  json_t *it = json_object ();


	  json_object_set_new (it, "commodity", json_string ("drugs"));
	  json_object_set_new (it, "quantity", json_integer (cur_drugs));
	  json_array_append_new (remaining_cargo_array, it);
      }
    }

  json_object_set_new (payload, "alignment", json_integer (updated_alignment));
  if (!db_tx_commit (db, &tx_err))
    {
      db_tx_rollback (db, &tx_err);
      json_decref (payload);
      send_response_error (ctx, root, ERR_DB, "Jettison could not be committed.");
      return 0;
    }

  json_object_set_new (payload, "remaining_cargo", remaining_cargo_array);
  send_response_ok_take (ctx, root, "ship.jettisoned", &payload);
  return 0;
}


/* --- Port Robbery --- */
static int
h_robbery_get_config (db_t *db,
		      int *threshold,
		      int *xp_per_hold,
		      int *cred_per_xp,
		      double *chance_base,
		      int *turn_cost,
		      double *good_bonus,
		      double *pro_delta,
		      double *evil_cluster_bonus,
		      double *good_penalty_mult, int *ttl_days)
{
  if (db_ports_get_robbery_config
      (db, threshold, xp_per_hold, cred_per_xp, chance_base, turn_cost,
       good_bonus, pro_delta, evil_cluster_bonus, good_penalty_mult,
       ttl_days) == 0)
    {
      return 0;
    }

  /* Fallback defaults or error */
  if (threshold)
    {
      *threshold = -10;
    }
  if (xp_per_hold)
    {
      *xp_per_hold = 20;
    }
  if (cred_per_xp)
    {
      *cred_per_xp = 10;
    }
  if (chance_base)
    {
      *chance_base = 0.05;
    }
  if (turn_cost)
    {
      *turn_cost = 1;
    }
  if (good_bonus)
    {
      *good_bonus = 0.10;
    }
  if (pro_delta)
    {
      *pro_delta = -0.02;
    }
  if (evil_cluster_bonus)
    {
      *evil_cluster_bonus = 0.05;
    }
  if (good_penalty_mult)
    {
      *good_penalty_mult = 3.0;
    }
  if (ttl_days)
    {
      *ttl_days = 7;
    }

  return 0;			/* 0 */
}


int
cmd_port_rob (client_ctx_t *ctx, json_t *root)
{
  db_t *db = game_db_get_handle ();
  json_t *data = json_object_get (root, "data");
  int responses_before = ctx ? ctx->responses_sent : 0;


  if (!json_is_object (data))
    {
      send_response_error (ctx, root, 400, "Missing data.");
      return 0;
    }
  /* 1. Parse Inputs */
  int sector_id = (int) json_integer_value (json_object_get (data,
							     "sector_id"));
  int port_id = (int) json_integer_value (json_object_get (data, "port_id"));
  const char *mode = json_string_value (json_object_get (data, "mode"));
  const char *commodity = json_string_value (json_object_get (data,
							      "commodity"));


  if (sector_id <= 0 || port_id <= 0 || !mode)
    {
      send_response_error (ctx, root, 400, "Invalid parameters.");
      return 0;
    }
  /* FedSpace enforcement: hard-punish aggression in sectors 1–10 */
  if (sector_id >= 1 && sector_id <= 10)
    {
      int ship_id = h_get_active_ship_id (db, ctx->player_id);
      if (ship_id > 0)
        {
          int enforcement_rc =
            fedspace_enforce_no_aggression_hard (ctx, ship_id, ctx->player_id,
                                                  "port.rob");
          if (enforcement_rc == 1)
            {
              send_response_refused_steal (ctx, root, ERR_PERMISSION_DENIED,
                                           "Captain Z intervenes: aggression in FedSpace is forbidden.",
                                           NULL);
              return 0;
            }
          if (enforcement_rc < 0)
            {
              send_response_error (ctx, root, -enforcement_rc,
                                   "Captain Z enforcement failed; no changes were committed.");
              return 0;
            }
        }
    }
  /* 2. Pre-Checks (No Turn Cost) */
  /* Location Check */
  if (h_get_player_sector (db, ctx->player_id) != sector_id)
    {
      send_response_error (ctx,
			   root,
			   REF_TURN_COST_EXCEEDS,
			   "You are not in that sector.");
      return 0;
    }
  int port_real_sector = db_get_port_sector (db, port_id);


  if (port_real_sector != sector_id)
    {
      send_response_error (ctx,
			   root,
			   REF_AUTOPILOT_RUNNING,
			   "Port not found in sector.");
      return 0;
    }
  /* Active Bust Check */
  {
    bool active = false;
    if (db_ports_check_active_bust (db, port_id, ctx->player_id, &active) == 0
	&& active)
      {
	send_response_refused_steal (ctx,
				     root,
				     REF_TURN_COST_EXCEEDS,
				     "You are already wanted at this port.",
				     NULL);
	return 0;
      }
  }
  /* Cluster Ban Check */
  int cluster_id = 0;
  if (db_ports_get_cluster_id (db, sector_id, &cluster_id) == 0
      && cluster_id > 0)
    {
      bool banned = false;
      if (db_ports_check_cluster_ban (db, cluster_id, ctx->player_id, &banned)
	  == 0 && banned)
	{
	  send_response_refused_steal (ctx,
				       root,
				       REF_TURN_COST_EXCEEDS,
				       "Cluster authorities have banned you.",
				       NULL);
	  return 0;
	}
    }
  /* Illegal Goods Check */
  if (strcmp (mode, "goods") == 0)
    {
      if (!commodity)
	{
	  send_response_error (ctx,
			       root,
			       400, "Commodity required for goods mode.");
	  return 0;
	}
      if (h_is_illegal_commodity (db, commodity))
	{
	  if (!h_can_trade_commodity (db, port_id, ctx->player_id, commodity))
	    {
	      send_response_refused_steal (ctx,
					   root,
					   REF_SAFE_ZONE_ONLY,
					   "Illegal trade restrictions apply to robbery targets too.",
					   NULL);
	      return 0;
	    }
	}
    }
  /* 3. Turn Consumption */
  TurnConsumeResult tc = h_consume_player_turn (db, ctx, 1);


  if (tc != TURN_CONSUME_SUCCESS)
    {
      return handle_turn_consumption_error (ctx, tc, "port.rob", root, NULL);
    }
  /* 4. Config & Variables */
  int cfg_thresh = 0, cfg_xp_hold = 0, cfg_cred_xp = 0, cfg_turn = 0;
  double cfg_base = 0.0, cfg_good_bonus = 0.0, cfg_pro_delta = 0.0,
    cfg_evil_bonus = 0.0, cfg_good_mult = 0.0;


  h_robbery_get_config (db,
			&cfg_thresh,
			&cfg_xp_hold,
			&cfg_cred_xp,
			&cfg_base,
			&cfg_turn,
			&cfg_good_bonus,
			&cfg_pro_delta,
			&cfg_evil_bonus, &cfg_good_mult, NULL);
  int p_align = 0, p_xp = 0;


  db_player_get_alignment (db, ctx->player_id, &p_align);
  db_ports_get_player_xp (db, ctx->player_id, &p_xp);

  int player_align_band_id = 0;
  int can_rob_ports_flag = 0;	// Flag to check if player's alignment allows robbing


  // Get player's alignment band properties
  db_alignment_band_for_value (db,
			       p_align,
			       &player_align_band_id,
			       NULL,
			       NULL, NULL, NULL, NULL, &can_rob_ports_flag);
  if (can_rob_ports_flag == 0)
    {
      send_response_refused_steal (ctx,
				   root,
				   REF_TURN_COST_EXCEEDS,
				   "You are not allowed to rob ports with your current alignment.",
				   NULL);
      return 0;
    }
  int cluster_align_band_id = 0;


  h_get_cluster_alignment_band (db, sector_id, &cluster_align_band_id);
  int cluster_is_evil = 0;
  int cluster_is_good = 0;


  db_alignment_band_for_value (db,
			       cluster_align_band_id,
			       NULL,
			       NULL,
			       NULL,
			       &cluster_is_good,
			       &cluster_is_evil, NULL, NULL);
  int is_good_cluster = cluster_is_good;
  int is_evil_cluster = cluster_is_evil;
  int is_good_player = (p_align > cfg_thresh);
  /* 5. Fake Bust Check */
  int fake_bust = 0;
  int last_port = 0;
  int64_t last_ts = 0;
  bool was_success = false;
  if (db_ports_get_last_rob
      (db, ctx->player_id, &last_port, &last_ts, &was_success) == 0)
    {
      if (last_port == port_id && was_success
	  && (time (NULL) - last_ts < 900))
	{
	  fake_bust = 1;
	}
    }


  if (fake_bust)
    {
      /* Execute Fake Bust Writes */
      db_error_t dberr;


      memset (&dberr, 0, sizeof (dberr));
      if (!db_tx_begin (db, DB_TX_IMMEDIATE, &dberr))
	{
	  send_response_error (ctx, root, ERR_DB_BUSY, "Database busy.");
	  return 0;
	}

      db_ports_insert_fake_bust (db, port_id, ctx->player_id);
      db_ports_update_last_rob_attempt (db, ctx->player_id, port_id);

      if (!db_tx_commit (db, &dberr))
	{
	  send_response_error (ctx, root, ERR_DB, "Database error.");
	  return 0;
	}

      json_t *fresp = json_object ();


      json_object_set_new (fresp, "rob_result", json_string ("fake_bust"));
      json_object_set_new (fresp, "message",
			   json_string
			   ("The port authorities were waiting for you. You got away, but empty-handed."));

      send_response_ok_take (ctx, root, "port.rob", &fresp);
      return 0;
    }
  /* 6. Real Bust Calculation */
  double p_base = cfg_base;
  double p_player = is_good_player ? cfg_good_bonus : cfg_pro_delta;
  double p_cluster = is_evil_cluster ? cfg_evil_bonus : 0.0;
  double chance = p_base + p_player + p_cluster;


  /* A configured zero-risk test or game rule must remain zero; forcing a
   * 1% floor made deterministic acceptance impossible and contradicted the
   * explicit law-enforcement configuration. */
  if (chance < 0.0)
    {
      chance = 0.0;
    }
  if (chance > 0.30)
    {
      chance = 0.30;
    }
  double roll = (double) rand () / (double) RAND_MAX;
  int is_real_bust = (roll < chance);

  /* 7. Execution */
  int we_started_tx = 0;
  db_error_t dberr;


  memset (&dberr, 0, sizeof (dberr));

  if (!db_tx_begin (db, DB_TX_IMMEDIATE, &dberr))
    {
      send_response_error (ctx, root, ERR_DB_BUSY, "Database busy.");
      return 0;
    }
  we_started_tx = 1;

  int64_t loot_credits = 0;
  json_t *res_data = json_object ();


  if (!is_real_bust)
    {
      /* SUCCESS */
      if (strcmp (mode, "credits") == 0)
	{
	  long long max_xp = (long long) p_xp * cfg_cred_xp;
	  int64_t port_cash = 0;

	  if (db_ports_get_cash (db, port_id, &port_cash) != 0)
	    port_cash = 0;

	  loot_credits = (max_xp < port_cash) ? max_xp : port_cash;
	  if (loot_credits > 0)
	    {
	      if (db_ports_update_cash (db, port_id, loot_credits) != 0)
		{
		  goto fail_tx;
		}

	      if (h_add_player_petty_cash_unlocked (db,
						    ctx->player_id,
						    loot_credits, NULL) != 0)
		{
		  goto fail_tx;
		}
	    }
	}
      else			// mode == "goods"
	{
	  if (!commodity)
	    {
	      send_response_error (ctx,
				   root,
				   400, "Commodity required for goods mode.");
	      goto fail_tx;
	    }
	  char *canonical_commodity_code = (char *) commodity_to_code (db,
								       commodity);


	  if (!canonical_commodity_code)
	    {
	      send_response_refused_steal (ctx,
					   root,
					   ERR_AUTOPILOT_PATH_INVALID,
					   "Invalid or unsupported commodity.",
					   NULL);
	      goto fail_tx;
	    }

	  int amount_to_steal = 10;
	  int port_stock = 0;


	  if (db_port_get_goods_on_hand (db,
					 port_id,
					 canonical_commodity_code,
					 &port_stock) != 0)
	    {
	      send_response_error (ctx,
				   root,
				   500, "Database error getting port inventory.");
	      free (canonical_commodity_code);
	      goto fail_tx;
	    }
	  if (port_stock < amount_to_steal)
	    {
	      send_response_refused_steal (ctx,
					   root,
					   ERR_AUTOPILOT_PATH_INVALID,
					   "Port does not have enough of that commodity.",
					   NULL);
	      free (canonical_commodity_code);
	      goto fail_tx;
	    }

	  int ship_id = h_get_active_ship_id (db, ctx->player_id);


	  if (ship_id <= 0)
	    {
	      send_response_error (ctx, root, 500, "No active ship found.");
	      free (canonical_commodity_code);
	      goto fail_tx;
	    }
	  int free_space = 0;


	  h_get_cargo_space_free (db, ctx->player_id, &free_space);
	  if (free_space < amount_to_steal)
	    {
	      send_response_refused_steal (ctx,
					   root,
					   REF_TURN_COST_EXCEEDS,
					   "Insufficient cargo space.", NULL);
	      free (canonical_commodity_code);
	      goto fail_tx;
	    }

	  if (h_update_port_stock (db,
				   port_id,
				   canonical_commodity_code,
				   -amount_to_steal, NULL) != 0)
	    {
	      send_response_error (ctx, root, 500, "Database error.");
	      free (canonical_commodity_code);
	      goto fail_tx;
	    }
	  if (h_update_ship_cargo (db,
				   ctx->ship_id,
				   canonical_commodity_code,
				   amount_to_steal, NULL) != 0)
	    {
	      send_response_error (ctx, root, 500, "Database error.");
	      free (canonical_commodity_code);
	      goto fail_tx;
	    }

	  json_t *goods_stolen = json_object ();


	  json_object_set_new (goods_stolen, "commodity",
			       json_string (canonical_commodity_code));
	  json_object_set_new (goods_stolen, "quantity",
			       json_integer (amount_to_steal));
	  json_object_set_new (res_data, "goods_stolen", goods_stolen);

	  bool stolen_item_is_illegal = h_is_illegal_commodity (db,
								canonical_commodity_code);


	  json_object_set_new (res_data,
			       "stolen_item_is_illegal_tmp",
			       json_boolean (stolen_item_is_illegal));
	  free (canonical_commodity_code);
	}

      long long xp_gain = 0;
      int align_change_success = 0;


      if (strcmp (mode, "credits") == 0)
	{
	  xp_gain = (long long) floor ((double) loot_credits /
				       g_xp_align.trade_xp_ratio);
	  align_change_success = -10;
	}
      else
	{
	  xp_gain = (long long) floor (10.0 * 0.5);	// Fixed amount 10 used for goods
	  bool stolen_item_is_illegal = false;
	  json_t *j_tmp = json_object_get (res_data,
					   "stolen_item_is_illegal_tmp");


	  if (j_tmp && json_is_true (j_tmp))
	    {
	      stolen_item_is_illegal = true;
	    }
	  json_object_del (res_data, "stolen_item_is_illegal_tmp");
	  align_change_success = stolen_item_is_illegal ? -20 : -10;
	}

      h_player_apply_progress (db,
			       ctx->player_id,
			       xp_gain,
			       align_change_success, "port.rob.success");

      /* A successful robbery is one lawful crime. Record its one suspicion
       * point and possible wanted promotion in the same transaction as the
       * loot and last-rob marker. repo_clusters_record_crime also excludes
       * lawless clusters and FedSpace. */
      if (repo_clusters_record_crime (db, ctx->player_id, sector_id,
				      CRIME_ATTACK_PORT, 1) != 0)
	{
	  goto fail_tx;
	}

      if (db_ports_update_last_rob_success (db, ctx->player_id, port_id) != 0)
	{
	  goto fail_tx;
	}

      if (!db_tx_commit (db, &dberr))
	{
	  goto fail_tx;
	}
      we_started_tx = 0;

      json_object_set_new (res_data, "rob_result", json_string ("success"));
      json_object_set_new (res_data, "credits_stolen",
			   json_integer (loot_credits));
      send_response_ok_take (ctx, root, "port.rob", &res_data);
    }
  else
    {
      /* REAL BUST */
      long long xp_loss = (long long) (p_xp * 0.05);
      int align_change_bust = 15;


      h_player_apply_progress (db,
			       ctx->player_id,
			       -xp_loss, align_change_bust, "port.rob.bust");

      db_ports_insert_real_bust (db, port_id, ctx->player_id);

      int susp_inc = is_good_cluster ? 10 : 5;


      if (cluster_id > 0)
	{
	  db_ports_update_cluster_bust (db, cluster_id, ctx->player_id,
					susp_inc);
	  db_ports_ban_player_in_cluster (db, cluster_id, ctx->player_id);
	}

      db_ports_update_last_rob_fail (db, ctx->player_id, port_id);

      json_t *news_pl = json_object ();


      json_object_set_new (news_pl, "port_id", json_integer (port_id));
      json_object_set_new (news_pl, "sector_id", json_integer (sector_id));

      db_log_engine_event (time (NULL),
			   "port.bust",
			   "player",
			   ctx->player_id, sector_id, news_pl, NULL);
      json_decref (news_pl);

      if (!db_tx_commit (db, &dberr))
	{
	  goto fail_tx;
	}
      we_started_tx = 0;

      json_t *bresp = json_object ();


      json_object_set_new (bresp, "rob_result", json_string ("real_bust"));
      json_object_set_new (bresp, "message",
			   json_string
			   ("You were caught! The authorities have flagged you."));
      send_response_ok_take (ctx, root, "port.rob", &bresp);
    }

  if (res_data)
    {
      json_decref (res_data);
    }
  return 0;

fail_tx:
  if (we_started_tx)
    {
      db_tx_rollback (db, NULL);
    }
  if (ctx && ctx->responses_sent == responses_before)
    {
      send_response_error (ctx, root, ERR_DB,
                           "Port robbery could not be committed.");
    }
  if (res_data)
    {
      json_decref (res_data);
    }
  return 0;
}


// Sell to the port. 
int
cmd_trade_sell (client_ctx_t *ctx, json_t *root)
{
  db_t *db = game_db_get_handle ();
  json_t *data = json_object_get (root, "data");
  int rc = 0;
  char *req_s = NULL;
  char *resp_s = NULL;
  int sector_id = 0;
  const char *key = NULL;
  int port_id = 0;
  int requested_port_id = 0;
  long long total_item_value = 0;	// Value of items sold
  long long total_credits_after_fees = 0;	// Credits player actually receives
  fee_result_t charges = { 0 };
  long long new_balance = 0;
  char tx_group_id[UUID_STR_LEN];
  json_t *jitems = NULL;
  json_t *receipt = NULL;
  json_t *lines = NULL;

  if (h_generate_hex_uuid (tx_group_id, sizeof (tx_group_id)) != 0)
    {
      if (ctx)
	send_response_error (ctx, root, 500,
			     "Secure transaction ID generation failed");
      return 0;
    }
  TradeLine *trade_lines = NULL;
  size_t n = 0;
  int we_started_tx = 0;
  int responses_before = ctx->responses_sent;


  if (!ctx || !root)
    {
      return 0;
    }
  if (!db)
    {
      send_response_error (ctx, root, 500, "No database handle.");
      return 0;
    }
  if (ctx->player_id <= 0)
    {
      send_response_refused_steal (ctx,
				   root,
				   ERR_SECTOR_NOT_FOUND,
				   "Not authenticated", NULL);
      return 0;
    }
  data = json_object_get (root, "data");
  if (!json_is_object (data))
    {
      send_response_error (ctx, root, 400, "Missing data object.");
      return 0;
    }
  if (trade_get_idempotency_key (root, data, &key) != 0)
    {
      send_response_error (ctx, root, 400, "idempotency_key required or invalid.");
      return 0;
    }
  char actual_key[UUID_STR_LEN];
  if (strcmp (key, "*generate*") == 0)
    {
      if (h_generate_hex_uuid (actual_key, sizeof (actual_key)) != 0)
	{
	  send_response_error (ctx, root, 500,
			       "Secure idempotency key generation failed");
	  return 0;
	}
      key = actual_key;
    }
  data = json_object_get (root, "data");
  int account_type = db_get_player_pref_int (db, ctx->player_id,
					     "trade.prefer_bank",
					     0);	// Default to petty cash (0)
  json_t *jaccount = json_object_get (data, "account");


  if (json_is_integer (jaccount))
    {
      int requested_account_type = (int) json_integer_value (jaccount);


      if (requested_account_type != 0 && requested_account_type != 1)
	{
	  send_response_error (ctx,
			       root,
			       400,
			       "Invalid account type. Must be 0 (petty cash) or 1 (bank).");
	  return 0;
	}
      account_type = requested_account_type;	// Override with explicit request
    }
  sector_id = ctx->sector_id;
  json_t *jsec = json_object_get (data, "sector_id");


  if (json_is_integer (jsec))
    {
      sector_id = (int) json_integer_value (jsec);
    }

  json_t *jport = json_object_get (data, "port_id");
  if (json_is_integer (jport))
    {
      requested_port_id = (int) json_integer_value (jport);
    }

  if (sector_id <= 0)
    {
      send_response_error (ctx, root, 400, "Invalid sector_id.");
      return 0;
    }
  /* Trading is a current-location action.  Do not let a caller select a
   * remote sector and then settle against a port there; this check must run
   * before idempotency, turn, cargo, credit, or knowledge mutations. */
  if (sector_id != ctx->sector_id)
    {
      send_response_refused_steal (ctx, root, ERR_PORT_NOT_FOUND,
                                   "You must be in the port's sector to trade.",
                                   NULL);
      return 0;
    }
  if (!cluster_can_trade (db, sector_id, ctx->player_id))
    {
      send_response_refused_steal (ctx,
				   root,
				   REF_TURN_COST_EXCEEDS,
				   "Port refuses to trade: You are banned in this cluster.",
				   NULL);
      return 0;
    }
  jitems = json_object_get (data, "items");
  if (!json_is_array (jitems) || json_array_size (jitems) == 0)
    {
      send_response_error (ctx, root, 400, "items[] required.");
      return 0;
    }
  n = json_array_size (jitems);
  /* idempotency fast-path */
  {
    char *req_s_stored = NULL;
    char *resp_s_stored = NULL;
    if (db_ports_lookup_idemp
	(db, key, ctx->player_id, sector_id, &req_s_stored,
	 &resp_s_stored) == 0)
      {
	json_error_t jerr;
	json_t *stored_req =
	  req_s_stored ? json_loads (req_s_stored, 0, &jerr) : NULL;
	json_t *stored_receipt = resp_s_stored
	  ? json_loads (resp_s_stored, 0, &jerr) : NULL;
	int same = trade_fingerprint_matches (stored_req, data, "sell",
	                                      stored_receipt);
	if (stored_receipt)
	  json_decref (stored_receipt);
	if (req_s_stored)
	  free (req_s_stored);

	if (same)
	  {
	    json_t *stored_resp =
	      resp_s_stored ? json_loads (resp_s_stored, 0, &jerr) : NULL;
	    if (resp_s_stored)
	      free (resp_s_stored);
	    if (stored_req)
	      json_decref (stored_req);

	    if (!stored_resp)
	      {
		send_response_error (ctx, root, 500,
				     "Stored response unreadable.");
		rc = 0;
		goto cleanup;
	      }

	    send_response_ok_take (ctx, root, "trade.sell_receipt_v1",
				   &stored_resp);
	    rc = 0;
	    goto cleanup;
	  }
	if (resp_s_stored)
	  free (resp_s_stored);
	if (stored_req)
	  json_decref (stored_req);
	/* A key identifies one canonical transaction. Reject changed parameters
	 * before charging a turn or running any gameplay side effects. */
	send_response_error (ctx, root, 500, "Could not resolve idempotency race.");
	rc = 0;
	goto cleanup;
      }
  }
  /* resolve port from sector */
  if (requested_port_id > 0)
    {
      bool exists = false;
      if (db_ports_check_port_id (db, requested_port_id, &exists) == 0
	  && exists)
	{
	  int port_sector_id = 0;
	  if (db_ports_get_port_sector (db, requested_port_id,
	                                 &port_sector_id) != 0
	      || port_sector_id != ctx->sector_id)
	    {
	      send_response_refused_steal (ctx, root, ERR_PORT_NOT_FOUND,
	                                   "You must be in the port's sector to trade.",
	                                   NULL);
	      return 0;
	    }
	  port_id = requested_port_id;
	}
      else
	{
	  send_response_refused_steal (ctx, root, REF_AUTOPILOT_RUNNING,
				       "No such port_id.", NULL);
	  return 0;
	}
    }
  else
    {
      if (db_ports_check_port_sector (db, sector_id, &port_id) != 0)
	{
	  send_response_refused_steal (ctx, root, REF_AUTOPILOT_RUNNING,
				       "No port in this sector.", NULL);
	  return 0;
	}
    }

  int player_ship_id = h_get_active_ship_id (db, ctx->player_id);
  ctx->ship_id = player_ship_id;
  /* pre-load credits & cargo (outside tx is fine; final checks are atomic) */
  long long current_credits = 0;


  if (account_type == 0)
    {
      // Petty cash
      if (h_get_player_petty_cash (db, ctx->player_id, &current_credits) != 0)
	{
	  send_response_error (ctx,
			       root,
			       500, "Could not read player petty cash.");
	  return 0;
	}
    }
  else
    {
      // Bank account
      long long credits_i = 0;


      if (h_get_credits (db, "player", ctx->player_id, &credits_i) != 0)
	{
	  send_response_error (ctx,
			       root,
			       500, "Could not read player bank credits.");
	  return 0;
	}
      current_credits = (long long) credits_i;
    }
  int cur_ore = 0, cur_org = 0, cur_eq = 0, cur_colonists = 0, cur_slaves = 0, cur_weapons = 0, cur_drugs = 0, cur_holds = 0;	// Initialize to 0


  if (h_get_ship_cargo_and_holds (db, player_ship_id, &cur_ore, &cur_org, &cur_eq, &cur_colonists, &cur_slaves, &cur_weapons, &cur_drugs, &cur_holds) != 0)	// Pass new cargo types
    {
      send_response_error (ctx, root, 500, "Could not read ship cargo.");
      return 0;
    }

  n = json_array_size (jitems);
  trade_lines = calloc (n, sizeof (*trade_lines));
  if (!trade_lines)
    {
      send_response_error (ctx, root, 500, "Memory allocation error.");
      return 0;
    }
  /* validate each line & compute totals */
  for (size_t i = 0; i < n; i++)
    {
      json_t *it = json_array_get (jitems, i);
      const char *raw_commodity =
	json_string_value (json_object_get (it, "commodity"));
      int amount =
	(int) json_integer_value (json_object_get (it, "quantity"));


      if (!raw_commodity || amount <= 0)
	{
	  free_trade_lines (trade_lines, n);
	  send_response_error (ctx,
			       root,
			       400,
			       "items[] must contain {commodity, quantity>0}.");
	  return -1;
	}
      char *canonical_commodity_code =
	(char *) commodity_to_code (db, raw_commodity);


      if (!canonical_commodity_code)
	{
	  send_response_refused_steal (ctx,
				       root,
				       ERR_AUTOPILOT_PATH_INVALID,
				       "Invalid or unsupported commodity.",
				       NULL);
	  rc = 0;
	  goto cleanup;
	}
      if (!h_port_buys_commodity (db, port_id, canonical_commodity_code))
	{
	  send_response_refused_steal (ctx,
				       root,
				       ERR_AUTOPILOT_PATH_INVALID,
				       "Port is not buying this commodity right now.",
				       NULL);
	  free (canonical_commodity_code);
	  rc = 0;
	  goto cleanup;
	}

      /* Enforce per-transaction maximum quantity for this commodity at this port */
      {
	bool rule_found = false;
	porttype_commodity_rule_t rule;
	if (repo_port_commodity_rule_get(db, db_ports_get_porttype(db, port_id), canonical_commodity_code, &rule, &rule_found) == 0) {
	  if (rule_found) {
	    int base_max = db_get_config_int(db, "market.trade_qty_base_max", 0);
	    if (base_max > 0) {
	      int tx_max = (base_max * rule.qty_max_mul) / 100;
	      if (tx_max > 0 && amount > tx_max) {
		send_response_refused_steal (ctx,
					     root,
					     ERR_COMMODITY_TX_QTY_EXCEEDED,
					     "Transaction quantity limit exceeded.",
					     NULL);
		free (canonical_commodity_code);
		rc = 0;
		goto cleanup;
	      }
	    }
	  }
	}
      }

      int buy_price = h_entity_calculate_buy_price (db,
						    ENTITY_TYPE_PORT,
						    port_id,
						    canonical_commodity_code);


      if (buy_price <= 0)
	{
	  send_response_refused_steal (ctx,
				       root,
				       ERR_AUTOPILOT_PATH_INVALID,
				       "Port is not buying this commodity right now.",
				       NULL);
	  free (canonical_commodity_code);
	  rc = 0;
	  goto cleanup;
	}
      /* check cargo */
      int ore, org, eq, holds, colonists, slaves, weapons, drugs;	// Declare for new cargo types


      if (h_get_ship_cargo_and_holds (db, player_ship_id,
                                      &ore, &org, &eq,
                                      &colonists, &slaves,
                                      &weapons, &drugs, &holds) != 0)	// Pass new cargo types
	{
	  send_response_error (ctx, root, 500, "Could not read ship cargo.");
	  free (canonical_commodity_code);
	  rc = 0;
	  goto cleanup;
	}

      int have = 0;


      /* Map canonical commodity code to what the player is actually carrying */
      if (strcasecmp (canonical_commodity_code, "ORE") == 0)
	{
	  have = ore;
	}
      else if (strcasecmp (canonical_commodity_code, "ORG") == 0)
	{
	  have = org;
	}
      else if (strcasecmp (canonical_commodity_code, "EQU") == 0)
	{
	  have = eq;
	}
      /* Illegal / special commodities: check permission first, then map */
      else if (strcasecmp (canonical_commodity_code, "SLV") == 0 ||
	       strcasecmp (canonical_commodity_code, "WPN") == 0 ||
	       strcasecmp (canonical_commodity_code, "DRG") == 0)
	{
	  /* Check illegal trade for sell */
	  if (!h_can_trade_commodity (db, port_id, ctx->player_id,
				      canonical_commodity_code))
	    {
	      send_response_refused_steal (ctx,
					   root,
					   REF_SAFE_ZONE_ONLY,
					   "Forbidden: Illegal trade not permitted for this player or port.",
					   NULL);
	      free (canonical_commodity_code);
	      rc = 0;
	      goto cleanup;	/* IMPORTANT: stop here */
	    }
	  if (strcasecmp (canonical_commodity_code, "SLV") == 0)
	    {
	      have = slaves;
	    }
	  else if (strcasecmp (canonical_commodity_code, "WPN") == 0)
	    {
	      have = weapons;
	    }
	  else			/* DRG */
	    {
	      have = drugs;
	    }
	}
      else
	{
	  /* Unknown / unsupported commodity code */
	  send_response_refused_steal (ctx,
				       root,
				       ERR_SECTOR_NOT_FOUND,
				       "Unknown commodity code.", NULL);
	  free (canonical_commodity_code);
	  rc = 0;
	  goto cleanup;
	}
      if (have < amount)
	{
	  send_response_refused_steal (ctx,
				       root,
				       REF_NOT_ENOUGH_COMMODITY,
				       "You do not carry enough of that commodity.",
				       NULL);
	  free (canonical_commodity_code);
	  rc = 0;
	  goto cleanup;
	}
      long long line_credits = (long long) amount * buy_price;


      trade_lines[i].commodity = canonical_commodity_code;
      trade_lines[i].amount = amount;
      trade_lines[i].unit_price = buy_price;
      trade_lines[i].line_cost = line_credits;
      total_item_value += line_credits;
    }
  rc =
    calculate_fees (db, TX_TYPE_TRADE_SELL, total_item_value, "player",
		    &charges);
  total_credits_after_fees = total_item_value - charges.fee_total;
  if (total_credits_after_fees < 0)
    {
      free_trade_lines (trade_lines, n);
      send_response_refused_steal (ctx,
				   root,
				   REF_NO_WARP_LINK,
				   "Selling this would result in negative credits after fees.",
				   NULL);
      return 0;
    }
  /* START TRANSACTION */
  {
    db_error_t dberr;
    memset (&dberr, 0, sizeof (dberr));

    if (!db_tx_begin (db, DB_TX_IMMEDIATE, &dberr))
      {
	/* Preserve existing user-facing behaviour */
	send_response_error (ctx, root,
			     (dberr.code ? dberr.code : ERR_DB_BUSY),
			     "Database busy (tx).");
	goto cleanup;
      }
    we_started_tx = 1;
  }

  /* A rejected trade must not consume turns, decloak the ship, or persist
   * port knowledge. Apply these effects only after validation, inside the
   * same transaction as the trade so later failures roll them back. */
  TurnConsumeResult tc = h_consume_player_turn (db, ctx, 1);
  if (tc != TURN_CONSUME_SUCCESS)
    {
      handle_turn_consumption_error (ctx, tc, "trade.sell", root, NULL);
      goto fail_tx;
    }
  h_decloak_ship (db, player_ship_id);
  (void) repo_players_record_port_knowledge (db, ctx->player_id, port_id);

  receipt = json_object ();
  lines = json_array ();
  if (!receipt || !lines)
    {
      rc = 500;
      goto fail_tx;
    }
  json_object_set_new (receipt, "sector_id", json_integer (sector_id));
  json_object_set_new (receipt, "port_id", json_integer (port_id));
  json_object_set_new (receipt, "player_id", json_integer (ctx->player_id));

  char buf[64];
  h_format_credits (buf, sizeof (buf), total_item_value);
  json_object_set_new (receipt, "total_item_value", json_string (buf));

  h_format_credits (buf, sizeof (buf), charges.fee_to_bank);
  json_object_set_new (receipt, "fees", json_string (buf));

  h_format_credits (buf, sizeof (buf), total_credits_after_fees);
  json_object_set_new (receipt, "total_cost", json_string (buf));	// Alias for total_credits_after_fees in sell context

  json_object_set_new (receipt, "lines", lines);
  /* iterate items */
  for (size_t i = 0; i < n; i++)
    {
      const char *commodity = trade_lines[i].commodity;
      int amount = trade_lines[i].amount;
      long long line_credits = trade_lines[i].line_cost;
      int buy_price = trade_lines[i].unit_price;
      /* log row */
      if (db_ports_log_trade_sell
	  (db, ctx->player_id, port_id, sector_id, commodity, amount,
	   buy_price) != 0)
	{
	  goto fail_tx;
	}
      /* update ship cargo (−amount) */
      {
	int new_ship_qty = 0;

	rc =
	  h_update_ship_cargo (db, player_ship_id, commodity,
			       -amount, &new_ship_qty);
	if (rc != 0)
	  {
	    if (rc == ERR_DB_CONSTRAINT)
	      {
			  send_response_refused_steal (ctx,
						       root,
						       REF_NOT_ENOUGH_COMMODITY,
						       "You do not carry enough of that commodity (atomic check).",
						       NULL);
		
	      }
	    goto fail_tx;
	  }
      }
      /* update port inventory (+amount) */
      {
	int new_port_qty = 0;


	rc =
	  h_update_port_stock (db, port_id, commodity, amount, &new_port_qty);
	if (rc != 0)
	  {
	    if (rc == ERR_DB_CONSTRAINT)
	      {
		send_response_refused_steal (ctx,
					     root,
					     REF_TURN_COST_EXCEEDS,
					     "Port cannot accept that much cargo (atomic check).",
					     NULL);
	      }
	    goto fail_tx;
	  }
      }
      json_t *jline = json_object ();


      json_object_set_new (jline, "commodity", json_string (commodity));
      json_object_set_new (jline, "quantity", json_integer (amount));
      json_object_set_new (jline, "unit_price", json_integer (buy_price));

      char val_buf[64];
      h_format_credits (val_buf, sizeof (val_buf), line_credits);
      json_object_set_new (jline, "value", json_string (val_buf));

      json_array_append_new (lines, jline);
    }
  /* credit player (atomic helper) */
  {
    if (account_type == 0)
      {
	// Petty cash
	if (we_started_tx)
	  {
	    rc =
	      h_add_player_petty_cash_unlocked (db, ctx->player_id,
						total_credits_after_fees,
						&new_balance);
	  }
	else
	  {
	    rc =
	      h_add_player_petty_cash (db, ctx->player_id,
				       total_credits_after_fees,
				       &new_balance);
	  }
      }
    else
      {
	// Bank account
	int player_bank_account_id = -1;
	int get_account_rc =
	  h_get_account_id_unlocked (db, "player", ctx->player_id,
				     &player_bank_account_id);


	if (get_account_rc != 0)
	  {
	    rc = get_account_rc;
	  }
	else
	  {
	    rc =
	      h_add_credits_unlocked (db, player_bank_account_id,
				      total_credits_after_fees, "TRADE_SELL",
				      tx_group_id, &new_balance);
	  }
      }
    if (rc != 0)
      {
	send_response_error (ctx, root, 500, "Failed to credit player.");
	goto fail_tx;
      }
    char bal_buf[64];
    h_format_credits (bal_buf, sizeof (bal_buf), new_balance);
    json_object_set_new (receipt, "credits_remaining", json_string (bal_buf));
  }
  // Deduct total_item_value from port's bank account
  {
    long long new_port_balance = 0;
    int port_bank_account_id = -1;
    int get_account_rc =
      h_get_account_id_unlocked (db, "port", port_id, &port_bank_account_id);


    if (get_account_rc != 0)
      {
	rc = get_account_rc;
	goto fail_tx;
      }
    else
      {
	rc =
	  h_deduct_credits_unlocked (db, port_bank_account_id,
				     total_item_value, "TRADE_SELL",
				     tx_group_id, &new_port_balance);
      }
      if (rc != 0)
	{
	  if (rc == ERR_INSUFFICIENT_FUNDS)
	    {
	      send_response_refused_steal (ctx, root, ERR_INSUFFICIENT_FUNDS,
	                                   "This port cannot afford that purchase right now. Reduce the quantity or try another port; no trade was made.",
	                                   NULL);
	    }
	  goto fail_tx;
	}
  }
  // Add fees to system bank account
  if (charges.fee_to_bank > 0)
    {
      long long new_system_balance = 0;
      int system_bank_account_id = -1;
      int get_account_rc = h_get_system_account_id_unlocked (db,
							     "SYSTEM",
							     0,
							     &system_bank_account_id);


      if (get_account_rc != 0)
	{
	  rc = get_account_rc;
	  goto fail_tx;
	}
      else
	{
	  rc =
	    h_add_credits_unlocked (db, system_bank_account_id,
				    charges.fee_to_bank, "TRADE_SELL_FEE",
				    tx_group_id, &new_system_balance);
	}
      if (rc != 0)
	{
	  goto fail_tx;
	}
    }
  /* idempotency insert */
  {
    json_t *fingerprint = trade_request_fingerprint (data, "sell");
    req_s = fingerprint ? json_dumps (fingerprint, JSON_COMPACT | JSON_SORT_KEYS) : NULL;
    if (fingerprint)
      json_decref (fingerprint);
    resp_s = json_dumps (receipt, JSON_COMPACT | JSON_SORT_KEYS);

    if (db_ports_insert_idemp_sell
	(db, key, ctx->player_id, sector_id, req_s, resp_s) != 0)
      {
	/* On insert failure, rollback the gameplay transaction we started */
	if (we_started_tx)
	  {
	    db_error_t rberr;


	    memset (&rberr, 0, sizeof (rberr));
	    (void) db_tx_rollback (db, &rberr);
	    we_started_tx = 0;
	  }

	goto idempotency_race;
      }
  }
  if (we_started_tx)
    {
      db_error_t cberr;


      memset (&cberr, 0, sizeof (cberr));

      if (!db_tx_commit (db, &cberr))
	{
	  send_response_error (ctx, root, ERR_DB, "Database error.");
	  goto cleanup;
	}
      we_started_tx = 0;
    }

  /* Phase D1: Record CRIME_CONTRABAND if any illegal commodities were traded */
  {
    if (trade_lines && n > 0)
      {
        for (size_t i = 0; i < n; i++)
          {
            const char *commodity = trade_lines[i].commodity;
            if (commodity && h_is_illegal_commodity (db, commodity))
              {
                /* Illegal commodity traded; record crime */
                int crime_rc = repo_clusters_record_crime (db, ctx->player_id,
                                                            sector_id,
                                                            CRIME_CONTRABAND, 1);
                if (crime_rc < 0)
                  {
                    LOGE ("Failed to record contraband crime for player %d in sector %d",
                          ctx->player_id, sector_id);
                  }
                /* Only record once per trade (even if multiple illegal items) */
                break;
              }
          }
      }
  }

  send_response_ok_take (ctx, root, "trade.sell_receipt_v1", &receipt);
  receipt = NULL;
  goto cleanup;

fail_tx:
  if (ctx->responses_sent == responses_before)
    {
      send_response_error (ctx, root, 500, "Transaction failed");
    }
  if (we_started_tx)
    {
      db_error_t rberr;


      memset (&rberr, 0, sizeof (rberr));
      (void) db_tx_rollback (db, &rberr);
      we_started_tx = 0;
    }
  goto cleanup;
idempotency_race:
  /* transaction already rolled back if we started it; resolve via stored row */
  {
    char *req_s_stored = NULL;
    char *resp_s_stored = NULL;
    if (db_ports_lookup_idemp_race
	(db, key, ctx->player_id, sector_id, &req_s_stored,
	 &resp_s_stored) == 0)
      {
	json_error_t jerr;
	json_t *stored_req =
	  req_s_stored ? json_loads (req_s_stored, 0, &jerr) : NULL;
	json_t *stored_receipt = resp_s_stored
	  ? json_loads (resp_s_stored, 0, &jerr) : NULL;
	int same = trade_fingerprint_matches (stored_req, data, "sell",
	                                      stored_receipt);
	if (stored_receipt)
	  json_decref (stored_receipt);
	if (req_s_stored)
	  free (req_s_stored);

	if (same)
	  {
	    json_t *stored_resp =
	      resp_s_stored ? json_loads (resp_s_stored, 0, &jerr) : NULL;
	    if (resp_s_stored)
	      free (resp_s_stored);
	    if (stored_req)
	      json_decref (stored_req);

	    if (!stored_resp)
	      {
		send_response_error (ctx, root, 500,
				     "Stored response unreadable.");
		goto cleanup;
	      }

	    send_response_ok_take (ctx, root, "trade.sell_receipt_v1",
				   &stored_resp);
	    goto cleanup;
	  }
	if (resp_s_stored)
	  free (resp_s_stored);
	if (stored_req)
	  json_decref (stored_req);
      }
  }
  /* If we reach here, race not resolved */
  send_response_error (ctx, root, 500, "Could not resolve idempotency race.");
  goto cleanup;
cleanup:
  if (ctx->responses_sent == responses_before)
    {
      send_response_error (ctx, root, 500, "Internal error");
    }
  if (trade_lines)
    {
      free_trade_lines (trade_lines, n);	// Ensure freeing here
    }
  if (receipt)
    {
      json_decref (receipt);
    }
  if (req_s)
    {
      free (req_s);
    }
  if (resp_s)
    {
      free (resp_s);
    }
  return 0;
}


int
cmd_trade_buy (client_ctx_t *ctx, json_t *root)
{
  db_t *db = game_db_get_handle ();
  json_t *receipt = NULL;
  json_t *lines = NULL;
  json_t *data = NULL;
  json_t *jitems = NULL;
  int total_cargo_space_needed = 0;
  int rc = 0;
  char *req_s = NULL;
  char *resp_s = NULL;
  int sector_id = 0;
  const char *key = NULL;
  int port_id = 0;
  int requested_port_id = 0;
  long long total_item_cost = 0;
  long long total_cost_with_fees = 0;
  fee_result_t charges = { 0 };
  long long new_balance = 0;
  char tx_group_id[UUID_STR_LEN];


  if (h_generate_hex_uuid (tx_group_id, sizeof (tx_group_id)) != 0)
    {
      if (ctx)
	send_response_error (ctx, root, 500,
			     "Secure transaction ID generation failed");
      return 0;
    }

  TradeLine *trade_lines = NULL;
  size_t n = 0;
  int we_started_tx = 0;
  int responses_before = ctx->responses_sent;

  db_error_t dberr;
  db_error_clear (&dberr);

  if (!ctx || !root)
    {
      return 0;
    }

  if (!db)
    {
      send_response_error (ctx, root, 500, "No database handle.");
      return 0;
    }

  if (ctx->player_id <= 0)
    {
      send_response_refused_steal (ctx,
				   root,
				   ERR_SECTOR_NOT_FOUND,
				   "Not authenticated", NULL);
      return 0;
    }

  data = json_object_get (root, "data");
  if (!json_is_object (data))
    {
      send_response_error (ctx, root, 400, "Missing data object.");
      return 0;
    }
  if (trade_get_idempotency_key (root, data, &key) != 0)
    {
      send_response_error (ctx, root, 400, "idempotency_key required or invalid.");
      return 0;
    }
  char actual_key[UUID_STR_LEN];
  if (strcmp (key, "*generate*") == 0)
    {
      if (h_generate_hex_uuid (actual_key, sizeof (actual_key)) != 0)
	{
	  send_response_error (ctx, root, 500,
			       "Secure idempotency key generation failed");
	  return 0;
	}
      key = actual_key;
    }

  /* input */
  data = json_object_get (root, "data");
  if (!json_is_object (data))
    {
      send_response_error (ctx, root, 400, "Missing data object.");
      return 0;
    }

  int account_type = db_get_player_pref_int (db, ctx->player_id,
					     "trade.prefer_bank",
					     0);

  json_t *jaccount = json_object_get (data, "account");


  if (json_is_integer (jaccount))
    {
      int requested_account_type = (int) json_integer_value (jaccount);


      if (requested_account_type != 0 && requested_account_type != 1)
	{
	  send_response_error (ctx,
			       root,
			       400,
			       "Invalid account type. Must be 0 (petty_cash) or 1 (bank).");
	  return 0;
	}
      account_type = requested_account_type;
    }

  /* sector + port resolution */
  sector_id = ctx->sector_id;

  json_t *jport = json_object_get (data, "port_id");


  if (json_is_integer (jport))
    {
      requested_port_id = (int) json_integer_value (jport);
    }

  /* A trade cannot be directed at a remote sector.  Keep the supplied
   * sector_id as receipt metadata, but require it to identify the live
   * player location before any settlement work begins. */
  if (json_is_integer (json_object_get (data, "sector_id"))
      && json_integer_value (json_object_get (data, "sector_id"))
         != ctx->sector_id)
    {
      send_response_refused_steal (ctx, root, ERR_PORT_NOT_FOUND,
                                   "You must be in the port's sector to trade.",
                                   NULL);
      rc = 0;
      goto cleanup;
    }

  /* items */
  jitems = json_object_get (data, "items");
  if (!json_is_array (jitems))
    {
      send_response_error (ctx, root, 400, "Missing items array.");
      return 0;
    }

  /* --- idempotency replay path (read-through) --- */
  if (key && *key)
    {
      char *req_s_stored = NULL;
      char *resp_s_stored = NULL;
      if (db_ports_lookup_idemp_buy
	  (db, key, ctx->player_id, sector_id, &req_s_stored,
	   &resp_s_stored) == 0)
	{
	  json_error_t jerr;
	  json_t *stored_req =
	    req_s_stored ? json_loads (req_s_stored, 0, &jerr) : NULL;
	  json_t *stored_receipt = resp_s_stored
	    ? json_loads (resp_s_stored, 0, &jerr) : NULL;
	  int same = trade_fingerprint_matches (stored_req, data, "buy",
	                                        stored_receipt);
	  if (stored_receipt)
	    json_decref (stored_receipt);
	  if (req_s_stored)
	    free (req_s_stored);

	  if (same)
	    {
	      json_t *stored_resp =
		resp_s_stored ? json_loads (resp_s_stored, 0, &jerr) : NULL;
	      if (resp_s_stored)
		free (resp_s_stored);
	      if (stored_req)
		json_decref (stored_req);

	      if (!stored_resp)
		{
		  send_response_error (ctx, root, 500,
				       "Stored response unreadable.");
		  rc = 0;
		  goto cleanup;
		}

	      send_response_ok_take (ctx, root, "trade.buy_receipt_v1",
				     &stored_resp);
	      rc = 0;
	      goto cleanup;
	    }
	  if (resp_s_stored)
	    free (resp_s_stored);
	  if (stored_req)
	    json_decref (stored_req);
	  /* Reusing a key for a different transaction is rejected before turns or
	   * any other gameplay state can change. */
	  send_response_error (ctx, root, 500, "Could not resolve idempotency race.");
	  rc = 0;
	  goto cleanup;
	}
    }

  /* resolve port_id (if requested_port_id provided) */
  if (requested_port_id > 0)
    {
      if (db_ports_check_port_id_buy (db, requested_port_id, &port_id) != 0)
	{
	  send_response_refused_steal (ctx, root, ERR_PORT_NOT_FOUND,
				       "Port not found.", NULL);
	  rc = 0;
	  goto cleanup;
	}
      int port_sector_id = 0;
      if (db_ports_get_port_sector (db, port_id, &port_sector_id) != 0
          || port_sector_id != ctx->sector_id)
	{
	  send_response_refused_steal (ctx, root, ERR_PORT_NOT_FOUND,
	                               "You must be in the port's sector to trade.",
	                               NULL);
	  rc = 0;
	  goto cleanup;
	}
    }
  else
    {
      if (db_ports_check_port_sector_buy (db, sector_id, &port_id) != 0)
	{
	  send_response_refused_steal (ctx, root, ERR_PORT_NOT_FOUND,
				       "No port in this sector.", NULL);
	  rc = 0;
	  goto cleanup;
	}
    }

  /* Parse trade lines */
  rc = parse_trade_lines (jitems, &trade_lines, &n);
  if (rc != 0)
    {
      send_response_error (ctx, root, 400, "Invalid items.");
      rc = 0;
      goto cleanup;
    }

  /* Validate cargo capacity before we do anything expensive */
  total_cargo_space_needed = 0;
  for (size_t i = 0; i < n; i++)
    {
      total_cargo_space_needed += trade_lines[i].quantity;
    }

  int player_ship_id = h_get_active_ship_id (db, ctx->player_id);


  if (player_ship_id <= 0)
    {
      send_response_refused_steal (ctx,
				   root,
				   ERR_NO_ACTIVE_SHIP,
				   "No active ship found.", NULL);
      rc = 0;
      goto cleanup;
    }

  int cur_ore = 0, cur_org = 0, cur_eq = 0, cur_colonists = 0, cur_slaves = 0,
    cur_weapons = 0, cur_drugs = 0;
  int cur_holds = 0;


  if (h_get_ship_cargo_and_holds (db,
				  player_ship_id,
				  &cur_ore,
				  &cur_org,
				  &cur_eq,
				  &cur_colonists,
				  &cur_slaves,
				  &cur_weapons, &cur_drugs, &cur_holds) != 0)
    {
      send_response_error (ctx, root, ERR_DB, "Failed to read ship cargo.");
      rc = 0;
      goto cleanup;
    }

  int used_holds = cur_ore + cur_org + cur_eq + cur_colonists + cur_slaves +
    cur_weapons + cur_drugs;
  int free_holds = cur_holds - used_holds;


  if (total_cargo_space_needed > free_holds)
    {
      send_response_refused_steal (ctx,
				   root,
				   REF_NOT_ENOUGH_HOLDS,
				   "Not enough free cargo holds.", NULL);
      goto cleanup;
    }

  /* Validate each line for tradability, price, and stock */
  total_item_cost = 0;
  for (size_t i = 0; i < n; i++)
    {
      const char *commodity = trade_lines[i].commodity;
      int qty = trade_lines[i].quantity;


      if (!commodity || !*commodity || qty <= 0)
	{
	  send_response_error (ctx, root, 400, "Invalid trade line.");
	  goto cleanup;
	}

      /* Port must sell this commodity */
      if (!h_port_sells_commodity (db, port_id, commodity))
	{
	  send_response_refused_steal (ctx,
				       root,
				       REF_PORT_OUT_OF_STOCK,
				       "Port does not sell this commodity.",
				       NULL);
	  goto cleanup;
	}

      /* Neutral illegal-trade configuration must never grant slave purchase
       * rights. Slave acquisition is explicitly evil-only; ordinary illegal
       * commodities continue through the existing generic policy below. */
      if (strcasecmp (commodity, "SLV") == 0
          && !h_player_is_evil_aligned (db, ctx->player_id))
	{
	  send_response_refused_steal (ctx, root, ERR_ALIGNMENT_RESTRICTED,
	                               "Only evil-aligned players may acquire slaves.",
	                               NULL);
	  goto cleanup;
	}

      /* Enforce illegal goods visibility/rules */
      if (!h_can_trade_commodity (db, port_id, ctx->player_id, commodity))
	{
	  send_response_refused_steal (ctx,
				       root,
				       ERR_ALIGNMENT_RESTRICTED,
				       "You cannot trade this commodity here.",
				       NULL);
	  goto cleanup;
	}

      /* Enforce per-ship maximum holds for this commodity */
      {
	int max_holds = -1;
	int rc_max = repo_commodities_get_max_holds_per_ship(db, commodity, &max_holds);
	if (rc_max != ERR_DB_NOT_FOUND && rc_max != 0) {
	  send_response_error (ctx, root, ERR_DB, "Failed to check commodity limits.");
	  goto cleanup;
	}
	
	if (max_holds > 0) {
	  int64_t current_holds = 0;
	  if (repo_cargo_get(db, player_ship_id, commodity, &current_holds) == 0) {
	    if (current_holds + qty > max_holds) {
	      send_response_refused_steal (ctx,
					   root,
					   ERR_COMMODITY_MAX_HOLDS_EXCEEDED,
					   "Commodity hold limit exceeded for this ship.",
					   NULL);
	      goto cleanup;
	    }
	  }
	}
      }

      /* Enforce per-transaction maximum quantity for this commodity at this port */
      {
	bool rule_found = false;
	porttype_commodity_rule_t rule;
	if (repo_port_commodity_rule_get(db, db_ports_get_porttype(db, port_id), commodity, &rule, &rule_found) == 0) {
	  if (rule_found) {
	    int base_max = db_get_config_int(db, "market.trade_qty_base_max", 0);
	    if (base_max > 0) {
	      int tx_max = (base_max * rule.qty_max_mul) / 100;
	      if (tx_max > 0 && qty > tx_max) {
		send_response_refused_steal (ctx,
					     root,
					     ERR_COMMODITY_TX_QTY_EXCEEDED,
					     "Transaction quantity limit exceeded.",
					     NULL);
		goto cleanup;
	      }
	    }
	  }
	}
      }

      int unit_price = h_entity_calculate_sell_price (db,
						      ENTITY_TYPE_PORT,
						      port_id,
						      commodity);


      if (unit_price <= 0)
	{
	  send_response_refused_steal (ctx,
				       root,
				       REF_PORT_OUT_OF_STOCK,
				       "Commodity not for sale.", NULL);
	  goto cleanup;
	}

      long long line_cost = (long long) unit_price * (long long) qty;


      total_item_cost += line_cost;
    }

  rc = calculate_fees (db,
		       TX_TYPE_TRADE_BUY,
		       total_item_cost, "player", &charges);
  total_cost_with_fees = total_item_cost + charges.fee_total;


  /* Ensure balance is sufficient */
  int get_account_rc = 0;


  if (account_type == 0)
    {
      get_account_rc = h_get_player_petty_cash (db, ctx->player_id,
						&new_balance);
    }
  else
    {
      get_account_rc = db_get_player_bank_balance (db,
						   ctx->player_id,
						   &new_balance);
    }

  if (get_account_rc != 0)
    {
      send_response_error (ctx, root, ERR_DB,
			   "Could not read account balance.");
      goto cleanup;
    }

  if (new_balance < total_cost_with_fees)
    {
      send_response_refused_steal (ctx,
				   root,
				   ERR_INSUFFICIENT_FUNDS,
				   "Insufficient funds.", NULL);
      goto cleanup;
    }

  /* Build receipt JSON now (used both for response + idempotency storage) */
  receipt = json_object ();
  lines = json_array ();
  if (!receipt || !lines)
    {
      send_response_error (ctx, root, ERR_SERVER_ERROR, "Out of memory.");
      goto cleanup;
    }

  json_object_set_new (receipt, "port_id", json_integer (port_id));
  json_object_set_new (receipt, "sector_id", json_integer (sector_id));
  json_object_set_new (receipt, "player_id", json_integer (ctx->player_id));

  char buf[64];
  h_format_credits (buf, sizeof (buf), total_item_cost);
  json_object_set_new (receipt, "total_item_value", json_string (buf));

  h_format_credits (buf, sizeof (buf), charges.fee_total);
  json_object_set_new (receipt, "fees", json_string (buf));

  h_format_credits (buf, sizeof (buf), total_cost_with_fees);
  json_object_set_new (receipt, "total_cost", json_string (buf));

  json_object_set_new (receipt, "tx_group_id", json_string (tx_group_id));
  json_object_set_new (receipt, "lines", lines);

  /* ----------------- TRANSACTION ----------------- */
  db_error_clear (&dberr);
  if (!db_tx_begin (db, DB_TX_IMMEDIATE, &dberr))
    {
      send_response_error (ctx,
			   root,
			   ERR_SERVER_ERROR,
			   dberr.message[0] ? dberr.message :
			   "Could not begin transaction.");
      goto cleanup;
    }
  we_started_tx = 1;

  /* Matching replays return before this transaction. Charge a turn and
   * record the successful port interaction atomically with a new purchase,
   * after all request, mode, stock, capacity, and credit checks have passed. */
  TurnConsumeResult tc = h_consume_player_turn (db, ctx, 1);
  if (tc != TURN_CONSUME_SUCCESS)
    {
      handle_turn_consumption_error (ctx, tc, "trade.buy", root, NULL);
      goto fail_tx;
    }
  (void) repo_players_record_port_knowledge (db, ctx->player_id, port_id);

  /* 1) Post each line: update port inventory + ship cargo + trade log */
  for (size_t i = 0; i < n; i++)
    {
      const char *commodity = trade_lines[i].commodity;
      int qty = trade_lines[i].quantity;

      /* Repeat the evil-alignment gate under the settlement transaction. The
       * preflight check provides a clean refusal without charging a turn; this
       * locked-time check closes an alignment-change race before any stock or
       * cargo mutation. */
      if (strcasecmp (commodity, "SLV") == 0
          && !h_player_is_evil_aligned (db, ctx->player_id))
	{
	  send_response_refused_steal (ctx, root, ERR_ALIGNMENT_RESTRICTED,
	                               "Only evil-aligned players may acquire slaves.",
	                               NULL);
	  goto fail_tx;
	}

      int unit_price = h_entity_calculate_sell_price (db,
						      ENTITY_TYPE_PORT,
						      port_id,
						      commodity);
      int amount = qty;


      /* stock move: port sells -> subtract stock */
      rc = h_market_move_port_stock (db, port_id, commodity, -amount);
      if (rc != 0)
	{
	  send_response_error (ctx, root, ERR_DB,
			       "Failed to update port inventory.");
	  goto fail_tx;
	}

      int new_qty = 0;


      /* ship cargo update */
      rc = h_update_ship_cargo (db,
				player_ship_id, commodity, amount, &new_qty);
      if (rc != 0)
	{
	  send_response_error (ctx, root, ERR_DB,
			       "Failed to update ship cargo.");
	  goto fail_tx;
	}

      /* trade log */
      if (db_ports_log_trade_buy
	  (db, ctx->player_id, port_id, sector_id, commodity, amount,
	   unit_price) != 0)
	{
	  /* The receipt, inventory movement and trade journal are one settlement.
	   * A missing journal row makes a successful response non-replayable and
	   * breaks the conservation/audit contract, so abort the whole transaction. */
	  send_response_error (ctx, root, ERR_DB,
	                       "Failed to record trade settlement.");
	  goto fail_tx;
	}

      /* receipt line */
      json_t *line = json_object ();


      json_object_set_new (line, "commodity", json_string (commodity));
      json_object_set_new (line, "quantity", json_integer (amount));
      json_object_set_new (line, "unit_price", json_integer (unit_price));

      char val_buf[64];
      h_format_credits (val_buf, sizeof (val_buf),
			(long long) amount * unit_price);
      json_object_set_new (line, "value", json_string (val_buf));

      json_array_append_new (lines, line);
    }

  /* 2) Deduct funds + fees */
  {
    int debit_rc = 0;


    if (account_type == 0)
      {
	debit_rc = h_player_petty_cash_add (db,
					    ctx->player_id,
					    -(long long) total_cost_with_fees,
					    &new_balance);
      }
    else
      {
	debit_rc = h_player_bank_balance_add (db,
					      ctx->player_id,
					      -(long long)
					      total_cost_with_fees,
					      &new_balance);
      }

    if (debit_rc != 0)
      {
	send_response_error (ctx, root, ERR_DB, "Failed to apply payment.");
	goto fail_tx;
      }
    char bal_buf[64];
    h_format_credits (bal_buf, sizeof (bal_buf), new_balance);
    json_object_set_new (receipt, "credits_remaining", json_string (bal_buf));
  }

  /* 2.5) Credit port's bank account (IMPORTANT: Fixes liquidity drain) */
  {
    long long new_port_balance = 0;
    int port_bank_account_id = -1;
    int get_account_rc =
      h_get_account_id_unlocked (db, "port", port_id, &port_bank_account_id);

    if (get_account_rc == 0)
      {
	int port_credit_rc =
	  h_add_credits_unlocked (db, port_bank_account_id,
				 total_item_cost, "TRADE_BUY", tx_group_id,
				 &new_port_balance);
	if (port_credit_rc != 0)
	  {
	    send_response_error (ctx, root, ERR_DB,
				 "Failed to credit port settlement account.");
	    goto fail_tx;
	  }
      }
    else
      {
	send_response_error (ctx, root, ERR_DB,
				 "Failed to resolve port settlement account.");
	goto fail_tx;
      }
  }

  /* 3) Optional alignment hit if buying illegal */
  {
    int any_illegal = 0;


    for (size_t i = 0; i < n; i++)
      {
	if (h_is_illegal_commodity (db, trade_lines[i].commodity))
	  {
	    any_illegal = 1;
	    break;
	  }
      }

    if (any_illegal)
      {
	db_ports_apply_alignment_hit (db, ctx->player_id);
      }
  }

  /* 4) Store idempotency record (request/response JSON) */
  if (key && *key)
    {
      json_t *fingerprint = trade_request_fingerprint (data, "buy");
      req_s = fingerprint ? json_dumps (fingerprint, JSON_SORT_KEYS) : NULL;
      if (fingerprint)
        json_decref (fingerprint);
      resp_s = json_dumps (receipt, JSON_SORT_KEYS);

      if (!req_s || !resp_s)
	{
	  send_response_error (ctx, root, ERR_SERVER_ERROR, "Out of memory.");
	  goto fail_tx;
	}

      if (db_ports_insert_idemp_buy
	  (db, key, ctx->player_id, sector_id, req_s, resp_s) != 0)
	{
	  /* Idempotency race: someone else inserted. Resolve by read/compare. */
	  char *req_s_stored = NULL;
	  char *resp_s_stored = NULL;
	  if (db_ports_lookup_idemp_buy_race
	      (db, key, ctx->player_id, sector_id, &req_s_stored,
	       &resp_s_stored) == 0)
	    {
	      json_error_t jerr;
	      json_t *stored_req =
		req_s_stored ? json_loads (req_s_stored, 0, &jerr) : NULL;
	      json_t *stored_receipt = resp_s_stored
		? json_loads (resp_s_stored, 0, &jerr) : NULL;
	      int same = trade_fingerprint_matches (stored_req, data, "buy",
	                                            stored_receipt);
	      if (stored_receipt)
		json_decref (stored_receipt);
	      if (req_s_stored)
		free (req_s_stored);
	      if (stored_req)
		json_decref (stored_req);

	      if (same)
		{
		  /* Roll back our tx and replay stored response */
		  if (resp_s_stored)
		    free (resp_s_stored);
		  goto replay_after_race;
		}
	      if (resp_s_stored)
		free (resp_s_stored);
	    }

	  send_response_error (ctx, root, 500,
			       "Could not resolve idempotency race.");
	  goto fail_tx;
	}
    }

  /* Commit */
  db_error_clear (&dberr);
  if (we_started_tx && !db_tx_commit (db, &dberr))
    {
      db_error_t rb_err;


      db_error_clear (&rb_err);
      db_tx_rollback (db, &rb_err);
      send_response_error (ctx,
			   root,
			   ERR_SERVER_ERROR, "Could not commit transaction.");
      goto cleanup;
    }
  we_started_tx = 0;

  /* Phase D1: Record CRIME_CONTRABAND if any illegal commodities were traded */
  {
    if (trade_lines && n > 0)
      {
        for (size_t i = 0; i < n; i++)
          {
            const char *commodity = trade_lines[i].commodity;
            if (commodity && h_is_illegal_commodity (db, commodity))
              {
                /* Illegal commodity traded; record crime */
                int crime_rc = repo_clusters_record_crime (db, ctx->player_id,
                                                            ctx->sector_id,
                                                            CRIME_CONTRABAND, 1);
                if (crime_rc < 0)
                  {
                    LOGE ("Failed to record contraband crime for player %d in sector %d",
                          ctx->player_id, ctx->sector_id);
                  }
                /* Only record once per trade (even if multiple illegal items) */
                break;
              }
          }
      }
  }

  /* success response */
  send_response_ok_take (ctx, root, "trade.buy_receipt_v1", &receipt);
  receipt = NULL;
  goto cleanup;

replay_after_race:
  /* We inserted/updated state, but idempotency says someone else won; rollback and replay stored response. */
  if (we_started_tx)
    {
      db_error_t rb_err;


      db_error_clear (&rb_err);
      db_tx_rollback (db, &rb_err);
      we_started_tx = 0;
    }

  /* Re-fetch stored response and return it (same request). */
  {
    char *stored_resp_s = NULL;
    if (db_ports_replay_idemp_buy
	(db, key, ctx->player_id, sector_id, &stored_resp_s) != 0)
      {
	send_response_error (ctx, root, 500,
			     "Could not resolve idempotency race.");
	goto cleanup;
      }

    json_error_t jerr;
    json_t *stored_resp =
      stored_resp_s ? json_loads (stored_resp_s, 0, &jerr) : NULL;
    if (stored_resp_s)
      free (stored_resp_s);

    if (!stored_resp)
      {
	send_response_error (ctx, root, 500, "Stored response unreadable.");
	goto cleanup;
      }

    send_response_ok_take (ctx, root, "trade.buy_receipt_v1", &stored_resp);
    goto cleanup;
  }

fail_tx:
  if (we_started_tx)
    {
      db_error_t rb_err;


      db_error_clear (&rb_err);
      db_tx_rollback (db, &rb_err);
      we_started_tx = 0;
    }
  goto cleanup;

cleanup:
  if (ctx->responses_sent == responses_before)
    {
      send_response_error (ctx, root, 500, "Internal error");
    }
  if (trade_lines)
    {
      free_trade_lines (trade_lines, n);
    }
  if (receipt)
    {
      json_decref (receipt);
    }
  if (req_s)
    {
      free (req_s);
    }
  if (resp_s)
    {
      free (resp_s);
    }
  return 0;
}


int
h_get_port_commodity_details (db_t *db,
			      int port_id,
			      const char *commodity_code,
			      int *quantity_out,
			      int *max_capacity_out,
			      bool *buys_out, bool *sells_out)
{
  /* Preserve “always initialise outputs on failure” behaviour */
  if (quantity_out)
    {
      *quantity_out = 0;
    }
  if (max_capacity_out)
    {
      *max_capacity_out = 0;
    }
  if (buys_out)
    {
      *buys_out = false;
    }
  if (sells_out)
    {
      *sells_out = false;
    }

  if (!db || port_id <= 0 || !commodity_code)
    {
      return ERR_DB_MISUSE;
    }

  return db_ports_get_commodity_details (db, port_id, commodity_code,
					     quantity_out, max_capacity_out,
					     buys_out, sells_out);
}

static int64_t
v3_port_rule(db_t *db,const char *key,db_error_t *err)
{
  db_res_t *res=NULL;int64_t value=-1;
  if(db_query(db,"SELECT value FROM v3_port_economy_rules WHERE rule_key={1}",
      (db_bind_t[]){db_bind_text((char *)key)},1,&res,err)&&db_res_step(res,err))value=db_res_col_i64(res,0,err);
  if(res)db_res_finalize(res);
  return value;
}

static int
v3_port_claim(db_t *db,int player,const char *key,const char *action,json_t *payload,json_t **replay,db_error_t *err)
{
  char *p=json_dumps(payload,JSON_COMPACT|JSON_SORT_KEYS);if(!p)return -1;int64_t rows=0;
  int ok=db_exec_rows_affected(db,"INSERT INTO v3_port_action_receipts(player_id,request_id,action,payload,result) VALUES({1},{2},{3},{4}::jsonb,'{}'::jsonb) ON CONFLICT DO NOTHING",
    (db_bind_t[]){db_bind_i32(player),db_bind_text((char *)key),db_bind_text((char *)action),db_bind_text(p)},4,&rows,err);free(p);if(!ok)return -1;if(rows==1)return 1;
  db_res_t *res=NULL;if(!db_query(db,"SELECT action,payload::text,result::text FROM v3_port_action_receipts WHERE player_id={1} AND request_id={2} FOR UPDATE",
    (db_bind_t[]){db_bind_i32(player),db_bind_text((char *)key)},2,&res,err)||!db_res_step(res,err)){if(res)db_res_finalize(res);return -1;}
  const char *a=db_res_col_text(res,0,err),*ps=db_res_col_text(res,1,err),*rs=db_res_col_text(res,2,err);json_error_t je;
  json_t *saved=ps?json_loads(ps,0,&je):NULL,*out=rs?json_loads(rs,0,&je):NULL;int same=a&&strcmp(a,action)==0&&saved&&json_equal(saved,payload);
  db_res_finalize(res);if(saved)json_decref(saved);if(!same||!out){if(out)json_decref(out);return -2;}*replay=out;return 0;
}

int
cmd_port_upgrade(client_ctx_t *ctx,json_t *root)
{
  json_t *data=json_object_get(root,"data");int port=json_integer_value(json_object_get(data,"port_id"));
  const char *code=json_string_value(json_object_get(data,"commodity")),*key=json_string_value(json_object_get(data,"idempotency_key"));
  const char *col=code&&strcmp(code,"ORE")==0?"ore":code&&strcmp(code,"ORG")==0?"organics":code&&strcmp(code,"EQU")==0?"equipment":NULL;
  if(!ctx||ctx->player_id<=0){send_response_error(ctx,root,ERR_NOT_AUTHENTICATED,"Authentication required");return 0;}
  if(!json_is_object(data)||port<=0||!col||!key||!*key||strlen(key)>128){send_response_error(ctx,root,ERR_INVALID_ARG,"Invalid StarPort upgrade request");return 0;}
  db_t *db=game_db_get_handle();db_error_t err={0};db_res_t *res=NULL;json_t *replay=NULL;
  if(!db||!db_tx_begin(db,DB_TX_DEFAULT,&err)){send_response_error(ctx,root,ERR_DB_TX,"Could not begin StarPort upgrade");return 0;}
  json_t *payload=json_pack("{s:i,s:s}","port_id",port,"commodity",code);int claim=payload?v3_port_claim(db,ctx->player_id,key,"upgrade",payload,&replay,&err):-1;json_decref(payload);
  if(claim==0){db_tx_commit(db,&err);send_response_ok_take(ctx,root,"port.upgrade.v1",&replay);return 0;}
  if(claim<0){db_tx_rollback(db,NULL);send_response_error(ctx,root,claim==-2?ERR_DUPLICATE_REQUEST:ERR_DB_TX,"StarPort upgrade retry could not be reconciled");return 0;}
  int ship=h_get_active_ship_id(db,ctx->player_id),level=0;bool located=false;
  if(ship>0&&db_query(db,"SELECT port_id FROM ports WHERE port_id={1} AND sector_id={2} AND is_active=TRUE FOR UPDATE",(db_bind_t[]){db_bind_i32(port),db_bind_i32(ctx->sector_id)},2,&res,&err))located=db_res_step(res,&err);
  if(res){db_res_finalize(res);res=NULL;}
  if(!located||!db_query(db,"SELECT capacity_level FROM port_trade WHERE port_id={1} AND commodity={2} FOR UPDATE",(db_bind_t[]){db_bind_i32(port),db_bind_text((char *)code)},2,&res,&err)||!db_res_step(res,&err))
    {if(res)db_res_finalize(res);db_tx_rollback(db,NULL);send_response_error(ctx,root,ERR_PERMISSION_DENIED,"A matching active port and commodity are required");return 0;}
  level=db_res_col_i32(res,0,&err);db_res_finalize(res);res=NULL;
  int64_t max=v3_port_rule(db,"upgrade_max_level",&err),credits=v3_port_rule(db,"upgrade_credits_per_level",&err),materials=v3_port_rule(db,"upgrade_material_per_level",&err),capacity=v3_port_rule(db,"upgrade_capacity_per_level",&err);
  if(err.code||max<=0||level>=max||credits<0||materials<0||capacity<=0){db_tx_rollback(db,NULL);send_response_error(ctx,root,ERR_BAD_STATE,"Commodity capacity is at its configured maximum");return 0;}
  if(!db_query(db,"SELECT sector_id,onplanet,destroyed FROM ships WHERE ship_id={1} FOR UPDATE",(db_bind_t[]){db_bind_i32(ship)},1,&res,&err)||!db_res_step(res,&err))
    {if(res)db_res_finalize(res);db_tx_rollback(db,NULL);send_response_error(ctx,root,ERR_PERMISSION_DENIED,"Active ship not found");return 0;}
  int sector=db_res_col_i32(res,0,&err);bool onplanet=db_res_col_bool(res,1,&err),destroyed=db_res_col_bool(res,2,&err);db_res_finalize(res);res=NULL;
  if(err.code||sector!=ctx->sector_id||onplanet||destroyed){db_tx_rollback(db,NULL);send_response_error(ctx,root,ERR_PERMISSION_DENIED,"Your active ship must be at the StarPort");return 0;}
  int64_t cost=credits*(level+1),material=materials*(level+1),affected=0;char sql[256];
  snprintf(sql,sizeof sql,"UPDATE ships SET %s=%s-{1} WHERE ship_id={2} AND %s>={1}",col,col,col);
  if(!db_exec_rows_affected(db,sql,(db_bind_t[]){db_bind_i64(material),db_bind_i32(ship)},2,&affected,&err)||affected!=1)
    {db_tx_rollback(db,NULL);send_response_error(ctx,root,ERR_INSUFFICIENT_FUNDS,"Your ship lacks the selected commodity upgrade materials");return 0;}
  if(h_deduct_player_petty_cash_unlocked(db,ctx->player_id,cost,NULL)!=0||!db_exec(db,"UPDATE ports SET petty_cash=petty_cash+{1} WHERE port_id={2} AND is_active=TRUE",(db_bind_t[]){db_bind_i64(cost),db_bind_i32(port)},2,&err)||!db_exec(db,"UPDATE port_trade SET capacity_level=capacity_level+1 WHERE port_id={1} AND commodity={2}",(db_bind_t[]){db_bind_i32(port),db_bind_text((char *)code)},2,&err))
    {db_tx_rollback(db,NULL);send_response_error(ctx,root,ERR_INSUFFICIENT_FUNDS,"StarPort upgrade payment could not be settled");return 0;}
  json_t *out=json_pack("{s:i,s:s,s:i,s:I,s:I,s:I}","port_id",port,"commodity",code,"level",level+1,"credits_spent",(json_int_t)cost,"material_spent",(json_int_t)material,"capacity_increment",(json_int_t)capacity);
  char *out_text=out?json_dumps(out,JSON_COMPACT|JSON_SORT_KEYS):NULL;
  if(!out_text||!db_exec(db,"UPDATE v3_port_action_receipts SET result={1}::jsonb WHERE player_id={2} AND request_id={3}",(db_bind_t[]){db_bind_text(out_text),db_bind_i32(ctx->player_id),db_bind_text((char *)key)},3,&err)||!db_tx_commit(db,&err))
    {free(out_text);if(out)json_decref(out);db_tx_rollback(db,NULL);send_response_error(ctx,root,ERR_DB_TX,"StarPort upgrade rolled back");return 0;}
  free(out_text);send_response_ok_take(ctx,root,"port.upgrade.v1",&out);return 0;
}

int
cmd_combat_attack_port(client_ctx_t *ctx,json_t *root)
{
  json_t *data=json_object_get(root,"data");int port=json_integer_value(json_object_get(data,"port_id"));
  const char *key=json_string_value(json_object_get(data,"idempotency_key"));
  if(!ctx||ctx->player_id<=0){send_response_error(ctx,root,ERR_NOT_AUTHENTICATED,"Authentication required");return 0;}
  if(!json_is_object(data)||port<=0||!key||!*key||strlen(key)>128){send_response_error(ctx,root,ERR_INVALID_ARG,"Invalid StarPort attack request");return 0;}
  db_t *db=game_db_get_handle();db_error_t err={0};db_res_t *res=NULL;json_t *replay=NULL;
  if(!db||!db_tx_begin(db,DB_TX_DEFAULT,&err)){send_response_error(ctx,root,ERR_DB_TX,"Could not begin StarPort combat");return 0;}
  json_t *payload=json_pack("{s:i}","port_id",port);int claim=payload?v3_port_claim(db,ctx->player_id,key,"attack",payload,&replay,&err):-1;json_decref(payload);
  if(claim==0){
    db_tx_commit(db,&err);
    json_t *refused_code=replay?json_object_get(replay,"_refused_code"):NULL;
    if(json_is_integer(refused_code)){
      int code=(int)json_integer_value(refused_code);const char *message=json_string_value(json_object_get(replay,"_refused_message"));
      send_response_refused_steal(ctx,root,code,message?message:"Captain Z intervenes: aggression in FedSpace is forbidden.",NULL);json_decref(replay);return 0;
    }
    send_response_ok_take(ctx,root,"combat.port_strike.v1",&replay);return 0;
  }
  if(claim<0){db_tx_rollback(db,NULL);send_response_error(ctx,root,claim==-2?ERR_DUPLICATE_REQUEST:ERR_DB_TX,"StarPort attack retry could not be reconciled");return 0;}
  int ship=h_get_active_ship_id(db,ctx->player_id),durability=0,defence=0,sector=0;
  if(ship<=0||!db_query(db,"SELECT sector_id,durability,defensive_strength FROM ports WHERE port_id={1} AND is_active=TRUE FOR UPDATE",(db_bind_t[]){db_bind_i32(port)},1,&res,&err)||!db_res_step(res,&err))
    {if(res)db_res_finalize(res);db_tx_rollback(db,NULL);send_response_error(ctx,root,ERR_NOT_FOUND,"Active StarPort not found");return 0;}
  sector=db_res_col_i32(res,0,&err);durability=db_res_col_i32(res,1,&err);defence=db_res_col_i32(res,2,&err);db_res_finalize(res);res=NULL;
  repo_combat_ship_full_t attacker={0};
  if(err.code||sector!=ctx->sector_id||db_combat_load_ship_full_locked(db,ship,&attacker,false)!=0||attacker.player_id!=ctx->player_id||attacker.sector!=sector)
    {db_tx_rollback(db,NULL);send_response_error(ctx,root,ERR_PERMISSION_DENIED,"Attack requires your active ship in the StarPort sector");return 0;}
  if(attacker.combat_disabled_until>(int64_t)time(NULL))
    {db_tx_rollback(db,NULL);send_response_refused_steal(ctx,root,ERR_PERMISSION_DENIED,"Photon-disabled combat systems cannot initiate attacks or fire weapons",NULL);return 0;}
  if(sector>=1&&sector<=10){
    ship_kill_context_t kill={.victim_player_id=ctx->player_id,.victim_ship_id=ship,.killer_player_id=0,.cause=KILL_CAUSE_OTHER,.sector_id=sector};
    if(handle_ship_destruction(db,&kill)!=0){db_tx_rollback(db,NULL);send_response_error(ctx,root,ERR_DB_TX,"Captain Z enforcement could not be committed");return 0;}
    json_t *refusal=json_pack("{s:i,s:i,s:b,s:i,s:s}","port_id",port,"sector_id",sector,"fedspace_enforced",1,"_refused_code",ERR_PERMISSION_DENIED,"_refused_message","Captain Z intervenes: aggression in FedSpace is forbidden.");
    char *saved=refusal?json_dumps(refusal,JSON_COMPACT|JSON_SORT_KEYS):NULL;
    ctx->sector_id=1;
    if(!saved||!db_exec(db,"UPDATE v3_port_action_receipts SET result={1}::jsonb WHERE player_id={2} AND request_id={3}",(db_bind_t[]){db_bind_text(saved),db_bind_i32(ctx->player_id),db_bind_text((char *)key)},3,&err)||!db_tx_commit(db,&err))
      {free(saved);if(refusal)json_decref(refusal);db_tx_rollback(db,NULL);send_response_error(ctx,root,ERR_DB_TX,"Captain Z enforcement could not be committed");return 0;}
    free(saved);json_decref(refusal);
    h_send_message_to_player(db,ctx->player_id,2,"Captain Z - FedSpace Violation","Your attempted StarPort attack in protected FedSpace resulted in ship destruction and escape-pod recovery.");
    send_response_refused_steal(ctx,root,ERR_PERMISSION_DENIED,"Captain Z intervenes: aggression in FedSpace is forbidden.",NULL);return 0;
  }
  int64_t turn_cost=v3_port_rule(db,"port_attack_turn_cost",&err),new_durability=0;
  int damage=attacker.max_attack-defence;if(damage<1)damage=1;
  if(turn_cost<=0||h_consume_player_turn(db,ctx,(int)turn_cost)!=TURN_CONSUME_SUCCESS){db_tx_rollback(db,NULL);send_response_error(ctx,root,ERR_BAD_STATE,"A turn is required to attack the StarPort");return 0;}
  new_durability=(int64_t)durability-damage;if(new_durability<0)new_durability=0;
  bool destroyed=new_durability==0;
  int retaliation=defence;
  int shield_loss=attacker.shields<retaliation?attacker.shields:retaliation;
  attacker.shields-=shield_loss;int remaining=retaliation-shield_loss;
  int fighter_loss=attacker.fighters<remaining?attacker.fighters:remaining;
  attacker.fighters-=fighter_loss;remaining-=fighter_loss;
  int hull_loss=attacker.hull<remaining?attacker.hull:remaining;attacker.hull-=hull_loss;
  if(err.code||!db_exec(db,"UPDATE ports SET durability={1},is_active=CASE WHEN {2}=1 THEN FALSE ELSE is_active END WHERE port_id={3} AND is_active=TRUE",
      (db_bind_t[]){db_bind_i64(new_durability),db_bind_i32(destroyed?1:0),db_bind_i32(port)},3,&err))
    {db_tx_rollback(db,NULL);send_response_error(ctx,root,ERR_DB_TX,"StarPort attack could not be saved");return 0;}
  if(destroyed&&!db_exec(db,"UPDATE entity_stock SET quantity=0,last_updated_ts=extract(epoch from now())::bigint WHERE entity_type='port' AND entity_id={1}",(db_bind_t[]){db_bind_i32(port)},1,&err))
    {db_tx_rollback(db,NULL);send_response_error(ctx,root,ERR_DB_TX,"Destroyed StarPort stock could not be cleared");return 0;}
  if(attacker.hull<=0){ship_kill_context_t kill={.victim_player_id=ctx->player_id,.victim_ship_id=ship,.killer_player_id=0,.cause=KILL_CAUSE_COMBAT,.sector_id=sector};if(handle_ship_destruction(db,&kill)!=0){db_tx_rollback(db,NULL);send_response_error(ctx,root,ERR_DB_TX,"Retaliation destruction could not be settled");return 0;}}
  else if(db_combat_persist_ship_damage(db,ship,attacker.hull,attacker.shields,fighter_loss)!=0){db_tx_rollback(db,NULL);send_response_error(ctx,root,ERR_DB_TX,"Retaliation damage could not be saved");return 0;}
  json_t *out=json_pack("{s:i,s:i,s:i,s:i,s:i,s:b,s:i}","port_id",port,"sector_id",sector,"damage",damage,"durability_remaining",(int)new_durability,"retaliation",retaliation,"destroyed",destroyed,"shields_lost",shield_loss);
  json_object_set_new(out,"hull_lost",json_integer(hull_loss));
  json_object_set_new(out,"fighters_lost",json_integer(fighter_loss));
  json_t *event=json_deep_copy(out);
  if(!event||db_log_engine_event((long long)time(NULL),destroyed?"port.destroyed.v1":"port.attacked.v1","player",ctx->player_id,sector,event,db)!=0)
    {if(event)json_decref(event);json_decref(out);db_tx_rollback(db,NULL);send_response_error(ctx,root,ERR_DB_TX,"StarPort combat event could not be committed");return 0;}
  json_decref(event);
  char *out_text=out?json_dumps(out,JSON_COMPACT|JSON_SORT_KEYS):NULL;
  if(!out_text||!db_exec(db,"UPDATE v3_port_action_receipts SET result={1}::jsonb WHERE player_id={2} AND request_id={3}",(db_bind_t[]){db_bind_text(out_text),db_bind_i32(ctx->player_id),db_bind_text((char *)key)},3,&err)||!db_tx_commit(db,&err))
    {free(out_text);if(out)json_decref(out);db_tx_rollback(db,NULL);send_response_error(ctx,root,ERR_DB_TX,"StarPort combat transaction rolled back");return 0;}
  free(out_text);
  json_t *evt=json_deep_copy(out);if(evt){server_deliver_to_player(ctx->player_id,"player.port_strike.v1",evt);json_decref(evt);}
  send_response_ok_take(ctx,root,"combat.port_strike.v1",&out);return 0;
}
