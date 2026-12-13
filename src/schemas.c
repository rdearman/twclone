#include <jansson.h>
#include <stdbool.h>
#include "schemas.h"
#include <stdlib.h>
#include "server_log.h"
#include "server_config.h"
#include "server_envelope.h"


/*
 * =============================================================================
 * --- Forward Declarations ---
 *
 * This fixes the compilation error where schema_get() was called
 * before its static functions were defined.
 * =============================================================================
 */


/*
 * =============================================================================
 * --- Helper Functions ---
 * =============================================================================
 */
static void schema_nav_add_field (json_t *properties, const char *name,
                                  const char *type, long long minimum);
static void schema_nav_require (json_t *required, const char *field);
static json_t *schema_nav_request (const char *id, json_t *properties,
                                   json_t *required);

static char *
why_dup (const char *m)
{
  size_t n = strlen (m) + 1;
  char *p = (char *) malloc (n);
  if (p)
    {
      memcpy (p, m, n);
    }
  return p;
}


/**
 * @brief Real JSON Schema validation (minimal implementation).
 *
 * Validates payload against schema by checking:
 * - Required properties exist
 * - Type constraints match
 * - Object/array/primitive types are correct
 *
 * Returns 0 on success, -1 on validation failure.
 */
static int
validate_json_schema (json_t *schema, json_t *payload, char **why)
{
  if (!schema || !payload)
    {
      if (why)
	*why = why_dup ("schema or payload is NULL");
      return -1;
    }

  /* Get schema type */
  json_t *type_field = json_object_get (schema, "type");
  if (!type_field)
    {
      if (why)
	*why = why_dup ("schema missing 'type' field");
      return -1;
    }

  const char *expected_type = json_string_value (type_field);
  if (!expected_type)
    {
      if (why)
	*why = why_dup ("schema 'type' is not a string");
      return -1;
    }

  /* Validate type match */
  if (strcmp (expected_type, "object") == 0)
    {
      if (!json_is_object (payload))
	{
	  if (why)
	    *why = why_dup ("expected object, got different type");
	  return -1;
	}

      /* Check required properties */
      json_t *required = json_object_get (schema, "required");
      if (required && json_is_array (required))
	{
	  size_t i;
	  json_t *key;
	  json_array_foreach (required, i, key)
	  {
	    const char *prop = json_string_value (key);
	    if (!prop)
	      continue;

	    if (!json_object_get (payload, prop))
	      {
		if (why)
		  {
		    char buf[256];
		    snprintf (buf, sizeof (buf),
			      "missing required property: %s", prop);
		    *why = why_dup (buf);
		  }
		return -1;
	      }
	  }
	}

      /* Check properties types */
      json_t *properties = json_object_get (schema, "properties");
      if (properties && json_is_object (properties))
	{
	  const char *key;
	  json_t *value;
	  json_object_foreach (payload, key, value)
	  {
	    json_t *prop_schema = json_object_get (properties, key);
	    if (!prop_schema)
	      continue;		/* additionalProperties handling - for now allow */

	    json_t *prop_type = json_object_get (prop_schema, "type");
	    if (!prop_type)
	      continue;

	    const char *prop_type_str = json_string_value (prop_type);
	    if (!prop_type_str)
	      continue;

	    /* Type validation */
	    if (strcmp (prop_type_str, "string") == 0
		&& !json_is_string (value))
	      {
		if (why)
		  {
		    char buf[256];
		    snprintf (buf, sizeof (buf),
			      "property '%s' must be string", key);
		    *why = why_dup (buf);
		  }
		return -1;
	      }
	    else if (strcmp (prop_type_str, "integer") == 0
		     && !json_is_integer (value))
	      {
		if (why)
		  {
		    char buf[256];
		    snprintf (buf, sizeof (buf),
			      "property '%s' must be integer", key);
		    *why = why_dup (buf);
		  }
		return -1;
	      }
	    else if (strcmp (prop_type_str, "number") == 0
		     && !json_is_number (value))
	      {
		if (why)
		  {
		    char buf[256];
		    snprintf (buf, sizeof (buf),
			      "property '%s' must be number", key);
		    *why = why_dup (buf);
		  }
		return -1;
	      }
	    else if (strcmp (prop_type_str, "boolean") == 0
		     && !json_is_boolean (value))
	      {
		if (why)
		  {
		    char buf[256];
		    snprintf (buf, sizeof (buf),
			      "property '%s' must be boolean", key);
		    *why = why_dup (buf);
		  }
		return -1;
	      }
	    else if (strcmp (prop_type_str, "array") == 0
		     && !json_is_array (value))
	      {
		if (why)
		  {
		    char buf[256];
		    snprintf (buf, sizeof (buf),
			      "property '%s' must be array", key);
		    *why = why_dup (buf);
		  }
		return -1;
	      }
	    else if (strcmp (prop_type_str, "object") == 0
		     && !json_is_object (value))
	      {
		if (why)
		  {
		    char buf[256];
		    snprintf (buf, sizeof (buf),
			      "property '%s' must be object", key);
		    *why = why_dup (buf);
		  }
		return -1;
	      }
	  }
	}
    }
  else if (strcmp (expected_type, "array") == 0)
    {
      if (!json_is_array (payload))
	{
	  if (why)
	    *why = why_dup ("expected array, got different type");
	  return -1;
	}
    }
  else if (strcmp (expected_type, "string") == 0)
    {
      if (!json_is_string (payload))
	{
	  if (why)
	    *why = why_dup ("expected string, got different type");
	  return -1;
	}
    }
  else if (strcmp (expected_type, "integer") == 0)
    {
      if (!json_is_integer (payload))
	{
	  if (why)
	    *why = why_dup ("expected integer, got different type");
	  return -1;
	}
    }
  else if (strcmp (expected_type, "number") == 0)
    {
      if (!json_is_number (payload))
	{
	  if (why)
	    *why = why_dup ("expected number, got different type");
	  return -1;
	}
    }
  else if (strcmp (expected_type, "boolean") == 0)
    {
      if (!json_is_boolean (payload))
	{
	  if (why)
	    *why = why_dup ("expected boolean, got different type");
	  return -1;
	}
    }
  else if (strcmp (expected_type, "null") == 0)
    {
      if (!json_is_null (payload))
	{
	  if (why)
	    *why = why_dup ("expected null, got different type");
	  return -1;
	}
    }

  if (why)
    *why = NULL;
  return 0;
}


/*
 * =============================================================================
 * --- PUBLIC API: C2S Schema Registry ---
 * =============================================================================
 */

#include <pthread.h>

static pthread_mutex_t g_schema_mu = PTHREAD_MUTEX_INITIALIZER;


typedef struct schema_entry
{
  const char *key;
  json_t *schema;		/* cache owns this ref */


  json_t *(*builder) (void);
} schema_entry_t;

/* Define the builders locally as needed or via externs */
extern json_t *schema_envelope (void);
extern json_t *schema_auth_login (void);
extern json_t *schema_auth_register (void);
extern json_t *schema_auth_logout (void);
extern json_t *schema_auth_refresh (void);
extern json_t *schema_auth_mfa_totp_verify (void);
extern json_t *schema_admin_notice (void);
extern json_t *schema_admin_shutdown_warning (void);
extern json_t *schema_system_capabilities (void);
extern json_t *schema_system_describe_schema (void);
extern json_t *schema_system_hello (void);
extern json_t *schema_system_disconnect (void);
extern json_t *schema_session_ping (void);
extern json_t *schema_session_hello (void);
extern json_t *schema_session_disconnect (void);
extern json_t *schema_ship_inspect (void);
extern json_t *schema_ship_rename (void);
extern json_t *schema_ship_reregister (void);
extern json_t *schema_ship_claim (void);
extern json_t *schema_ship_status (void);
extern json_t *schema_ship_tow_status (void);
extern json_t *schema_ship_tow_status_response (void);
extern json_t *schema_ship_tow (void);
extern json_t *schema_ship_tow_engaged (void);
extern json_t *schema_ship_tow_disengaged (void);
extern json_t *schema_ship_info (void);
extern json_t *schema_ship_sell (void);
extern json_t *schema_ship_sold_response (void);
extern json_t *schema_ship_transfer (void);
extern json_t *schema_ship_transfer_cargo (void);
extern json_t *schema_ship_jettison (void);
extern json_t *schema_ship_upgrade (void);
extern json_t *schema_ship_repair (void);
extern json_t *schema_ship_self_destruct (void);
extern json_t *schema_hardware_list (void);
extern json_t *schema_hardware_buy (void);
extern json_t *schema_port_info (void);
extern json_t *schema_port_status (void);
extern json_t *schema_port_describe (void);
extern json_t *schema_port_rob (void);
extern json_t *schema_trade_port_info (void);
extern json_t *schema_trade_buy (void);
extern json_t *schema_trade_sell (void);
extern json_t *schema_trade_quote (void);
extern json_t *schema_trade_jettison (void);
extern json_t *schema_trade_offer (void);
extern json_t *schema_trade_accept (void);
extern json_t *schema_trade_cancel (void);
extern json_t *schema_trade_offer_created_response (void);
extern json_t *schema_trade_offer_accepted_response (void);
extern json_t *schema_trade_offer_cancelled_response (void);
extern json_t *schema_trade_offer_expired_response (void);
extern json_t *schema_sector_notice_event (void);
extern json_t *schema_ferengi_traders_response (void);
extern json_t *schema_ferengi_deal_response (void);
extern json_t *schema_ferengi_offer_event (void);
extern json_t *schema_trade_history (void);
extern json_t *schema_move_describe_sector (void);
extern json_t *schema_move_scan (void);
extern json_t *schema_move_warp (void);
extern json_t *schema_move_pathfind (void);
extern json_t *schema_move_autopilot_start (void);
extern json_t *schema_move_autopilot_stop (void);
extern json_t *schema_move_autopilot_status (void);
extern json_t *schema_move_autopilot_control (void);
extern json_t *schema_move_autopilot_route_response (void);
extern json_t *schema_move_autopilot_status_response (void);
extern json_t *schema_move_autopilot_stop_response (void);
extern json_t *schema_move_autopilot_control_response (void);
extern json_t *schema_sector_info (void);
extern json_t *schema_sector_search (void);
extern json_t *schema_sector_set_beacon (void);
extern json_t *schema_sector_scan_density (void);
extern json_t *schema_sector_scan (void);
extern json_t *schema_planet_genesis (void);
extern json_t *schema_planet_info (void);
extern json_t *schema_planet_emancipate (void);
extern json_t *schema_planet_view_response (void);
extern json_t *schema_planet_emancipated_response (void);
extern json_t *schema_planet_harvest_response (void);
extern json_t *schema_planet_fighters_transfer (void);
extern json_t *schema_planet_rename (void);
extern json_t *schema_planet_land (void);
extern json_t *schema_planet_launch (void);
extern json_t *schema_planet_transfer_ownership (void);
extern json_t *schema_planet_claim (void);
extern json_t *schema_planet_detonate (void);
extern json_t *schema_planet_detonation_placed_response (void);
extern json_t *schema_planet_harvest (void);
extern json_t *schema_planet_trade_port (void);
extern json_t *schema_planet_port_construct (void);
extern json_t *schema_planet_deposit (void);
extern json_t *schema_planet_colonists_allocate (void);
extern json_t *schema_planet_withdraw (void);
extern json_t *schema_planet_genesis_create (void);
extern json_t *schema_player_set_trade_account_preference (void);
extern json_t *schema_player_my_info (void);
extern json_t *schema_player_computer_recommend_routes (void);
extern json_t *schema_player_computer_trade_routes_response (void);
extern json_t *schema_player_info (void);
extern json_t *schema_bank_balance (void);
extern json_t *schema_corp_no_args (void);
extern json_t *schema_corp_create (void);
extern json_t *schema_corp_join (void);
extern json_t *schema_corp_roster (void);
extern json_t *schema_corp_target_player (void);
extern json_t *schema_corp_amount (void);
extern json_t *schema_corp_statement (void);
extern json_t *schema_nav_no_args (void);
extern json_t *schema_nav_bookmark_add (void);
extern json_t *schema_nav_bookmark_remove (void);
extern json_t *schema_nav_bookmark_set (void);
extern json_t *schema_nav_avoid_sector (void);
extern json_t *schema_nav_avoid_set (void);
extern json_t *schema_note_list (void);
extern json_t *schema_note_set (void);
extern json_t *schema_note_delete (void);
extern json_t *schema_player_get_prefs (void);
extern json_t *schema_player_set_prefs (void);
extern json_t *schema_player_get_settings (void);
extern json_t *schema_player_set_settings (void);
extern json_t *schema_player_get_topics (void);
extern json_t *schema_player_set_topics (void);
extern json_t *schema_move_transwarp (void);
extern json_t *schema_dock_status (void);
extern json_t *schema_news_no_args (void);
extern json_t *schema_shipyard_upgrade (void);
extern json_t *schema_shipyard_sell (void);
extern json_t *schema_shipyard_list_response (void);
extern json_t *schema_shipyard_upgraded_response (void);
extern json_t *schema_bank_history (void);
extern json_t *schema_bank_leaderboard (void);
extern json_t *schema_bank_orders_created_response (void);
extern json_t *schema_bank_orders_list_response (void);
extern json_t *schema_bank_orders_cancelled_response (void);
extern json_t *schema_player_list_online_request (void);
extern json_t *schema_player_list_online_response (void);
extern json_t *schema_port_update (void);
extern json_t *schema_citadel_build (void);
extern json_t *schema_citadel_upgrade (void);
extern json_t *schema_combat_attack (void);
extern json_t *schema_combat_deploy_fighters (void);
extern json_t *schema_combat_lay_mines (void);
extern json_t *schema_combat_sweep_mines (void);
extern json_t *schema_combat_status (void);
extern json_t *schema_combat_fire_photon (void);
extern json_t *schema_fighters_recall (void);
extern json_t *schema_combat_deploy_mines (void);
extern json_t *schema_mines_recall (void);
extern json_t *schema_deploy_fighters_list (void);
extern json_t *schema_deploy_mines_list (void);
extern json_t *schema_chat_send (void);
extern json_t *schema_chat_broadcast (void);
extern json_t *schema_chat_history (void);
extern json_t *schema_mail_send (void);
extern json_t *schema_mail_inbox (void);
extern json_t *schema_mail_read (void);
extern json_t *schema_mail_delete (void);
extern json_t *schema_sys_notice_create (void);
extern json_t *schema_notice_list (void);
extern json_t *schema_events_resume (void);
extern json_t *schema_events_resume_response (void);
extern json_t *schema_notice_ack (void);
extern json_t *schema_insurance_policies_list (void);
extern json_t *schema_insurance_policies_buy (void);
extern json_t *schema_insurance_claim_file (void);
extern json_t *schema_fine_list (void);
extern json_t *schema_fine_pay (void);
extern json_t *schema_news_read (void);
extern json_t *schema_subscribe_add (void);
extern json_t *schema_subscribe_remove (void);
extern json_t *schema_subscribe_list (void);
extern json_t *schema_subscribe_catalog (void);
extern json_t *schema_bulk_execute (void);

static schema_entry_t g_schema_table[] = {
  {"envelope", NULL, schema_envelope},
  {"auth.login", NULL, schema_auth_login},
  {"auth.register", NULL, schema_auth_register},
  {"auth.logout", NULL, schema_auth_logout},
  {"auth.refresh", NULL, schema_auth_refresh},
  {"auth.mfa_totp_verify", NULL, schema_auth_mfa_totp_verify},
  {"admin.notice", NULL, schema_admin_notice},
  {"admin.shutdown_warning", NULL, schema_admin_shutdown_warning},
  {"system.capabilities", NULL, schema_system_capabilities},
  {"system.describe_schema", NULL, schema_system_describe_schema},
  {"system.hello", NULL, schema_system_hello},
  {"system.disconnect", NULL, schema_system_disconnect},
  {"session.ping", NULL, schema_session_ping},
  {"session.hello", NULL, schema_session_hello},
  {"session.disconnect", NULL, schema_session_disconnect},
  {"ship.inspect", NULL, schema_ship_inspect},
  {"ship.rename", NULL, schema_ship_rename},
  {"ship.reregister", NULL, schema_ship_reregister},
  {"ship.claim", NULL, schema_ship_claim},
  {"ship.status", NULL, schema_ship_status},
  {"ship.tow.status", NULL, schema_ship_tow_status},
  {"ship.tow.status.response", NULL, schema_ship_tow_status_response},
  {"ship.tow", NULL, schema_ship_tow},
  {"ship.tow.engaged", NULL, schema_ship_tow_engaged},
  {"ship.tow.disengaged", NULL, schema_ship_tow_disengaged},
  {"ship.info", NULL, schema_ship_info},
  {"ship.sell", NULL, schema_ship_sell},
  {"ship.sold_v1", NULL, schema_ship_sold_response},
  {"ship.transfer", NULL, schema_ship_transfer},
  {"ship.transfer_cargo", NULL, schema_ship_transfer_cargo},
  {"ship.jettison", NULL, schema_ship_jettison},
  {"ship.upgrade", NULL, schema_ship_upgrade},
  {"ship.repair", NULL, schema_ship_repair},
  {"ship.self_destruct", NULL, schema_ship_self_destruct},
  {"hardware.list", NULL, schema_hardware_list},
  {"hardware.buy", NULL, schema_hardware_buy},
  {"port.info", NULL, schema_port_info},
  {"port.upgrade", NULL, schema_port_upgrade},
  {"port.status", NULL, schema_port_status},
  {"port.describe", NULL, schema_port_describe},
  {"port.rob", NULL, schema_port_rob},
  {"trade.port_info", NULL, schema_trade_port_info},
  {"trade.buy", NULL, schema_trade_buy},
  {"trade.sell", NULL, schema_trade_sell},
  {"trade.quote", NULL, schema_trade_quote},
  {"trade.jettison", NULL, schema_trade_jettison},
  {"trade.offer", NULL, schema_trade_offer},
  {"trade.offers", NULL, schema_trade_offers},
  {"trade.accept", NULL, schema_trade_accept},
  {"trade.cancel", NULL, schema_trade_cancel},
  {"trade.history", NULL, schema_trade_history},
  {"trade.offer.created_v1", NULL, schema_trade_offer_created_response},
  {"trade.offer.accepted_v1", NULL, schema_trade_offer_accepted_response},
  {"trade.offer.cancelled_v1", NULL, schema_trade_offer_cancelled_response},
  {"trade.offer.expired_v1", NULL, schema_trade_offer_expired_response},
  {"sector.notice", NULL, schema_sector_notice_event},
  {"ferengi.traders_v1", NULL, schema_ferengi_traders_response},
  {"ferengi.deal.accepted_v1", NULL, schema_ferengi_deal_response},
  {"ferengi.deal.rejected_v1", NULL, schema_ferengi_deal_response},
  {"ferengi.deal.expired_v1", NULL, schema_ferengi_deal_response},
  {"ferengi.trader.offer_v1", NULL, schema_ferengi_offer_event},
  {"move.describe_sector", NULL, schema_move_describe_sector},
  {"move.scan", NULL, schema_move_scan},
  {"move.warp", NULL, schema_move_warp},
  {"move.pathfind", NULL, schema_move_pathfind},
  {"move.autopilot_start", NULL, schema_move_autopilot_start},
  {"move.autopilot_stop", NULL, schema_move_autopilot_stop},
  {"move.autopilot_status", NULL, schema_move_autopilot_status},
  {"move.autopilot.control", NULL, schema_move_autopilot_control},
  {"move.autopilot.route_v1", NULL, schema_move_autopilot_route_response},
  {"move.autopilot.status_v1", NULL, schema_move_autopilot_status_response},
  {"move.autopilot.stopped_v1", NULL, schema_move_autopilot_stop_response},
  {"move.autopilot.controlled_v1", NULL, schema_move_autopilot_control_response},
  {"sector.info", NULL, schema_sector_info},
  {"sector.search", NULL, schema_sector_search},
  {"sector.set_beacon", NULL, schema_sector_set_beacon},
  {"sector.scan_density", NULL, schema_sector_scan_density},
  {"sector.scan", NULL, schema_sector_scan},
  {"planet.genesis", NULL, schema_planet_genesis},
  {"planet.info", NULL, schema_planet_info},
  {"planet.emancipate", NULL, schema_planet_emancipate},
  {"planet.view_v1", NULL, schema_planet_view_response},
  {"planet.emancipated_v1", NULL, schema_planet_emancipated_response},
  {"planet.fighters.transfer", NULL, schema_planet_fighters_transfer},
  {"planet.rename", NULL, schema_planet_rename},
  {"planet.land", NULL, schema_planet_land},
  {"planet.launch", NULL, schema_planet_launch},
  {"planet.transfer_ownership", NULL, schema_planet_transfer_ownership},
  {"planet.claim", NULL, schema_planet_claim},
  {"planet.detonate", NULL, schema_planet_detonate},
  {"planet.detonation.placed_v1", NULL, schema_planet_detonation_placed_response},
  {"planet.harvest", NULL, schema_planet_harvest},
  {"planet.trade.port", NULL, schema_planet_trade_port},
  {"planet.port.construct", NULL, schema_planet_port_construct},
  {"planet.harvest_v1", NULL, schema_planet_harvest_response},
  {"planet.deposit", NULL, schema_planet_deposit},
  {"planet.colonists.allocate", NULL, schema_planet_colonists_allocate},
  {"planet.withdraw", NULL, schema_planet_withdraw},
  {"planet.genesis_create", NULL, schema_planet_genesis_create},
  {"player.set_trade_account_preference", NULL,
   schema_player_set_trade_account_preference},
  {"player.my_info", NULL, schema_player_my_info},
  {"player.computer.recommend_routes", NULL,
   schema_player_computer_recommend_routes},
  {"player.computer.trade_routes", NULL,
   schema_player_computer_trade_routes_response},
  {"player.info", NULL, schema_player_info},
  {"bank.balance", NULL, schema_bank_balance},
  {"corp.balance", NULL, schema_corp_no_args},
  {"corp.create", NULL, schema_corp_create},
  {"corp.deposit", NULL, schema_corp_amount},
  {"corp.dissolve", NULL, schema_corp_no_args},
  {"corp.invite", NULL, schema_corp_target_player},
  {"corp.join", NULL, schema_corp_join},
  {"corp.kick", NULL, schema_corp_target_player},
  {"corp.leave", NULL, schema_corp_no_args},
  {"corp.list", NULL, schema_corp_no_args},
  {"corp.roster", NULL, schema_corp_roster},
  {"corp.statement", NULL, schema_corp_statement},
  {"corp.status", NULL, schema_corp_no_args},
  {"corp.transfer_ceo", NULL, schema_corp_target_player},
  {"corp.member.transfer", NULL, schema_corp_member_transfer},
  {"corp.withdraw", NULL, schema_corp_amount},
  {"nav.avoid.add", NULL, schema_nav_avoid_sector},
  {"nav.avoid.list", NULL, schema_nav_no_args},
  {"nav.avoid.remove", NULL, schema_nav_avoid_sector},
  {"nav.avoid.set", NULL, schema_nav_avoid_set},
  {"nav.bookmark.add", NULL, schema_nav_bookmark_add},
  {"nav.bookmark.list", NULL, schema_nav_no_args},
  {"nav.bookmark.remove", NULL, schema_nav_bookmark_remove},
  {"nav.bookmark.set", NULL, schema_nav_bookmark_set},
  {"notes.delete", NULL, schema_note_delete},
  {"notes.list", NULL, schema_note_list},
  {"notes.set", NULL, schema_note_set},
  {"player.get_prefs", NULL, schema_player_get_prefs},
  {"player.set_prefs", NULL, schema_player_set_prefs},
  {"player.get_settings", NULL, schema_player_get_settings},
  {"player.set_settings", NULL, schema_player_set_settings},
  {"player.get_subscriptions", NULL, schema_player_get_topics},
  {"player.get_topics", NULL, schema_player_get_topics},
  {"player.set_subscriptions", NULL, schema_player_set_topics},
  {"player.set_topics", NULL, schema_player_set_topics},
  {"move.transwarp", NULL, schema_move_transwarp},
  {"dock.status", NULL, schema_dock_status},
  {"news.get_feed", NULL, schema_news_no_args},
  {"news.mark_feed_read", NULL, schema_news_no_args},
  {"shipyard.list_v1", NULL, schema_shipyard_list_response},
  {"shipyard.upgraded_v1", NULL, schema_shipyard_upgraded_response},
  {"shipyard.list", NULL, schema_nav_no_args},
  {"shipyard.upgrade", NULL, schema_shipyard_upgrade},
  {"shipyard.sell", NULL, schema_shipyard_sell},
  {"player.get_avoids", NULL, schema_nav_no_args},
  {"player.get_bookmarks", NULL, schema_nav_no_args},
  {"player.get_notes", NULL, schema_note_list},
  {"player.set_avoids", NULL, schema_nav_avoid_set},
  {"player.set_bookmarks", NULL, schema_nav_bookmark_set},
  {"bank.deposit", NULL, schema_bank_deposit},
  {"bank.transfer", NULL, schema_bank_transfer},
  {"bank.withdraw", NULL, schema_bank_withdraw},
  {"bank.history", NULL, schema_bank_history},
  {"bank.leaderboard", NULL, schema_bank_leaderboard},
  {"bank.orders.created", NULL, schema_bank_orders_created_response},
  {"bank.orders.list_v1", NULL, schema_bank_orders_list_response},
  {"bank.orders.cancelled", NULL, schema_bank_orders_cancelled_response},
  {"player.list_online_request", NULL, schema_player_list_online_request},
  {"player.list_online_response", NULL, schema_player_list_online_response},
  {"port.update", NULL, schema_port_update},
  {"citadel.build", NULL, schema_citadel_build},
  {"citadel.upgrade", NULL, schema_citadel_upgrade},
  {"combat.attack", NULL, schema_combat_attack},
  {"combat.attack.port", NULL, schema_combat_attack_port},
  {"combat.attack_planet", NULL, schema_combat_attack_planet},
  {"combat.deploy_fighters", NULL, schema_combat_deploy_fighters},
  {"combat.lay_mines", NULL, schema_combat_lay_mines},
  {"combat.sweep_mines", NULL, schema_combat_sweep_mines},
  {"combat.status", NULL, schema_combat_status},
  {"combat.fire_photon", NULL, schema_combat_fire_photon},
  {"fighters.recall", NULL, schema_fighters_recall},
  {"combat.deploy_mines", NULL, schema_combat_deploy_mines},
  {"mines.recall", NULL, schema_mines_recall},
  {"deploy.fighters.list", NULL, schema_deploy_fighters_list},
  {"deploy.mines.list", NULL, schema_deploy_mines_list},
  {"chat.send", NULL, schema_chat_send},
  {"chat.broadcast", NULL, schema_chat_broadcast},
  {"chat.history", NULL, schema_chat_history},
  {"mail.send", NULL, schema_mail_send},
  {"mail.inbox", NULL, schema_mail_inbox},
  {"mail.read", NULL, schema_mail_read},
  {"mail.delete", NULL, schema_mail_delete},
  {"sys.notice.create", NULL, schema_sys_notice_create},
  {"sys.cron.planet_tick_once", NULL, schema_placeholder},
  {"sys.cron.npc_step_once", NULL, schema_placeholder},
  {"sys.cron.slave_unrest_once", NULL, schema_placeholder},
  {"sys.cron.advance_to", NULL, schema_placeholder},
  {"sys.cron.citadel_reap_once", NULL, schema_placeholder},
  {"notice.list", NULL, schema_notice_list},
  {"events.resume", NULL, schema_events_resume},
  {"events.resume.response", NULL, schema_events_resume_response},
  {"notice.ack", NULL, schema_notice_ack},
  {"insurance.policies_list", NULL, schema_insurance_policies_list},
  {"insurance.policies_buy", NULL, schema_insurance_policies_buy},
  {"insurance.claim_file", NULL, schema_insurance_claim_file},
  {"fine.list", NULL, schema_fine_list},
  {"fine.pay", NULL, schema_fine_pay},
  {"news.read", NULL, schema_news_read},
  {"subscribe.add", NULL, schema_subscribe_add},
  {"subscribe.remove", NULL, schema_subscribe_remove},
  {"subscribe.list", NULL, schema_subscribe_list},
  {"subscribe.catalog", NULL, schema_subscribe_catalog},
  {"bulk.execute", NULL, schema_bulk_execute},
};


json_t *
schema_placeholder (void)
{
  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/placeholder.json"));
  json_object_set_new (root, "$comment", json_string ("Not yet implemented"));
  json_object_set_new (root, "type", json_string ("object"));
  return root;
}


json_t *
schema_get (const char *key)
{
  if (!key)
    {
      return NULL;
    }

  pthread_mutex_lock (&g_schema_mu);

  for (size_t i = 0; i < sizeof (g_schema_table) / sizeof (g_schema_table[0]);
       i++)
    {
      schema_entry_t *e = &g_schema_table[i];


      if (strcasecmp (e->key, key) == 0)
	{
	  if (!e->schema)
	    {
	      if (e->builder)
		{
		  e->schema = e->builder ();
		}
	    }
	  json_t *out = e->schema ? json_incref (e->schema) : NULL;


	  pthread_mutex_unlock (&g_schema_mu);
	  return out;
	}
    }

  pthread_mutex_unlock (&g_schema_mu);

  /* Fallback to registry if not in our table */
  return loop_get_schema_for_command (key);
}


void
schema_shutdown (void)
{
  pthread_mutex_lock (&g_schema_mu);
  for (size_t i = 0; i < sizeof (g_schema_table) / sizeof (g_schema_table[0]);
       i++)
    {
      if (g_schema_table[i].schema)
	{
	  json_decref (g_schema_table[i].schema);
	  g_schema_table[i].schema = NULL;
	}
    }
  pthread_mutex_unlock (&g_schema_mu);
}


json_t *
schema_keys (void)
{
  return loop_get_all_schema_keys ();
}


json_t *
capabilities_build (void)
{
  /* Keep it simple & static for now; you can wire real versions later */
  json_t *root = json_object ();
  json_object_set_new (root, "server", json_string ("twclone/0.1-dev"));


  json_t *protocol = json_object ();


  json_object_set_new (protocol, "version", json_string ("1.0"));
  json_object_set_new (protocol, "min", json_string ("1.0"));
  json_object_set_new (protocol, "max", json_string ("1.x"));
  json_object_set_new (root, "protocol", protocol);


  json_t *namespaces = json_array ();


  json_array_append_new (namespaces, json_string ("system"));
  json_array_append_new (namespaces, json_string ("auth"));
  json_array_append_new (namespaces, json_string ("player"));
  json_array_append_new (namespaces, json_string ("move"));
  json_array_append_new (namespaces, json_string ("trade"));
  json_array_append_new (namespaces, json_string ("ship"));
  json_array_append_new (namespaces, json_string ("sector"));
  json_array_append_new (namespaces, json_string ("combat"));
  json_array_append_new (namespaces, json_string ("planet"));
  json_array_append_new (namespaces, json_string ("citadel"));
  json_array_append_new (namespaces, json_string ("chat"));
  json_array_append_new (namespaces, json_string ("mail"));
  json_array_append_new (namespaces, json_string ("subscribe"));
  json_array_append_new (namespaces, json_string ("bulk"));
  json_object_set_new (root, "namespaces", namespaces);


  json_t *limits = json_object ();


  json_object_set_new (limits, "max_frame_bytes", json_integer (65536));
  json_object_set_new (limits, "max_bulk", json_integer (50));
  json_object_set_new (root, "limits", limits);


  json_t *features = json_object ();


  json_object_set_new (features, "subscriptions", json_boolean (1));
  json_object_set_new (features, "bulk", json_boolean (1));
  json_object_set_new (features, "partial", json_boolean (1));
  json_object_set_new (features, "idempotency", json_boolean (1));
  json_object_set_new (features, "schemas", json_boolean (1));
  json_object_set_new (root, "features", features);


  return root;
}


/*
 * =============================================================================
 * --- PUBLIC API: C2S Schema Validation ---
 * =============================================================================
 */
int
schema_validate_payload (const char *type, json_t *payload, char **why)
{
  if (why)
    {
      *why = NULL;
    }
  if (!type || !*type)
    {
      if (why)
	{
	  *why = why_dup ("command type missing");
	}
      return -1;
    }

  // Handle NULL payload by treating it as an empty object
  json_t JSON_AUTO *temp_payload = NULL; // Declared with JSON_AUTO for automatic cleanup
  if (!payload)
    {
      temp_payload = json_object(); // Create an empty JSON object
      payload = temp_payload; // Use the empty object for validation
    }

  if (!json_is_object(payload))
    {
      if (why)
	{
	  *why = why_dup ("payload must be an object");
	}
      return -1;
    }
  /* 1. GET THE SCHEMA from your registry */
  json_t *schema = schema_get (type);


  if (!schema)
    {
      if (why)
	{
	  *why = why_dup ("Unknown command type");
	}
      return -1;
    }

  /*
   * ===================================================================
   * === ADD YOUR DEBUG CODE HERE ===
   * We only want to print if the type matches
   */

  /* ===================================================================
   */
  /* 2. VALIDATE THE PAYLOAD against the schema */
  int result = validate_json_schema (schema, payload, why);


  json_decref (schema);
  return result;
}


/*
 * =============================================================================
 * --- PUBLIC API: S2S Manual Validation ---
 * =============================================================================
 */
int
s2s_validate_payload (const char *type, json_t *payload, char **why)
{
  if (why)
    {
      *why = NULL;
    }
  if (!type || !*type)
    {
      if (why)
	{
	  *why = why_dup ("type missing");
	}
      return -1;
    }
  if (!payload || !json_is_object (payload))
    {
      if (why)
	{
	  *why = why_dup ("payload not object");
	}
      return -1;
    }
  /* --- s2s.health.check --- */
  if (strcasecmp (type, "s2s.health.check") == 0)
    {
      /* empty or object is fine */
      return 0;
    }
  /* --- s2s.broadcast.sweep --- */
  if (strcasecmp (type, "s2s.broadcast.sweep") == 0)
    {
      json_t *since = json_object_get (payload, "since_ts");


      if (!since || !json_is_integer (since))
	{
	  if (why)
	    {
	      *why = why_dup ("since_ts");
	    }
	  return -1;
	}
      /* Optional: filters or page_size ints later */
      return 0;
    }
  /* --- s2s.health.ack --- */
  if (strcasecmp (type, "s2s.health.ack") == 0)
    {
      if (!json_is_string (json_object_get (payload, "role")))
	{
	  if (why)
	    {
	      *why = why_dup ("role");
	    }
	  return -1;
	}
      if (!json_is_string (json_object_get (payload, "version")))
	{
	  if (why)
	    {
	      *why = why_dup ("version");
	    }
	  return -1;
	}
      if (!json_is_integer (json_object_get (payload, "uptime_s")))
	{
	  if (why)
	    {
	      *why = why_dup ("uptime_s");
	    }
	  return -1;
	}
      return 0;
    }
  /* --- s2s.command.push --- */
  if (strcasecmp (type, "s2s.command.push") == 0)
    {
      if (!json_is_string (json_object_get (payload, "cmd_type")))
	{
	  if (why)
	    {
	      *why = why_dup ("cmd_type");
	    }
	  return -1;
	}
      if (!json_is_string (json_object_get (payload, "idem_key")))
	{
	  if (why)
	    {
	      *why = why_dup ("idem_key");
	    }
	  return -1;
	}
      json_t *pl = json_object_get (payload, "payload");


      if (!pl || !json_is_object (pl))
	{
	  if (why)
	    {
	      *why = why_dup ("payload");
	    }
	  return -1;
	}
      /* optional: correlation_id (string), priority (int), due_at (int) */
      json_t *cid = json_object_get (payload, "correlation_id");


      if (cid && !json_is_string (cid))
	{
	  if (why)
	    {
	      *why = why_dup ("correlation_id");
	    }
	  return -1;
	}
      json_t *prio = json_object_get (payload, "priority");


      if (prio && !json_is_integer (prio))
	{
	  if (why)
	    {
	      *why = why_dup ("priority");
	    }
	  return -1;
	}
      json_t *due = json_object_get (payload, "due_at");


      if (due && !json_is_integer (due))
	{
	  if (why)
	    {
	      *why = why_dup ("due_at");
	    }
	  return -1;
	}
      return 0;
    }
  /* Unknown types: let dispatcher decide; treat as OK here. */
  return 0;
}


/*
 * =============================================================================
 * --- STATIC SCHEMA IMPLEMENTATIONS (C2S) ---
 *
 * All the stub functions and real schema definitions go here.
 * =============================================================================
 */


/* ----- Implemented Schemas ----- */
json_t *
schema_envelope (void)
{
  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/envelope.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));


  json_t *props = json_object ();


  json_object_set_new (props, "ts", json_string ("string"));
  json_object_set_new (root, "properties", props);


  json_object_set_new (root, "oneOf", json_string ("[]"));


  /* keep super-minimal */
  json_t *required = json_array ();


  json_array_append_new (required, json_string ("ts"));
  json_object_set_new (root, "required", required);


  json_object_set_new (root, "additionalProperties", json_boolean (1));
  json_object_set_new (root, "description",
		       json_string
		       ("Minimal envelope (server validates more internally)"));
  return root;
}


json_t *
schema_auth_login (void)
{
  json_t *data_properties = json_object ();
  json_t *username_prop = json_object ();
  json_object_set_new (username_prop, "type", json_string ("string"));
  json_object_set_new (data_properties, "username", username_prop);


  json_t *passwd_prop = json_object ();


  json_object_set_new (passwd_prop, "type", json_string ("string"));
  json_object_set_new (data_properties, "passwd", passwd_prop);


  json_t *data_required = json_array ();


  json_array_append_new (data_required, json_string ("username"));
  json_array_append_new (data_required, json_string ("passwd"));


  json_t *data_schema = json_object ();


  json_object_set_new (data_schema, "$id",
		       json_string ("ge://schema/auth.login.json"));
  json_object_set_new (data_schema, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (data_schema, "type", json_string ("object"));
  json_object_set_new (data_schema, "properties", data_properties);
  json_object_set_new (data_schema, "required", data_required);
  json_object_set_new (data_schema, "additionalProperties", json_boolean (0));


  return data_schema;
}


json_t *
schema_trade_buy (void)
{
  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/trade.buy.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));


  json_t *required = json_array ();


  json_array_append_new (required, json_string ("port_id"));
  json_array_append_new (required, json_string ("items"));
  json_array_append_new (required, json_string ("idempotency_key"));
  json_array_append_new (required, json_string ("sector_id"));
  json_object_set_new (root, "required", required);


  json_object_set_new (root, "additionalProperties", json_boolean (0));


  json_t *props = json_object ();


  json_object_set_new (root, "properties", props);


  json_t *port_id_prop = json_object ();


  json_object_set_new (port_id_prop, "type", json_string ("integer"));
  json_object_set_new (props, "port_id", port_id_prop);


  json_t *idem_key_prop = json_object ();


  json_object_set_new (idem_key_prop, "type", json_string ("string"));
  json_object_set_new (props, "idempotency_key", idem_key_prop);


  json_t *account_prop = json_object ();


  json_object_set_new (account_prop, "type", json_string ("integer"));
  json_t *account_enum = json_array ();


  json_array_append_new (account_enum, json_integer (0));
  json_array_append_new (account_enum, json_integer (1));
  json_object_set_new (account_prop, "enum", account_enum);
  json_object_set_new (props, "account", account_prop);


  json_t *sector_id_prop = json_object ();


  json_object_set_new (sector_id_prop, "type", json_string ("integer"));
  json_object_set_new (props, "sector_id", sector_id_prop);


  json_t JSON_AUTO *item_schema = json_object ();


  json_object_set_new (item_schema, "type", json_string ("object"));
  json_t *item_required = json_array ();


  json_array_append_new (item_required, json_string ("commodity"));
  json_array_append_new (item_required, json_string ("quantity"));
  json_object_set_new (item_schema, "required", item_required);
  json_object_set_new (item_schema, "additionalProperties", json_boolean (0));


  json_t *item_props = json_object ();


  json_object_set_new (item_schema, "properties", item_props);


  json_t *comm_prop = json_object ();


  json_object_set_new (comm_prop, "type", json_string ("string"));
  json_object_set_new (item_props, "commodity", comm_prop);


  json_t *qty_prop = json_object ();


  json_object_set_new (qty_prop, "type", json_string ("integer"));
  json_object_set_new (item_props, "quantity", qty_prop);


  json_t *items_prop = json_object ();


  json_object_set_new (items_prop, "type", json_string ("array"));
  json_object_set (items_prop, "items", item_schema);
  json_object_set_new (props, "items", items_prop);


  return root;
}


json_t *
schema_sector_set_beacon (void)
{
  /*
   * This schema MUST describe the 'data' block itself.
   * The server validator is receiving: {"sector_id": 155, "text": "TESTING!"}
   * This schema validates exactly that.
   */
  // 1. Define properties of the 'data' block
  json_t *data_props = json_object ();
  json_t *sector_id_prop = json_object ();
  json_object_set_new (sector_id_prop, "type", json_string ("integer"));
  json_object_set_new (data_props, "sector_id", sector_id_prop);


  json_t *text_prop = json_object ();


  json_object_set_new (text_prop, "type", json_string ("string"));
  json_object_set_new (data_props, "text", text_prop);


  // 2. Define the schema *for the data block*
  json_t *data_schema = json_object ();


  json_object_set_new (data_schema, "$id",
		       json_string ("ge://schema/sector.set_beacon.json"));
  json_object_set_new (data_schema, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (data_schema, "type", json_string ("object"));
  json_object_set_new (data_schema, "properties", data_props);


  json_t *required = json_array ();


  json_array_append_new (required, json_string ("sector_id"));
  json_array_append_new (required, json_string ("text"));
  json_object_set_new (data_schema, "required", required);


  json_object_set_new (data_schema, "additionalProperties", json_boolean (0));


  // 3. Clean up and return the schema for the 'data' block
  return data_schema;
}


/* ----- Stub Schemas ----- */


/* --- Auth --- */
json_t *
schema_auth_register (void)
{
  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/auth.register.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));


  json_t *required = json_array ();


  json_array_append_new (required, json_string ("username"));
  json_array_append_new (required, json_string ("passwd"));
  json_object_set_new (root, "required", required);


  json_object_set_new (root, "additionalProperties", json_boolean (0));


  json_t *props = json_object ();


  json_object_set_new (root, "properties", props);


  json_t *user_prop = json_object ();


  json_object_set_new (user_prop, "type", json_string ("string"));
  json_object_set_new (props, "username", user_prop);


  json_t *pass_prop = json_object ();


  json_object_set_new (pass_prop, "type", json_string ("string"));
  json_object_set_new (props, "passwd", pass_prop);


  json_t *ship_prop = json_object ();


  json_object_set_new (ship_prop, "type", json_string ("string"));
  json_object_set_new (props, "ship_name", ship_prop);


  json_t *locale_prop = json_object ();


  json_object_set_new (locale_prop, "type", json_string ("string"));
  json_object_set_new (props, "ui_locale", locale_prop);


  json_t *tz_prop = json_object ();


  json_object_set_new (tz_prop, "type", json_string ("string"));
  json_object_set_new (props, "ui_timezone", tz_prop);


  return root;
}


json_t *
schema_auth_logout (void)
{
  json_t *data_schema = json_object ();
  json_object_set_new (data_schema, "$id",
		       json_string ("ge://schema/auth.logout.json"));
  json_object_set_new (data_schema, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (data_schema, "type", json_string ("object"));
  json_object_set_new (data_schema, "properties", json_object ());
  json_object_set_new (data_schema, "additionalProperties", json_boolean (0));
  return data_schema;
}


json_t *
schema_auth_refresh (void)
{
  json_t *properties = json_object ();
  json_t *session_token = json_object ();
  json_object_set_new (session_token, "type", json_string ("string"));
  json_object_set_new (properties, "session_token", session_token);

  json_t *data_schema = json_object ();
  json_object_set_new (data_schema, "$id",
		       json_string ("ge://schema/auth.refresh.json"));
  json_object_set_new (data_schema, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (data_schema, "type", json_string ("object"));
  json_object_set_new (data_schema, "properties", properties);
  json_object_set_new (data_schema, "additionalProperties", json_boolean (0));
  return data_schema;
}


json_t *
schema_auth_mfa_totp_verify (void)
{
  json_t *props = json_object ();
  json_t *code_prop = json_object ();
  json_object_set_new (code_prop, "type", json_string ("string"));
  json_object_set_new (code_prop, "pattern", json_string ("^[0-9]{6}$"));
  json_object_set_new (props, "code", code_prop);

  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/auth.mfa.totp.verify.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", props);

  json_t *required = json_array ();
  json_array_append_new (required, json_string ("code"));
  json_object_set_new (root, "required", required);
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


json_t *
schema_admin_notice (void)
{
  json_t *root = json_object ();
  json_object_set_new (root,
		       "$id", json_string ("ge://schema/admin.notice.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  return root;
}


json_t *
schema_admin_shutdown_warning (void)
{
  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string
		       ("ge://schema/admin.shutdown_warning.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  return root;
}


/* --- System --- */
json_t *
schema_system_capabilities (void)
{
  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/system.capabilities.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", json_object ());
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


json_t *
schema_move_warp (void)
{
  json_t *data_props = json_object ();
  json_t *to_sector_id_prop = json_object ();
  json_object_set_new (to_sector_id_prop, "type", json_string ("integer"));
  json_object_set_new (data_props, "to_sector_id", to_sector_id_prop);
  json_t *toll_offer_id_prop = json_object ();
  json_object_set_new (toll_offer_id_prop, "type", json_string ("string"));
  json_object_set_new (data_props, "toll_offer_id", toll_offer_id_prop);
  json_t *toll_accept_prop = json_object ();
  json_object_set_new (toll_accept_prop, "type", json_string ("boolean"));
  json_object_set_new (data_props, "toll_accept", toll_accept_prop);


  json_t *data_schema = json_object ();


  json_object_set_new (data_schema, "$id",
		       json_string ("ge://schema/move_warp.json"));
  json_object_set_new (data_schema, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (data_schema, "type", json_string ("object"));
  json_object_set_new (data_schema, "properties", data_props);


  json_t *required = json_array ();


  json_array_append_new (required, json_string ("to_sector_id"));
  json_object_set_new (data_schema, "required", required);


  json_object_set_new (data_schema, "additionalProperties", json_boolean (0));

  return data_schema;
}


json_t *
schema_system_describe_schema (void)
{
  json_t *name_prop = json_object ();
  json_object_set_new (name_prop, "type", json_string ("string"));


  json_t *type_prop = json_object ();


  json_object_set_new (type_prop, "type", json_string ("string"));
  json_t *type_enum = json_array ();


  json_array_append_new (type_enum, json_string ("command"));
  json_array_append_new (type_enum, json_string ("event"));
  json_object_set_new (type_prop, "enum", type_enum);


  json_t *data_properties = json_object ();


  json_object_set_new (data_properties, "name", name_prop);
  json_object_set_new (data_properties, "type", type_prop);


  json_t *data_schema = json_object ();


  json_object_set_new (data_schema, "$id",
		       json_string
		       ("ge://schema/system.describe_schema.json"));
  json_object_set_new (data_schema, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (data_schema, "type", json_string ("object"));
  json_object_set_new (data_schema, "properties", data_properties);


  json_t *required = json_array ();


  json_array_append_new (required, json_string ("name"));
  json_array_append_new (required, json_string ("type"));
  json_object_set_new (data_schema, "required", required);


  json_object_set_new (data_schema, "additionalProperties", json_boolean (0));


  return data_schema;
}


json_t *
schema_system_hello (void)
{
  json_t *root = json_object ();
  json_object_set_new (root,
		       "$id", json_string ("ge://schema/system.hello.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));


  json_t *required = json_array ();


  json_array_append_new (required, json_string ("client_version"));
  json_object_set_new (root, "required", required);


  json_object_set_new (root, "additionalProperties", json_boolean (0));


  json_t *props = json_object ();


  json_object_set_new (root, "properties", props);


  json_t *client_version_prop = json_object ();


  json_object_set_new (client_version_prop, "type", json_string ("string"));
  json_object_set_new (props, "client_version", client_version_prop);


  return root;
}


json_t *
schema_system_disconnect (void)
{
  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/system.disconnect.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", json_object ());
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


/* --- Session --- */
json_t *
schema_session_ping (void)
{
  json_t *root = json_object ();
  json_object_set_new (root,
		       "$id", json_string ("ge://schema/session.ping.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", json_object ());
  // Empty properties object
  json_object_set_new (root, "required", json_array ());
  // No required properties
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


json_t *
schema_session_hello (void)
{
  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/session.hello.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", json_object ());
  // Empty properties object
  json_object_set_new (root, "required", json_array ());
  // No required properties
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


json_t *
schema_session_disconnect (void)
{
  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/session.disconnect.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", json_object ());
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


/* --- Ship --- */
json_t *
schema_ship_inspect (void)
{
  json_t *props = json_object ();
  json_t *ship_id_prop = json_object ();
  json_object_set_new (ship_id_prop, "type", json_string ("integer"));
  json_object_set_new (ship_id_prop, "minimum", json_integer (1));
  json_object_set_new (props, "ship_id", ship_id_prop);

  json_t *root = json_object ();
  json_object_set_new (root,
		       "$id", json_string ("ge://schema/ship.inspect.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", props);

  json_t *required = json_array ();
  json_array_append_new (required, json_string ("ship_id"));
  json_object_set_new (root, "required", required);
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


json_t *
schema_ship_rename (void)
{
  json_t *props = json_object ();
  json_t *name_prop = json_object ();
  json_object_set_new (name_prop, "type", json_string ("string"));
  json_object_set_new (name_prop, "minLength", json_integer (1));
  json_object_set_new (name_prop, "maxLength", json_integer (100));
  json_object_set_new (props, "name", name_prop);

  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/ship.rename.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", props);

  json_t *required = json_array ();
  json_array_append_new (required, json_string ("name"));
  json_object_set_new (root, "required", required);
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


json_t *
schema_ship_reregister (void)
{
  json_t *props = json_object ();
  json_t *name_prop = json_object ();
  json_object_set_new (name_prop, "type", json_string ("string"));
  json_object_set_new (name_prop, "minLength", json_integer (1));
  json_object_set_new (name_prop, "maxLength", json_integer (100));
  json_object_set_new (props, "name", name_prop);

  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/ship.reregister.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", props);

  json_t *required = json_array ();
  json_array_append_new (required, json_string ("name"));
  json_object_set_new (root, "required", required);
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


json_t *
schema_ship_claim (void)
{
  json_t *props = json_object ();
  json_t *ship_id_prop = json_object ();
  json_object_set_new (ship_id_prop, "type", json_string ("integer"));
  json_object_set_new (ship_id_prop, "minimum", json_integer (1));
  json_object_set_new (props, "ship_id", ship_id_prop);

  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/ship.claim.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", props);

  json_t *required = json_array ();
  json_array_append_new (required, json_string ("ship_id"));
  json_object_set_new (root, "required", required);
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


////
json_t *
schema_ship_status (void)
{
  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/ship.status.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", json_object ());
  json_object_set_new (root, "required", json_array ());
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}

json_t *
schema_ship_tow_status (void)
{
  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/ship.tow.status.json"));
  json_object_set_new (root, "$schema",
		       json_string ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", json_object ());
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}

json_t *
schema_ship_tow_status_response (void)
{
  json_t *props = json_object ();
  const char *fields[] = {"ship_id", "towing_ship_id", "towed_by_ship_id"};
  for (size_t i = 0; i < sizeof fields / sizeof fields[0]; ++i)
    {
      json_t *prop = json_object ();
      if (i == 0)
	{
	  json_object_set_new (prop, "type", json_string ("integer"));
	  json_object_set_new (prop, "minimum", json_integer (1));
	}
      else
	{
	  json_t *types = json_array ();
	  json_array_append_new (types, json_string ("integer"));
	  json_array_append_new (types, json_string ("null"));
	  json_object_set_new (prop, "type", types);
	}
      json_object_set_new (props, fields[i], prop);
    }
  json_t *root = json_object ();
  json_object_set_new (root, "$id", json_string ("ge://schema/ship.tow.status.response.json"));
  json_object_set_new (root, "$schema", json_string ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", props);
  json_t *required = json_array ();
  for (size_t i = 0; i < sizeof fields / sizeof fields[0]; ++i)
    {
      json_array_append_new (required, json_string (fields[i]));
    }
  json_object_set_new (root, "required", required);
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}

json_t *
schema_ship_tow (void)
{
  json_t *target_ship_id = json_object ();
  json_object_set_new (target_ship_id, "type", json_string ("integer"));
  json_object_set_new (target_ship_id, "minimum", json_integer (1));
  json_t *properties = json_object ();
  json_object_set_new (properties, "target_ship_id", target_ship_id);
  json_t *root = json_object ();
  json_object_set_new (root, "$id", json_string ("ge://schema/ship.tow.json"));
  json_object_set_new (root, "$schema", json_string ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", properties);
  json_object_set_new (root, "required", json_array ());
  json_object_set_new (root, "additionalProperties", json_false ());
  return root;
}

static json_t *
schema_ship_tow_action_response (const char *id)
{
  json_t *properties = json_object ();
  json_t *status = json_object ();
  json_object_set_new (status, "type", json_string ("string"));
  json_object_set_new (properties, "status", status);
  json_t *towee_ship_id = json_object ();
  json_object_set_new (towee_ship_id, "type", json_string ("integer"));
  json_object_set_new (towee_ship_id, "minimum", json_integer (1));
  json_object_set_new (properties, "towee_ship_id", towee_ship_id);
  json_t *required = json_array ();
  json_array_append_new (required, json_string ("status"));
  json_array_append_new (required, json_string ("towee_ship_id"));
  json_t *root = json_object ();
  json_object_set_new (root, "$id", json_string (id));
  json_object_set_new (root, "$schema", json_string ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", properties);
  json_object_set_new (root, "required", required);
  json_object_set_new (root, "additionalProperties", json_false ());
  return root;
}

json_t *
schema_ship_tow_engaged (void)
{
  return schema_ship_tow_action_response ("ge://schema/ship.tow.engaged.json");
}

json_t *
schema_ship_tow_disengaged (void)
{
  return schema_ship_tow_action_response ("ge://schema/ship.tow.disengaged.json");
}


json_t *
schema_ship_info (void)
{
  json_t *s = schema_ship_status ();
  json_object_set_new (s, "$id", json_string ("ge://schema/ship.info.json"));
  return s;
}


json_t *
schema_ship_transfer_cargo (void)
{
  json_t *props = json_object ();

  json_t *commodity_id_prop = json_object ();
  json_object_set_new (commodity_id_prop, "type", json_string ("integer"));
  json_object_set_new (commodity_id_prop, "minimum", json_integer (1));
  json_object_set_new (props, "commodity_id", commodity_id_prop);

  json_t *quantity_prop = json_object ();
  json_object_set_new (quantity_prop, "type", json_string ("integer"));
  json_object_set_new (quantity_prop, "minimum", json_integer (1));
  json_object_set_new (props, "quantity", quantity_prop);

  json_t *target_ship_id_prop = json_object ();
  json_object_set_new (target_ship_id_prop, "type", json_string ("integer"));
  json_object_set_new (target_ship_id_prop, "minimum", json_integer (1));
  json_object_set_new (props, "target_ship_id", target_ship_id_prop);

  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/ship.transfer_cargo.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", props);

  json_t *required = json_array ();
  json_array_append_new (required, json_string ("commodity_id"));
  json_array_append_new (required, json_string ("quantity"));
  json_array_append_new (required, json_string ("target_ship_id"));
  json_object_set_new (root, "required", required);
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}

json_t *
schema_ship_jettison (void)
{
  json_t *props = json_object ();

  json_t *commodity_id_prop = json_object ();
  json_object_set_new (commodity_id_prop, "type", json_string ("integer"));
  json_object_set_new (commodity_id_prop, "minimum", json_integer (1));
  json_object_set_new (props, "commodity_id", commodity_id_prop);

  json_t *quantity_prop = json_object ();
  json_object_set_new (quantity_prop, "type", json_string ("integer"));
  json_object_set_new (quantity_prop, "minimum", json_integer (1));
  json_object_set_new (props, "quantity", quantity_prop);

  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/ship.jettison.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", props);

  json_t *required = json_array ();
  json_array_append_new (required, json_string ("commodity_id"));
  json_array_append_new (required, json_string ("quantity"));
  json_object_set_new (root, "required", required);
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


json_t *
schema_ship_upgrade (void)
{
  json_t *props = json_object ();

  json_t *upgrade_type_prop = json_object ();
  json_object_set_new (upgrade_type_prop, "type", json_string ("string"));
  json_object_set_new (props, "upgrade_type", upgrade_type_prop);

  json_t *root = json_object ();
  json_object_set_new (root,
		       "$id", json_string ("ge://schema/ship.upgrade.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", props);

  json_t *required = json_array ();
  json_array_append_new (required, json_string ("upgrade_type"));
  json_object_set_new (root, "required", required);
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


json_t *
schema_ship_repair (void)
{
  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/ship.repair.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", json_object ());
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


json_t *
schema_ship_self_destruct (void)
{
  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/ship.self_destruct.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", json_object ());
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


/* --- Port --- */
json_t *
schema_port_info (void)
{
  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/port.info.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_t *properties = json_object ();
  json_t *port_id = json_object ();
  json_t *sector_id = json_object ();
  json_object_set_new (port_id, "type", json_string ("integer"));
  json_object_set_new (sector_id, "type", json_string ("integer"));
  json_object_set_new (properties, "port_id", port_id);
  json_object_set_new (properties, "sector_id", sector_id);
  json_object_set_new (root, "properties", properties);
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


json_t *
schema_port_status (void)
{
  json_t *data_properties = json_object ();
  json_t *port_id_prop = json_object ();
  json_object_set_new (port_id_prop, "type", json_string ("integer"));
  json_object_set_new (data_properties, "port_id", port_id_prop);


  json_t *sector_id_prop = json_object ();


  json_object_set_new (sector_id_prop, "type", json_string ("integer"));
  json_object_set_new (data_properties, "sector_id", sector_id_prop);


  json_t *data_schema = json_object ();


  json_object_set_new (data_schema, "$id",
		       json_string ("ge://schema/port.status.json"));
  json_object_set_new (data_schema, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (data_schema, "type", json_string ("object"));
  json_object_set_new (data_schema, "properties", data_properties);


  json_t *anyOf = json_array ();


  json_t *opt1 = json_object ();
  json_t *req1 = json_array ();


  json_array_append_new (req1, json_string ("port_id"));
  json_object_set_new (opt1, "required", req1);
  json_array_append_new (anyOf, opt1);


  json_t *opt2 = json_object ();
  json_t *req2 = json_array ();


  json_array_append_new (req2, json_string ("sector_id"));
  json_object_set_new (opt2, "required", req2);
  json_array_append_new (anyOf, opt2);


  json_object_set_new (data_schema, "anyOf", anyOf);
  json_object_set_new (data_schema, "additionalProperties", json_boolean (0));


  return data_schema;
}


json_t *
schema_port_describe (void)
{
  json_t *data_properties = json_object ();
  json_t *port_id_prop = json_object ();
  json_object_set_new (port_id_prop, "type", json_string ("integer"));
  json_object_set_new (data_properties, "port_id", port_id_prop);


  json_t *sector_id_prop = json_object ();


  json_object_set_new (sector_id_prop, "type", json_string ("integer"));
  json_object_set_new (data_properties, "sector_id", sector_id_prop);


  json_t *data_schema = json_object ();


  json_object_set_new (data_schema, "$id",
		       json_string ("ge://schema/port.describe.json"));
  json_object_set_new (data_schema, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (data_schema, "type", json_string ("object"));
  json_object_set_new (data_schema, "properties", data_properties);


  json_t *anyOf = json_array ();


  json_t *opt1 = json_object ();
  json_t *req1 = json_array ();


  json_array_append_new (req1, json_string ("port_id"));
  json_object_set_new (opt1, "required", req1);
  json_array_append_new (anyOf, opt1);


  json_t *opt2 = json_object ();
  json_t *req2 = json_array ();


  json_array_append_new (req2, json_string ("sector_id"));
  json_object_set_new (opt2, "required", req2);
  json_array_append_new (anyOf, opt2);


  json_object_set_new (data_schema, "anyOf", anyOf);
  json_object_set_new (data_schema, "additionalProperties", json_boolean (0));


  return data_schema;
}


json_t *
schema_port_rob (void)
{
  json_t *data_properties = json_object ();


  json_t *sector_id_prop = json_object ();
  json_object_set_new (sector_id_prop, "type", json_string ("integer"));
  json_object_set_new (data_properties, "sector_id", sector_id_prop);


  json_t *port_id_prop = json_object ();


  json_object_set_new (port_id_prop, "type", json_string ("integer"));
  json_object_set_new (data_properties, "port_id", port_id_prop);


  json_t *mode_prop = json_object ();


  json_object_set_new (mode_prop, "type", json_string ("string"));
  json_t *mode_enum = json_array ();


  json_array_append_new (mode_enum, json_string ("credits"));
  json_array_append_new (mode_enum, json_string ("goods"));
  json_object_set_new (mode_prop, "enum", mode_enum);
  json_object_set_new (data_properties, "mode", mode_prop);


  json_t *comm_prop = json_object ();


  json_object_set_new (comm_prop, "type", json_string ("string"));
  json_object_set_new (data_properties, "commodity", comm_prop);


  json_t *amount_prop = json_object ();


  json_object_set_new (amount_prop, "type", json_string ("integer"));
  json_object_set_new (amount_prop, "minimum", json_integer (1));
  json_object_set_new (data_properties, "amount", amount_prop);


  json_t *idem_prop = json_object ();


  json_object_set_new (idem_prop, "type", json_string ("string"));
  json_object_set_new (data_properties, "idempotency_key", idem_prop);


  json_t *data_required = json_array ();


  json_array_append_new (data_required, json_string ("sector_id"));
  json_array_append_new (data_required, json_string ("port_id"));
  json_array_append_new (data_required, json_string ("mode"));
  json_array_append_new (data_required, json_string ("idempotency_key"));


  json_t *data_schema = json_object ();


  json_object_set_new (data_schema, "$id",
		       json_string ("ge://schema/port.rob.json"));
  json_object_set_new (data_schema, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (data_schema, "type", json_string ("object"));
  json_object_set_new (data_schema, "properties", data_properties);
  json_object_set_new (data_schema, "required", data_required);
  json_object_set_new (data_schema, "additionalProperties", json_boolean (0));


  return data_schema;
}


/* --- Trade --- */
json_t *
schema_trade_port_info (void)
{
  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/trade.port_info.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", json_object ());
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


json_t *
schema_trade_sell (void)
{
  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/trade.sell.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));


  json_t *required = json_array ();


  json_array_append_new (required, json_string ("sector_id"));
  json_array_append_new (required, json_string ("port_id"));
  json_array_append_new (required, json_string ("items"));
  json_array_append_new (required, json_string ("idempotency_key"));
  json_object_set_new (root, "required", required);


  json_object_set_new (root, "additionalProperties", json_boolean (0));


  json_t *props = json_object ();


  json_object_set_new (root, "properties", props);


  json_t *sector_id_prop = json_object ();


  json_object_set_new (sector_id_prop, "type", json_string ("integer"));
  json_object_set_new (props, "sector_id", sector_id_prop);


  json_t *port_id_prop = json_object ();


  json_object_set_new (port_id_prop, "type", json_string ("integer"));
  json_object_set_new (props, "port_id", port_id_prop);


  json_t *idem_prop = json_object ();


  json_object_set_new (idem_prop, "type", json_string ("string"));
  json_object_set_new (props, "idempotency_key", idem_prop);


  json_t *account_prop = json_object ();


  json_object_set_new (account_prop, "type", json_string ("integer"));
  json_t *account_enum = json_array ();


  json_array_append_new (account_enum, json_integer (0));
  json_array_append_new (account_enum, json_integer (1));
  json_object_set_new (account_prop, "enum", account_enum);
  json_object_set_new (props, "account", account_prop);


  json_t JSON_AUTO *item_schema = json_object ();


  json_object_set_new (item_schema, "type", json_string ("object"));
  json_t *item_required = json_array ();


  json_array_append_new (item_required, json_string ("commodity"));
  json_array_append_new (item_required, json_string ("quantity"));
  json_object_set_new (item_schema, "required", item_required);
  json_object_set_new (item_schema, "additionalProperties", json_boolean (0));


  json_t *item_props = json_object ();


  json_object_set_new (item_schema, "properties", item_props);


  json_t *item_comm_prop = json_object ();


  json_object_set_new (item_comm_prop, "type", json_string ("string"));
  json_object_set_new (item_props, "commodity", item_comm_prop);


  json_t *item_qty_prop = json_object ();


  json_object_set_new (item_qty_prop, "type", json_string ("integer"));
  json_object_set_new (item_props, "quantity", item_qty_prop);


  json_t *items_prop = json_object ();


  json_object_set_new (items_prop, "type", json_string ("array"));
  json_object_set (items_prop, "items", item_schema);
  json_object_set_new (props, "items", items_prop);


  return root;
}


json_t *
schema_trade_quote (void)
{
  json_t *data_props = json_object ();


  json_t *port_id_prop = json_object ();
  json_object_set_new (port_id_prop, "type", json_string ("integer"));
  json_object_set_new (data_props, "port_id", port_id_prop);


  json_t *comm_prop = json_object ();


  json_object_set_new (comm_prop, "type", json_string ("string"));
  json_object_set_new (data_props, "commodity", comm_prop);


  json_t *qty_prop = json_object ();


  json_object_set_new (qty_prop, "type", json_string ("integer"));
  json_object_set_new (data_props, "quantity", qty_prop);


  json_t *data_schema = json_object ();


  json_object_set_new (data_schema, "$id",
		       json_string ("ge://schema/trade.quote.json"));
  json_object_set_new (data_schema, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (data_schema, "type", json_string ("object"));
  json_object_set_new (data_schema, "properties", data_props);


  json_t *required = json_array ();


  json_array_append_new (required, json_string ("port_id"));
  json_array_append_new (required, json_string ("commodity"));
  json_array_append_new (required, json_string ("quantity"));
  json_object_set_new (data_schema, "required", required);


  json_object_set_new (data_schema, "additionalProperties", json_boolean (0));

  return data_schema;
}


json_t *
schema_trade_jettison (void)
{
  json_t *props = json_object ();

  json_t *commodity_prop = json_object ();
  json_object_set_new (commodity_prop, "type", json_string ("string"));
  json_object_set_new (props, "commodity", commodity_prop);

  json_t *quantity_prop = json_object ();
  json_object_set_new (quantity_prop, "type", json_string ("integer"));
  json_object_set_new (quantity_prop, "minimum", json_integer (1));
  json_object_set_new (props, "quantity", quantity_prop);

  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/trade.jettison.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", props);

  json_t *required = json_array ();
  json_array_append_new (required, json_string ("commodity"));
  json_array_append_new (required, json_string ("quantity"));
  json_object_set_new (root, "required", required);
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


static json_t *schema_trade_offer_action_request (const char *id,
                                                   json_t *properties,
                                                   json_t *any_required);

json_t *
schema_trade_offers (void)
{
  json_t *offer = json_object ();
  json_object_set_new (offer, "type", json_string ("object"));
  json_object_set_new (offer, "additionalProperties", json_boolean (1));
  json_t *offers = json_object ();
  json_object_set_new (offers, "type", json_string ("array"));
  json_object_set_new (offers, "items", offer);
  json_t *props = json_object ();
  json_object_set_new (props, "offers", offers);
  json_t *root = json_object ();
  json_object_set_new (root, "$id", json_string ("ge://schema/trade.offers.json"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", props);
  json_object_set_new (root, "required", json_pack ("[s]", "offers"));
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}

json_t *
schema_trade_offer (void)
{
  json_t *props = json_object ();
  json_t *recipient = json_object ();
  json_object_set_new (recipient, "type", json_string ("integer"));
  json_object_set_new (recipient, "minimum", json_integer (1));
  json_object_set_new (props, "to_player_id", recipient);
  json_t *commodity = json_object ();
  json_object_set_new (commodity, "type", json_string ("string"));
  json_object_set_new (commodity, "pattern", json_string ("^[A-Za-z0-9]{3}$"));
  json_object_set_new (props, "commodity", commodity);
  json_t *quantity = json_object ();
  json_object_set_new (quantity, "type", json_string ("integer"));
  json_object_set_new (quantity, "minimum", json_integer (1));
  json_object_set_new (props, "quantity", quantity);
  json_t *price = json_object ();
  json_object_set_new (price, "type", json_string ("integer"));
  json_object_set_new (price, "minimum", json_integer (0));
  json_object_set_new (props, "price", price);
  json_t *mode = json_object ();
  json_object_set_new (mode, "type", json_string ("string"));
  json_t *mode_values = json_array ();
  json_array_append_new (mode_values, json_string ("buy"));
  json_array_append_new (mode_values, json_string ("sell"));
  json_object_set_new (mode, "enum", mode_values);
  json_object_set_new (props, "mode", mode);
  json_t *expires_in = json_object ();
  json_object_set_new (expires_in, "type", json_string ("integer"));
  json_object_set_new (expires_in, "minimum", json_integer (60));
  json_object_set_new (expires_in, "maximum", json_integer (604800));
  json_object_set_new (props, "expires_in", expires_in);
  json_t *key = json_object ();
  json_object_set_new (key, "type", json_string ("string"));
  json_object_set_new (key, "minLength", json_integer (1));
  json_object_set_new (key, "maxLength", json_integer (128));
  json_object_set_new (props, "idempotency_key", key);

  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/trade.offer.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", props);

  json_t *required = json_array ();
  const char *fields[] = {"to_player_id", "commodity", "quantity", "price", "mode"};
  for (size_t i = 0; i < sizeof fields / sizeof fields[0]; ++i)
    json_array_append_new (required, json_string (fields[i]));
  json_object_set_new (root, "required", required);
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


json_t *
schema_trade_accept (void)
{
  json_t *properties = json_object ();
  json_t *id = json_object ();
  json_object_set_new (id, "type", json_string ("integer"));
  json_object_set_new (id, "minimum", json_integer (1));
  json_object_set (properties, "offer_id", id);
  json_object_set (properties, "trade_id", id);
  json_decref (id);
  json_t *required = json_array ();
  json_t *offer_id = json_object ();
  json_t *offer_required = json_array ();
  json_array_append_new (offer_required, json_string ("offer_id"));
  json_object_set_new (offer_id, "required", offer_required);
  json_t *legacy_id = json_object ();
  json_t *legacy_required = json_array ();
  json_array_append_new (legacy_required, json_string ("trade_id"));
  json_object_set_new (legacy_id, "required", legacy_required);
  json_array_append_new (required, offer_id);
  json_array_append_new (required, legacy_id);
  json_t *root = schema_trade_offer_action_request (
    "ge://schema/trade.accept.json", properties, required);
  return root;
}


json_t *
schema_trade_cancel (void)
{
  json_t *properties = json_object ();
  json_t *id = json_object ();
  json_object_set_new (id, "type", json_string ("integer"));
  json_object_set_new (id, "minimum", json_integer (1));
  json_object_set (properties, "offer_id", id);
  json_object_set (properties, "trade_id", id);
  json_decref (id);
  json_t *required = json_array ();
  json_t *offer_id = json_object ();
  json_t *offer_required = json_array ();
  json_array_append_new (offer_required, json_string ("offer_id"));
  json_object_set_new (offer_id, "required", offer_required);
  json_t *legacy_id = json_object ();
  json_t *legacy_required = json_array ();
  json_array_append_new (legacy_required, json_string ("trade_id"));
  json_object_set_new (legacy_id, "required", legacy_required);
  json_array_append_new (required, offer_id);
  json_array_append_new (required, legacy_id);
  return schema_trade_offer_action_request (
    "ge://schema/trade.cancel.json", properties, required);
}

static json_t *
schema_trade_offer_action_request (const char *id, json_t *properties,
                                   json_t *any_required)
{
  json_t *root = json_object ();
  json_object_set_new (root, "$id", json_string (id));
  json_object_set_new (root, "$schema",
                       json_string ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", properties);
  json_object_set_new (root, "anyOf", any_required);
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}

static json_t *
schema_trade_offer_lifecycle_response (const char *id)
{
  json_t *properties = json_object ();
  json_t *offer_id = json_object ();
  json_object_set_new (offer_id, "type", json_string ("integer"));
  json_object_set_new (offer_id, "minimum", json_integer (1));
  json_object_set_new (properties, "offer_id", offer_id);
  const char *integer_fields[] = {"sender_player_id", "recipient_player_id",
                                  "quantity", "unit_price"};
  for (size_t i = 0; i < sizeof integer_fields / sizeof integer_fields[0]; ++i)
    {
      json_t *field = json_object ();
      json_object_set_new (field, "type", json_string ("integer"));
      json_object_set_new (properties, integer_fields[i], field);
    }
  const char *string_fields[] = {"commodity", "mode", "status", "created_at",
                                 "expires_at"};
  for (size_t i = 0; i < sizeof string_fields / sizeof string_fields[0]; ++i)
    {
      json_t *field = json_object ();
      json_object_set_new (field, "type", json_string ("string"));
      json_object_set_new (properties, string_fields[i], field);
    }
  json_t *required = json_array ();
  const char *all_fields[] = {"offer_id", "sender_player_id", "recipient_player_id",
                              "commodity", "mode", "quantity", "unit_price",
                              "status", "created_at", "expires_at"};
  for (size_t i = 0; i < sizeof all_fields / sizeof all_fields[0]; ++i)
    json_array_append_new (required, json_string (all_fields[i]));
  json_t *root = json_object ();
  json_object_set_new (root, "$id", json_string (id));
  json_object_set_new (root, "$schema",
                       json_string ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", properties);
  json_object_set_new (root, "required", required);
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}

json_t *
schema_trade_offer_created_response (void)
{
  return schema_trade_offer_lifecycle_response (
    "ge://schema/trade.offer.created_v1.json");
}

json_t *
schema_trade_offer_accepted_response (void)
{
  return schema_trade_offer_lifecycle_response (
    "ge://schema/trade.offer.accepted_v1.json");
}

json_t *
schema_trade_offer_cancelled_response (void)
{
  return schema_trade_offer_lifecycle_response (
    "ge://schema/trade.offer.cancelled_v1.json");
}

json_t *
schema_trade_offer_expired_response (void)
{
  return schema_trade_offer_lifecycle_response (
    "ge://schema/trade.offer.expired_v1.json");
}


json_t *
schema_trade_history (void)
{
  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/trade.history.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "required", json_array ());
  json_object_set_new (root, "additionalProperties", json_boolean (0));


  json_t *props = json_object ();


  json_object_set_new (root, "properties", props);


  json_t *limit_prop = json_object ();


  json_object_set_new (limit_prop, "type", json_string ("integer"));
  json_object_set_new (limit_prop, "minimum", json_integer (1));
  json_object_set_new (limit_prop, "maximum", json_integer (50));
  json_object_set_new (props, "limit", limit_prop);


  json_t *cursor_prop = json_object ();


  json_object_set_new (cursor_prop, "type", json_string ("string"));
  json_object_set_new (props, "cursor", cursor_prop);


  return root;
}


json_t *
schema_port_update (void)
{
  // Reusing the structure of trade.port_info response for the event payload
  json_t *commodity_item_schema = json_object ();
  json_object_set_new (commodity_item_schema, "type", json_string ("object"));


  json_t *commodity_item_props = json_object ();


  json_t *code_prop = json_object ();


  json_object_set_new (code_prop, "type", json_string ("string"));
  json_object_set_new (commodity_item_props, "code", code_prop);


  json_t *qty_prop = json_object ();


  json_object_set_new (qty_prop, "type", json_string ("integer"));
  json_object_set_new (commodity_item_props, "quantity", qty_prop);


  json_t *buy_price_prop = json_object ();


  json_object_set_new (buy_price_prop, "type", json_string ("integer"));
  json_object_set_new (commodity_item_props, "buy_price", buy_price_prop);


  json_t *sell_price_prop = json_object ();


  json_object_set_new (sell_price_prop, "type", json_string ("integer"));
  json_object_set_new (commodity_item_props, "sell_price", sell_price_prop);


  json_t *capacity_prop = json_object ();


  json_object_set_new (capacity_prop, "type", json_string ("integer"));
  json_object_set_new (commodity_item_props, "capacity", capacity_prop);


  json_t *illegal_prop = json_object ();


  json_object_set_new (illegal_prop, "type", json_string ("boolean"));
  json_object_set_new (commodity_item_props, "illegal", illegal_prop);


  json_object_set_new (commodity_item_schema, "properties",
		       commodity_item_props);


  json_t *commodity_item_required = json_array ();


  json_array_append_new (commodity_item_required, json_string ("code"));
  json_array_append_new (commodity_item_required, json_string ("quantity"));
  json_array_append_new (commodity_item_required, json_string ("buy_price"));
  json_array_append_new (commodity_item_required, json_string ("sell_price"));
  json_array_append_new (commodity_item_required, json_string ("capacity"));
  json_array_append_new (commodity_item_required, json_string ("illegal"));
  json_object_set_new (commodity_item_schema,
		       "required", commodity_item_required);


  json_object_set_new (commodity_item_schema,
		       "additionalProperties", json_boolean (0));


  json_t *port_properties = json_object ();


  json_t *id_prop = json_object ();


  json_object_set_new (id_prop, "type", json_string ("integer"));
  json_object_set_new (port_properties, "id", id_prop);


  json_t *number_prop = json_object ();


  json_object_set_new (number_prop, "type", json_string ("integer"));
  json_object_set_new (port_properties, "number", number_prop);


  json_t *name_prop = json_object ();


  json_object_set_new (name_prop, "type", json_string ("string"));
  json_object_set_new (port_properties, "name", name_prop);


  json_t *sector_prop = json_object ();


  json_object_set_new (sector_prop, "type", json_string ("integer"));
  json_object_set_new (port_properties, "sector", sector_prop);


  json_t *size_prop = json_object ();


  json_object_set_new (size_prop, "type", json_string ("integer"));
  json_object_set_new (port_properties, "size", size_prop);


  json_t *techlevel_prop = json_object ();


  json_object_set_new (techlevel_prop, "type", json_string ("integer"));
  json_object_set_new (port_properties, "techlevel", techlevel_prop);


  json_t *petty_cash_prop = json_object ();


  json_object_set_new (petty_cash_prop, "type", json_string ("integer"));
  json_object_set_new (port_properties, "petty_cash", petty_cash_prop);


  json_t *type_prop = json_object ();


  json_object_set_new (type_prop, "type", json_string ("integer"));
  json_object_set_new (port_properties, "type", type_prop);


  json_t *commodities_prop = json_object ();


  json_object_set_new (commodities_prop, "type", json_string ("array"));
  json_object_set (commodities_prop, "items", commodity_item_schema);
  json_object_set_new (port_properties, "commodities", commodities_prop);


  json_t *port_required = json_array ();


  json_array_append_new (port_required, json_string ("id"));
  json_array_append_new (port_required, json_string ("number"));
  json_array_append_new (port_required, json_string ("name"));
  json_array_append_new (port_required, json_string ("sector"));
  json_array_append_new (port_required, json_string ("size"));
  json_array_append_new (port_required, json_string ("techlevel"));
  json_array_append_new (port_required, json_string ("petty_cash"));
  json_array_append_new (port_required, json_string ("type"));
  json_array_append_new (port_required, json_string ("commodities"));


  json_t *data_properties = json_object ();
  json_t *port_obj = json_object ();


  json_object_set_new (port_obj, "type", json_string ("object"));
  json_object_set_new (port_obj, "properties", port_properties);
  json_object_set_new (port_obj, "required", port_required);
  json_object_set_new (data_properties, "port", port_obj);


  json_t *data_schema = json_object ();


  json_object_set_new (data_schema, "$id",
		       json_string ("ge://schema/port.update.json"));
  json_object_set_new (data_schema, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (data_schema, "type", json_string ("object"));
  json_object_set_new (data_schema, "properties", data_properties);


  json_t *root_required = json_array ();


  json_array_append_new (root_required, json_string ("port"));
  json_object_set_new (data_schema, "required", root_required);


  json_object_set_new (data_schema, "additionalProperties", json_boolean (0));


  json_decref (commodity_item_schema);
  return data_schema;
}


/* --- Move --- */
json_t *
schema_move_describe_sector (void)
{
  json_t *props = json_object ();

  json_t *sector_id_prop = json_object ();
  json_object_set_new (sector_id_prop, "type", json_string ("integer"));
  json_object_set_new (sector_id_prop, "minimum", json_integer (1));
  json_object_set_new (props, "sector_id", sector_id_prop);

  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/move.describe_sector.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", props);

  /* The command targets the authenticated caller's current sector when this
   * optional field is omitted. This matches the handler and protocol 21. */
  json_object_set_new (root, "required", json_array ());
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


json_t *
schema_move_scan (void)
{
  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/move.scan.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", json_object ());
  return root;
}


json_t *
schema_move_pathfind (void)
{
  json_t *props = json_object ();

  json_t *from_prop = json_object ();
  json_object_set_new (from_prop, "type", json_string ("integer"));
  json_object_set_new (from_prop, "minimum", json_integer (1));
  json_object_set_new (props, "from_sector_id", from_prop);

  json_t *to_prop = json_object ();
  json_object_set_new (to_prop, "type", json_string ("integer"));
  json_object_set_new (to_prop, "minimum", json_integer (1));
  json_object_set_new (props, "to_sector_id", to_prop);

  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/move.pathfind.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", props);

  json_t *required = json_array ();
  json_array_append_new (required, json_string ("from_sector_id"));
  json_array_append_new (required, json_string ("to_sector_id"));
  json_object_set_new (root, "required", required);
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


json_t *
schema_move_autopilot_start (void)
{
  json_t *props = json_object ();

  json_t *to_prop = json_object ();
  json_object_set_new (to_prop, "type", json_string ("integer"));
  json_object_set_new (to_prop, "minimum", json_integer (1));
  json_object_set_new (props, "to_sector_id", to_prop);

  json_t *from_prop = json_object ();
  json_object_set_new (from_prop, "type", json_string ("integer"));
  json_object_set_new (from_prop, "minimum", json_integer (1));
  json_object_set_new (props, "from_sector_id", from_prop);

  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/move.autopilot.start.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", props);

  json_t *required = json_array ();
  json_array_append_new (required, json_string ("to_sector_id"));
  json_object_set_new (root, "required", required);
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


json_t *
schema_move_autopilot_stop (void)
{
  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/move.autopilot.stop.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", json_object ());
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


json_t *
schema_move_autopilot_status (void)
{
  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string
		       ("ge://schema/move.autopilot.status.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", json_object ());
  // Empty properties object
  json_object_set_new (root, "required", json_array ());
  // No required properties
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}

json_t *
schema_move_autopilot_control (void)
{
  json_t *action = json_object ();
  json_object_set_new (action, "type", json_string ("string"));
  json_t *values = json_array ();
  json_array_append_new (values, json_string ("stop_at_next"));
  json_array_append_new (values, json_string ("continue"));
  json_array_append_new (values, json_string ("express"));
  json_object_set_new (action, "enum", values);
  json_t *props = json_object ();
  json_object_set_new (props, "action", action);
  json_t *root = json_object ();
  json_object_set_new (root, "$id", json_string ("ge://schema/move.autopilot.control.json"));
  json_object_set_new (root, "$schema", json_string ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", props);
  json_t *required = json_array ();
  json_array_append_new (required, json_string ("action"));
  json_object_set_new (root, "required", required);
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}

static json_t *
schema_autopilot_type (const char *type)
{
  json_t *prop = json_object ();
  json_object_set_new (prop, "type", json_string (type));
  return prop;
}

static json_t *
schema_autopilot_nullable_integer (void)
{
  json_t *prop = json_object ();
  json_t *types = json_array ();
  json_array_append_new (types, json_string ("integer"));
  json_array_append_new (types, json_string ("null"));
  json_object_set_new (prop, "type", types);
  return prop;
}

static json_t *
schema_autopilot_integer_array (void)
{
  json_t *items = schema_autopilot_type ("integer");
  json_t *prop = json_object ();
  json_object_set_new (prop, "type", json_string ("array"));
  json_object_set_new (prop, "items", items);
  return prop;
}

static json_t *
schema_autopilot_response (const char *id, json_t *props)
{
  json_t *root = json_object ();
  json_object_set_new (root, "$id", json_string (id));
  json_object_set_new (root, "$schema", json_string ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", props);
  return root;
}

json_t *
schema_move_autopilot_route_response (void)
{
  json_t *props = json_object ();
  json_object_set_new (props, "from_sector_id", schema_autopilot_type ("integer"));
  json_object_set_new (props, "to_sector_id", schema_autopilot_type ("integer"));
  json_object_set_new (props, "path", schema_autopilot_integer_array ());
  json_object_set_new (props, "hops", schema_autopilot_type ("integer"));
  return schema_autopilot_response ("ge://schema/move.autopilot.route_v1.json", props);
}

json_t *
schema_move_autopilot_status_response (void)
{
  json_t *props = json_object ();
  json_object_set_new (props, "current_sector_id", schema_autopilot_type ("integer"));
  json_object_set_new (props, "last_error", schema_autopilot_type ("string"));
  json_object_set_new (props, "state", schema_autopilot_type ("string"));
  json_object_set_new (props, "mode", schema_autopilot_type ("string"));
  json_object_set_new (props, "path", schema_autopilot_integer_array ());
  json_object_set_new (props, "target_sector_id", schema_autopilot_nullable_integer ());
  json_object_set_new (props, "next_sector_id", schema_autopilot_nullable_integer ());
  json_object_set_new (props, "next", schema_autopilot_nullable_integer ());
  return schema_autopilot_response ("ge://schema/move.autopilot.status_v1.json", props);
}

json_t *
schema_move_autopilot_stop_response (void)
{
  json_t *props = json_object ();
  json_object_set_new (props, "current_sector_id", schema_autopilot_type ("integer"));
  json_object_set_new (props, "stopped_at", schema_autopilot_type ("integer"));
  json_object_set_new (props, "state", schema_autopilot_type ("string"));
  return schema_autopilot_response ("ge://schema/move.autopilot.stopped_v1.json", props);
}

json_t *
schema_move_autopilot_control_response (void)
{
  json_t *props = json_object ();
  json_object_set_new (props, "action", schema_autopilot_type ("string"));
  json_object_set_new (props, "state", schema_autopilot_type ("string"));
  json_object_set_new (props, "current_sector_id", schema_autopilot_type ("integer"));
  json_object_set_new (props, "next_sector_id", schema_autopilot_type ("integer"));
  return schema_autopilot_response ("ge://schema/move.autopilot.controlled_v1.json", props);
}


/* --- Sector --- */
json_t *
schema_sector_info (void)
{
  json_t *data_properties = json_object ();
  json_t *sector_id_prop = json_object ();
  json_object_set_new (sector_id_prop, "type", json_string ("integer"));
  json_object_set_new (data_properties, "sector_id", sector_id_prop);


  json_t *data_schema = json_object ();


  json_object_set_new (data_schema, "$id",
		       json_string ("ge://schema/sector.info.json"));
  json_object_set_new (data_schema, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (data_schema, "type", json_string ("object"));
  json_object_set_new (data_schema, "properties", data_properties);
  json_object_set_new (data_schema, "required", json_array ());
  // No required properties
  json_object_set_new (data_schema, "additionalProperties", json_boolean (0));
  return data_schema;
}


json_t *
schema_sector_search (void)
{
  json_t *props = json_object ();

  json_t *query_prop = json_object ();
  json_object_set_new (query_prop, "type", json_string ("string"));
  json_object_set_new (props, "q", query_prop);

  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/sector.search.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", props);

  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


json_t *
schema_sector_scan_density (void)
{
  json_t *props = json_object ();
  json_t *sector_id = json_object ();

  json_object_set_new (sector_id, "type", json_string ("integer"));
  json_object_set_new (sector_id, "minimum", json_integer (1));
  json_object_set_new (props, "sector_id", sector_id);

  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/sector.scan.density.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", props);
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


json_t *
schema_sector_scan (void)
{
  json_t *props = json_object ();
  json_t *mode = json_object ();
  json_object_set_new (mode, "type", json_string ("string"));
  json_object_set_new (props, "mode", mode);
  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/sector.scan.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", props);
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


/* --- Planet --- */
json_t *
schema_planet_genesis (void)
{
  json_t *props = json_object ();

  json_t *new_name_prop = json_object ();
  json_object_set_new (new_name_prop, "type", json_string ("string"));
  json_object_set_new (new_name_prop, "minLength", json_integer (3));
  json_object_set_new (new_name_prop, "maxLength", json_integer (32));
  json_object_set_new (props, "new_name", new_name_prop);

  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/planet.genesis.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", props);

  json_t *required = json_array ();
  json_array_append_new (required, json_string ("new_name"));
  json_object_set_new (root, "required", required);
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


json_t *
schema_planet_info (void)
{
  json_t *props = json_object ();

  json_t *planet_id_prop = json_object ();
  json_object_set_new (planet_id_prop, "type", json_string ("integer"));
  json_object_set_new (planet_id_prop, "minimum", json_integer (1));
  json_object_set_new (props, "planet_id", planet_id_prop);

  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/planet.info.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", props);

  json_t *required = json_array ();
  json_array_append_new (required, json_string ("planet_id"));
  json_object_set_new (root, "required", required);
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}

json_t *
schema_planet_emancipate (void)
{
  json_t *schema = schema_planet_info ();
  if (schema)
    json_object_set_new (schema, "$id",
                         json_string ("ge://schema/planet.emancipate.json"));
  return schema;
}

json_t *
schema_planet_view_response (void)
{
  json_t *properties = json_object ();
  json_t *required = json_array ();
  json_t *root = json_object ();
  if (!properties || !required || !root)
    {
      json_decref (properties);
      json_decref (required);
      json_decref (root);
      return NULL;
    }
  schema_nav_add_field (properties, "planet_id", "integer", 1);
  schema_nav_add_field (properties, "name", "string", 0);
  schema_nav_add_field (properties, "class", "string", 0);
  schema_nav_add_field (properties, "population", "integer", 0);
  schema_nav_add_field (properties, "population_type", "string", 0);
  schema_nav_add_field (properties, "morale_status", "string", 0);
  schema_nav_add_field (properties, "goods", "array", 0);
  json_t *production = json_object ();
  json_t *production_item = json_object ();
  json_t *production_item_props = json_object ();
  json_t *production_item_required = json_array ();
  if (!production || !production_item || !production_item_props
      || !production_item_required)
    {
      json_decref (production);
      json_decref (production_item);
      json_decref (production_item_props);
      json_decref (production_item_required);
      json_decref (properties);
      json_decref (required);
      json_decref (root);
      return NULL;
    }
  schema_nav_add_field (production_item_props, "commodity", "string", 0);
  schema_nav_add_field (production_item_props, "gross_per_cycle", "integer", 0);
  schema_nav_add_field (production_item_props, "consumption_per_cycle", "integer", 0);
  schema_nav_add_field (production_item_props, "net_per_cycle", "integer", 0);
  const char *production_fields[] = {"commodity", "gross_per_cycle",
                                     "consumption_per_cycle", "net_per_cycle"};
  for (size_t i = 0; i < sizeof production_fields / sizeof production_fields[0]; ++i)
    schema_nav_require (production_item_required, production_fields[i]);
  json_object_set_new (production_item, "type", json_string ("object"));
  json_object_set_new (production_item, "properties", production_item_props);
  json_object_set_new (production_item, "required", production_item_required);
  json_object_set_new (production_item, "additionalProperties", json_boolean (0));
  json_object_set_new (production, "type", json_string ("array"));
  json_object_set_new (production, "items", production_item);
  json_object_set_new (properties, "production", production);
  schema_nav_add_field (properties, "citadel", "object", 0);
  schema_nav_add_field (properties, "treasury", "integer", 0);
  schema_nav_require (required, "planet_id");
  json_object_set_new (root, "$id",
                       json_string ("ge://schema/planet.view_v1.json"));
  json_object_set_new (root, "$schema",
                       json_string ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", properties);
  json_object_set_new (root, "required", required);
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}

json_t *
schema_planet_emancipated_response (void)
{
  json_t *properties = json_object ();
  json_t *required = json_array ();
  if (!properties || !required)
    {
      json_decref (properties);
      json_decref (required);
      return NULL;
    }
  schema_nav_add_field (properties, "planet_id", "integer", 1);
  schema_nav_add_field (properties, "population_type", "string", 0);
  schema_nav_add_field (properties, "population", "integer", 0);
  schema_nav_add_field (properties, "turns_charged", "integer", 0);
  schema_nav_add_field (properties, "credits_charged", "integer", 0);
  const char *fields[] = {"planet_id", "population_type", "population",
                          "turns_charged", "credits_charged"};
  for (size_t i = 0; i < sizeof fields / sizeof fields[0]; ++i)
    schema_nav_require (required, fields[i]);
  return schema_nav_request ("ge://schema/planet.emancipated_v1.json",
                             properties, required);
}

json_t *
schema_planet_fighters_transfer (void)
{
  json_t *properties = json_object ();
  json_t *planet_id = json_object ();
  json_t *direction = json_object ();
  json_t *quantity = json_object ();
  json_t *directions = json_array ();
  json_t *required = json_array ();
  json_t *root = json_object ();
  if (!properties || !planet_id || !direction || !quantity || !directions
      || !required || !root)
    {
      json_decref (properties);
      json_decref (planet_id);
      json_decref (direction);
      json_decref (quantity);
      json_decref (directions);
      json_decref (required);
      json_decref (root);
      return NULL;
    }
  json_object_set_new (planet_id, "type", json_string ("integer"));
  json_object_set_new (planet_id, "minimum", json_integer (1));
  json_array_append_new (directions, json_string ("ship_to_planet"));
  json_array_append_new (directions, json_string ("planet_to_ship"));
  json_object_set_new (direction, "type", json_string ("string"));
  json_object_set_new (direction, "enum", directions);
  json_object_set_new (quantity, "type", json_string ("integer"));
  json_object_set_new (quantity, "minimum", json_integer (1));
  json_object_set_new (properties, "planet_id", planet_id);
  json_object_set_new (properties, "direction", direction);
  json_object_set_new (properties, "quantity", quantity);
  json_object_set_new (root, "$id",
                       json_string ("ge://schema/planet.fighters.transfer.json"));
  json_object_set_new (root, "$schema",
                       json_string ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", properties);
  json_array_append_new (required, json_string ("planet_id"));
  json_array_append_new (required, json_string ("direction"));
  json_array_append_new (required, json_string ("quantity"));
  json_object_set_new (root, "required", required);
  json_object_set_new (root, "additionalProperties", json_false ());
  return root;
}


json_t *
schema_planet_rename (void)
{
  json_t *props = json_object ();

  json_t *planet_id_prop = json_object ();
  json_object_set_new (planet_id_prop, "type", json_string ("integer"));
  json_object_set_new (planet_id_prop, "minimum", json_integer (1));
  json_object_set_new (props, "planet_id", planet_id_prop);

  json_t *name_prop = json_object ();
  json_object_set_new (name_prop, "type", json_string ("string"));
  json_object_set_new (name_prop, "minLength", json_integer (1));
  json_object_set_new (props, "name", name_prop);

  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/planet.rename.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", props);

  json_t *required = json_array ();
  json_array_append_new (required, json_string ("planet_id"));
  json_array_append_new (required, json_string ("name"));
  json_object_set_new (root, "required", required);
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


json_t *
schema_planet_land (void)
{
  json_t *props = json_object ();

  json_t *planet_id_prop = json_object ();
  json_object_set_new (planet_id_prop, "type", json_string ("integer"));
  json_object_set_new (planet_id_prop, "minimum", json_integer (1));
  json_object_set_new (props, "planet_id", planet_id_prop);

  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/planet.land.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", props);

  json_t *required = json_array ();
  json_array_append_new (required, json_string ("planet_id"));
  json_object_set_new (root, "required", required);
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


json_t *
schema_planet_launch (void)
{
  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/planet.launch.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", json_object ());
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


json_t *
schema_planet_transfer_ownership (void)
{
  json_t *props = json_object ();

  json_t *planet_id_prop = json_object ();
  json_object_set_new (planet_id_prop, "type", json_string ("integer"));
  json_object_set_new (planet_id_prop, "minimum", json_integer (1));
  json_object_set_new (props, "planet_id", planet_id_prop);

  json_t *target_id_prop = json_object ();
  json_object_set_new (target_id_prop, "type", json_string ("integer"));
  json_object_set_new (target_id_prop, "minimum", json_integer (1));
  json_object_set_new (props, "target_id", target_id_prop);

  json_t *target_type_prop = json_object ();
  json_object_set_new (target_type_prop, "type", json_string ("string"));
  json_t *target_type_enum = json_array ();
  json_array_append_new (target_type_enum, json_string ("player"));
  json_array_append_new (target_type_enum, json_string ("corp"));
  json_array_append_new (target_type_enum, json_string ("corporation"));
  json_object_set_new (target_type_prop, "enum", target_type_enum);
  json_object_set_new (props, "target_type", target_type_prop);

  json_t *root = json_object ();
  json_object_set_new (root,
		       "$id",
		       json_string
		       ("ge://schema/planet.transfer_ownership.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", props);

  json_t *required = json_array ();
  json_array_append_new (required, json_string ("planet_id"));
  json_array_append_new (required, json_string ("target_id"));
  json_array_append_new (required, json_string ("target_type"));
  json_object_set_new (root, "required", required);
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}

json_t *
schema_planet_claim (void)
{
  json_t *props = json_object ();
  json_t *planet_id = json_object ();
  json_object_set_new (planet_id, "type", json_string ("integer"));
  json_object_set_new (planet_id, "minimum", json_integer (1));
  json_object_set_new (props, "planet_id", planet_id);
  json_t *owner_type = json_object ();
  json_object_set_new (owner_type, "type", json_string ("string"));
  json_t *owner_types = json_array ();
  json_array_append_new (owner_types, json_string ("player"));
  json_array_append_new (owner_types, json_string ("corporation"));
  json_object_set_new (owner_type, "enum", owner_types);
  json_object_set_new (props, "owner_type", owner_type);
  json_t *required = json_array ();
  json_array_append_new (required, json_string ("planet_id"));
  json_array_append_new (required, json_string ("owner_type"));
  json_t *root = json_object ();
  json_object_set_new (root, "$id", json_string ("ge://schema/planet.claim.json"));
  json_object_set_new (root, "$schema", json_string ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", props);
  json_object_set_new (root, "required", required);
  json_object_set_new (root, "additionalProperties", json_false ());
  return root;
}

json_t *
schema_planet_detonate (void)
{
  json_t *properties = json_object ();
  json_t *planet_id = json_object ();
  json_t *confirm = json_object ();
  json_t *required = json_array ();
  json_t *root = json_object ();
  if (!properties || !planet_id || !confirm || !required || !root) {
    json_decref (properties); json_decref (planet_id);
    json_decref (confirm); json_decref (required); json_decref (root);
    return NULL;
  }
  json_object_set_new (planet_id, "type", json_string ("integer"));
  json_object_set_new (planet_id, "minimum", json_integer (1));
  json_object_set_new (confirm, "type", json_string ("boolean"));
  json_object_set_new (properties, "planet_id", planet_id);
  json_object_set_new (properties, "confirm", confirm);
  json_array_append_new (required, json_string ("planet_id"));
  json_array_append_new (required, json_string ("confirm"));
  json_object_set_new (root, "$id", json_string ("ge://schema/planet.detonate.json"));
  json_object_set_new (root, "$schema", json_string ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", properties);
  json_object_set_new (root, "required", required);
  json_object_set_new (root, "additionalProperties", json_false ());
  return root;
}

json_t *
schema_planet_detonation_placed_response (void)
{
  json_t *properties = json_object ();
  json_t *required = json_array ();
  json_t *root = json_object ();
  if (!properties || !required || !root) {
    json_decref (properties); json_decref (required); json_decref (root);
    return NULL;
  }
  const char *integer_fields[] = {"detonation_id", "planet_id", "detonates_at"};
  for (size_t i=0;i<sizeof integer_fields/sizeof integer_fields[0];++i) {
    json_t *field=json_object ();
    json_object_set_new (field, "type", json_string ("integer"));
    json_object_set_new (field, "minimum", json_integer (1));
    json_object_set_new (properties, integer_fields[i], field);
    json_array_append_new (required, json_string (integer_fields[i]));
  }
  json_t *status=json_object ();
  json_object_set_new (status, "type", json_string ("string"));
  json_t *statuses=json_array (); json_array_append_new (statuses, json_string ("pending"));
  json_object_set_new (status, "enum", statuses);
  json_object_set_new (properties, "status", status);
  json_array_append_new (required, json_string ("status"));
  json_t *fuse=json_object ();
  json_object_set_new (fuse, "type", json_string ("integer"));
  json_object_set_new (fuse, "minimum", json_integer (1));
  json_object_set_new (properties, "fuse_seconds", fuse);
  json_array_append_new (required, json_string ("fuse_seconds"));
  json_t *remaining=json_object ();
  json_object_set_new (remaining, "type", json_string ("integer"));
  json_object_set_new (remaining, "minimum", json_integer (0));
  json_object_set_new (properties, "detonators_remaining", remaining);
  json_array_append_new (required, json_string ("detonators_remaining"));
  json_t *retry=json_object ();
  json_object_set_new (retry, "type", json_string ("boolean"));
  json_object_set_new (properties, "idempotent_retry", retry);
  json_array_append_new (required, json_string ("idempotent_retry"));
  json_object_set_new (root, "$id", json_string ("ge://schema/planet.detonation.placed_v1.json"));
  json_object_set_new (root, "$schema", json_string ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", properties);
  json_object_set_new (root, "required", required);
  json_object_set_new (root, "additionalProperties", json_false ());
  return root;
}


json_t *
schema_planet_harvest (void)
{
  json_t *props = json_object ();

  json_t *planet_id_prop = json_object ();
  json_object_set_new (planet_id_prop, "type", json_string ("integer"));
  json_object_set_new (planet_id_prop, "minimum", json_integer (1));
  json_object_set_new (props, "planet_id", planet_id_prop);

  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/planet.harvest.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", props);

  json_t *required = json_array ();
  json_array_append_new (required, json_string ("planet_id"));
  json_object_set_new (root, "required", required);
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}

json_t *
schema_planet_trade_port (void)
{
  json_t *properties = json_object ();
  json_t *planet_id = json_object ();
  json_object_set_new (planet_id, "type", json_string ("integer"));
  json_object_set_new (planet_id, "minimum", json_integer (1));
  json_object_set_new (properties, "planet_id", planet_id);
  json_t *port_id = json_object ();
  json_object_set_new (port_id, "type", json_string ("integer"));
  json_object_set_new (port_id, "minimum", json_integer (1));
  json_object_set_new (properties, "port_id", port_id);
  json_t *item_properties = json_object ();
  json_t *commodity = json_object ();
  json_object_set_new (commodity, "type", json_string ("string"));
  json_object_set_new (commodity, "minLength", json_integer (3));
  json_object_set_new (commodity, "maxLength", json_integer (3));
  json_object_set_new (item_properties, "commodity", commodity);
  json_t *quantity = json_object ();
  json_object_set_new (quantity, "type", json_string ("integer"));
  json_object_set_new (quantity, "minimum", json_integer (1));
  json_object_set_new (item_properties, "quantity", quantity);
  json_t *item_required = json_array ();
  json_array_append_new (item_required, json_string ("commodity"));
  json_array_append_new (item_required, json_string ("quantity"));
  json_t *item_schema = json_object ();
  json_object_set_new (item_schema, "type", json_string ("object"));
  json_object_set_new (item_schema, "properties", item_properties);
  json_object_set_new (item_schema, "required", item_required);
  json_object_set_new (item_schema, "additionalProperties", json_false ());
  json_t *items = json_object ();
  json_object_set_new (items, "type", json_string ("array"));
  json_object_set_new (items, "minItems", json_integer (1));
  json_object_set_new (items, "maxItems", json_integer (3));
  json_object_set_new (items, "items", item_schema);
  json_object_set_new (properties, "items", items);
  json_t *idem = json_object ();
  json_object_set_new (idem, "type", json_string ("string"));
  json_object_set_new (idem, "minLength", json_integer (1));
  json_object_set_new (idem, "maxLength", json_integer (128));
  json_object_set_new (properties, "idempotency_key", idem);
  json_t *required = json_array ();
  json_array_append_new (required, json_string ("planet_id"));
  json_array_append_new (required, json_string ("port_id"));
  json_array_append_new (required, json_string ("items"));
  json_array_append_new (required, json_string ("idempotency_key"));
  json_t *schema = json_object ();
  json_object_set_new (schema, "$id",
                       json_string ("ge://schema/planet.trade.port.json"));
  json_object_set_new (schema, "$schema", json_string
                       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (schema, "type", json_string ("object"));
  json_object_set_new (schema, "properties", properties);
  json_object_set_new (schema, "required", required);
  json_object_set_new (schema, "additionalProperties", json_false ());
  return schema;
}

json_t *
schema_planet_port_construct (void)
{
  json_t *schema = json_object ();
  json_t *properties = json_object ();
  json_t *planet_id = json_object ();
  json_t *port_class = json_object ();
  json_object_set_new (planet_id, "type", json_string ("integer"));
  json_object_set_new (planet_id, "minimum", json_integer (1));
  json_object_set_new (port_class, "type", json_string ("integer"));
  json_object_set_new (port_class, "minimum", json_integer (1));
  json_object_set_new (port_class, "maximum", json_integer (8));
  json_object_set_new (properties, "planet_id", planet_id);
  json_object_set_new (properties, "port_class", port_class);
  json_t *idempotency_key=json_object();
  json_object_set_new(idempotency_key,"type",json_string("string"));
  json_object_set_new(idempotency_key,"minLength",json_integer(1));
  json_object_set_new(idempotency_key,"maxLength",json_integer(128));
  json_object_set_new(properties,"idempotency_key",idempotency_key);
  json_object_set_new (schema, "$id", json_string ("ge://schema/planet.port.construct.json"));
  json_object_set_new (schema, "$schema", json_string ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (schema, "type", json_string ("object"));
  json_object_set_new (schema, "properties", properties);
  json_t *required = json_array ();
  json_array_append_new (required, json_string ("planet_id"));
  json_array_append_new (required, json_string ("port_class"));
  json_object_set_new (schema, "required", required);
  json_object_set_new (schema, "additionalProperties", json_false ());
  return schema;
}

json_t *
schema_planet_harvest_response (void)
{
  json_t *properties = json_object ();
  json_t *required = json_array ();
  if (!properties || !required)
    {
      json_decref (properties);
      json_decref (required);
      return NULL;
    }
  schema_nav_add_field (properties, "planet_id", "integer", 1);
  schema_nav_add_field (properties, "ship_id", "integer", 1);
  schema_nav_add_field (properties, "ore_harvested", "integer", 0);
  schema_nav_add_field (properties, "organics_harvested", "integer", 0);
  schema_nav_add_field (properties, "equipment_harvested", "integer", 0);
  schema_nav_add_field (properties, "holds_remaining", "integer", 0);
  schema_nav_add_field (properties, "turns_charged", "integer", 0);
  const char *fields[] = {"planet_id", "ship_id", "ore_harvested",
                          "organics_harvested", "equipment_harvested",
                          "holds_remaining", "turns_charged"};
  for (size_t i = 0; i < sizeof fields / sizeof fields[0]; ++i)
    schema_nav_require (required, fields[i]);
  return schema_nav_request ("ge://schema/planet.harvest_v1.json",
                             properties, required);
}


json_t *
schema_planet_colonists_get (void)
{
  json_t *properties = json_object ();
  json_t *required = json_array ();
  schema_nav_add_field (properties, "planet_id", "integer", 1);
  schema_nav_require (required, "planet_id");
  return schema_nav_request ("ge://schema/planet.colonists.get.json",
                             properties, required);
}

json_t *
schema_planet_colonists_set (void)
{
  json_t *properties = json_object ();
  json_t *required = json_array ();
  schema_nav_add_field (properties, "planet_id", "integer", 1);
  json_t *action = json_object ();
  json_object_set_new (action, "type", json_string ("string"));
  json_object_set_new (action, "enum", json_pack ("[s,s]", "pickup", "dropoff"));
  json_object_set_new (properties, "action", action);
  schema_nav_add_field (properties, "quantity", "integer", 1);
  schema_nav_require (required, "planet_id");
  schema_nav_require (required, "action");
  schema_nav_require (required, "quantity");
  return schema_nav_request ("ge://schema/planet.colonists.set.json",
                             properties, required);
}

json_t *
schema_planet_colonists_allocate (void)
{
  json_t *props = json_object ();
  const char *fields[] = {"planet_id", "ore", "organics", "equipment", "weapons"};
  for (size_t i = 0; i < sizeof fields / sizeof fields[0]; i++)
    {
      json_t *prop = json_object ();
      json_object_set_new (prop, "type", json_string ("integer"));
      json_object_set_new (prop, "minimum", json_integer (i == 0 ? 1 : 0));
      json_object_set_new (props, fields[i], prop);
    }
  json_t *root = json_object ();
  json_object_set_new (root, "$id", json_string ("ge://schema/planet.colonists.allocate.json"));
  json_object_set_new (root, "$schema", json_string ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", props);
  json_t *required = json_array ();
  for (size_t i = 0; i < sizeof fields / sizeof fields[0] - 1; i++)
    json_array_append_new (required, json_string (fields[i]));
  json_object_set_new (root, "required", required);
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}

static json_t *
schema_port_action (const char *id, bool upgrade)
{
  json_t *props=json_object(), *port=json_object(), *key=json_object();
  json_object_set_new(port,"type",json_string("integer"));
  json_object_set_new(port,"minimum",json_integer(1));
  json_object_set_new(key,"type",json_string("string"));
  json_object_set_new(key,"minLength",json_integer(1));
  json_object_set_new(key,"maxLength",json_integer(128));
  json_object_set_new(props,"port_id",port);
  json_object_set_new(props,"idempotency_key",key);
  if(upgrade){json_t *commodity=json_object();json_object_set_new(commodity,"type",json_string("string"));json_object_set_new(commodity,"enum",json_pack("[s,s,s]","ORE","ORG","EQU"));json_object_set_new(props,"commodity",commodity);}
  json_t *root=json_object(), *required=json_array();
  json_object_set_new(root,"$id",json_string(id));
  json_object_set_new(root,"$schema",json_string("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new(root,"type",json_string("object"));
  json_object_set_new(root,"properties",props);
  json_array_append_new(required,json_string("port_id"));
  json_array_append_new(required,json_string("idempotency_key"));
  if(upgrade)json_array_append_new(required,json_string("commodity"));
  json_object_set_new(root,"required",required);
  json_object_set_new(root,"additionalProperties",json_false());
  return root;
}

json_t *schema_port_upgrade(void){return schema_port_action("ge://schema/port.upgrade.json",true);}
json_t *schema_combat_attack_port(void){return schema_port_action("ge://schema/combat.attack.port.json",false);}


json_t *
schema_planet_deposit (void)
{
  json_t *props = json_object ();

  json_t *planet_id_prop = json_object ();
  json_object_set_new (planet_id_prop, "type", json_string ("integer"));
  json_object_set_new (planet_id_prop, "minimum", json_integer (1));
  json_object_set_new (props, "planet_id", planet_id_prop);

  json_t *commodity_prop = json_object ();
  json_object_set_new (commodity_prop, "type", json_string ("string"));
  json_object_set_new (props, "commodity", commodity_prop);

  json_t *quantity_prop = json_object ();
  json_object_set_new (quantity_prop, "type", json_string ("integer"));
  json_object_set_new (quantity_prop, "minimum", json_integer (1));
  json_object_set_new (props, "quantity", quantity_prop);

  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/planet.deposit.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", props);

  json_t *required = json_array ();
  json_array_append_new (required, json_string ("planet_id"));
  json_array_append_new (required, json_string ("commodity"));
  json_array_append_new (required, json_string ("quantity"));
  json_object_set_new (root, "required", required);
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


json_t *
schema_planet_withdraw (void)
{
  json_t *props = json_object ();

  json_t *planet_id_prop = json_object ();
  json_object_set_new (planet_id_prop, "type", json_string ("integer"));
  json_object_set_new (planet_id_prop, "minimum", json_integer (1));
  json_object_set_new (props, "planet_id", planet_id_prop);

  json_t *commodity_prop = json_object ();
  json_object_set_new (commodity_prop, "type", json_string ("string"));
  json_object_set_new (props, "commodity", commodity_prop);

  json_t *quantity_prop = json_object ();
  json_object_set_new (quantity_prop, "type", json_string ("integer"));
  json_object_set_new (quantity_prop, "minimum", json_integer (1));
  json_object_set_new (props, "quantity", quantity_prop);

  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/planet.withdraw.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", props);

  json_t *required = json_array ();
  json_array_append_new (required, json_string ("planet_id"));
  json_array_append_new (required, json_string ("commodity"));
  json_array_append_new (required, json_string ("quantity"));
  json_object_set_new (root, "required", required);
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


json_t *
schema_planet_genesis_create (void)
{
  json_t *data_properties = json_object ();


  json_t *sector_id_prop = json_object ();
  json_object_set_new (sector_id_prop, "type", json_string ("integer"));
  json_object_set_new (data_properties, "sector_id", sector_id_prop);


  json_t *name_prop = json_object ();


  json_object_set_new (name_prop, "type", json_string ("string"));
  json_object_set_new (data_properties, "name", name_prop);


  json_t *owner_prop = json_object ();


  json_object_set_new (owner_prop, "type", json_string ("string"));
  json_t *owner_enum = json_array ();


  json_array_append_new (owner_enum, json_string ("player"));
  json_array_append_new (owner_enum, json_string ("corporation"));
  json_object_set_new (owner_prop, "enum", owner_enum);
  json_object_set_new (data_properties, "owner_entity_type", owner_prop);


  json_t *idem_prop = json_object ();


  json_object_set_new (idem_prop, "type", json_string ("string"));
  json_object_set_new (data_properties, "idempotency_key", idem_prop);


  json_t *data_required = json_array ();


  json_array_append_new (data_required, json_string ("sector_id"));
  json_array_append_new (data_required, json_string ("name"));
  json_array_append_new (data_required, json_string ("owner_entity_type"));


  json_t *data_schema = json_object ();


  json_object_set_new (data_schema, "$id",
		       json_string
		       ("ge://schema/planet.genesis_create.json"));
  json_object_set_new (data_schema, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (data_schema, "type", json_string ("object"));
  json_object_set_new (data_schema, "properties", data_properties);
  json_object_set_new (data_schema, "required", data_required);
  json_object_set_new (data_schema, "additionalProperties", json_boolean (0));
  return data_schema;
}


/* --- Citadel --- */
json_t *
schema_citadel_build (void)
{
  json_t *props = json_object ();

  json_t *planet_id_prop = json_object ();
  json_object_set_new (planet_id_prop, "type", json_string ("integer"));
  json_object_set_new (planet_id_prop, "minimum", json_integer (1));
  json_object_set_new (props, "planet_id", planet_id_prop);

  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/citadel.build.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", props);

  json_t *required = json_array ();
  json_array_append_new (required, json_string ("planet_id"));
  json_object_set_new (root, "required", required);
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


json_t *
schema_citadel_upgrade (void)
{
  json_t *props = json_object ();

  json_t *planet_id_prop = json_object ();
  json_object_set_new (planet_id_prop, "type", json_string ("integer"));
  json_object_set_new (planet_id_prop, "minimum", json_integer (1));
  json_object_set_new (props, "planet_id", planet_id_prop);

  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/citadel.upgrade.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", props);

  json_t *required = json_array ();
  json_array_append_new (required, json_string ("planet_id"));
  json_object_set_new (root, "required", required);
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


/* --- Combat --- */
json_t *
schema_combat_attack (void)
{
  json_t *props = json_object ();

  json_t *target_id_prop = json_object ();
  json_object_set_new (target_id_prop, "type", json_string ("integer"));
  json_object_set_new (target_id_prop, "minimum", json_integer (1));
  json_object_set_new (props, "target_ship_id", target_id_prop);

  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/combat.attack.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", props);

  json_t *required = json_array ();
  json_array_append_new (required, json_string ("target_ship_id"));
  json_object_set_new (root, "required", required);
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


json_t *
schema_combat_deploy_fighters (void)
{
  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string
		       ("ge://schema/combat.deploy_fighters.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));


  json_t *required = json_array ();


  json_array_append_new (required, json_string ("amount"));
  json_array_append_new (required, json_string ("offense"));
  json_object_set_new (root, "required", required);


  json_object_set_new (root, "additionalProperties", json_boolean (0));


  json_t *props = json_object ();


  json_object_set_new (root, "properties", props);


  json_t *amount_prop = json_object ();


  json_object_set_new (amount_prop, "type", json_string ("integer"));
  json_object_set_new (props, "amount", amount_prop);


  json_t *offense_prop = json_object ();


  json_object_set_new (offense_prop, "type", json_string ("integer"));
  json_object_set_new (props, "offense", offense_prop);


  json_t *corp_id_prop = json_object ();


  json_object_set_new (corp_id_prop, "type", json_string ("integer"));
  json_object_set_new (props, "corporation_id", corp_id_prop);


  return root;
}


json_t *
schema_combat_lay_mines (void)
{
  json_t *props = json_object ();

  json_t *quantity_prop = json_object ();
  json_object_set_new (quantity_prop, "type", json_string ("integer"));
  json_object_set_new (quantity_prop, "minimum", json_integer (1));
  json_object_set_new (props, "quantity", quantity_prop);

  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/combat.lay_mines.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", props);

  json_t *required = json_array ();
  json_array_append_new (required, json_string ("quantity"));
  json_object_set_new (root, "required", required);
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


json_t *
schema_combat_sweep_mines (void)
{
  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/combat.sweep_mines.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_t *properties = json_object ();
  json_t *target_sector_id = json_object ();
  json_object_set_new (target_sector_id, "type", json_string ("integer"));
  json_object_set_new (target_sector_id, "minimum", json_integer (1));
  json_object_set_new (properties, "target_sector_id", target_sector_id);
  json_object_set_new (root, "properties", properties);
  json_t *required = json_array ();
  json_array_append_new (required, json_string ("target_sector_id"));
  json_object_set_new (root, "required", required);
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


json_t *
schema_combat_status (void)
{
  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/combat.status.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", json_object ());
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}

json_t *
schema_combat_fire_photon (void)
{
  json_t *props = json_object ();
  json_t *sector_id = json_object ();
  json_object_set_new (sector_id, "type", json_string ("integer"));
  json_object_set_new (sector_id, "minimum", json_integer (1));
  json_object_set_new (props, "sector_id", sector_id);

  json_t *target_ship_id = json_object ();
  json_object_set_new (target_ship_id, "type", json_string ("integer"));
  json_object_set_new (target_ship_id, "minimum", json_integer (1));
  json_object_set_new (props, "target_ship_id", target_ship_id);

  json_t *root = json_object ();
  json_object_set_new (root, "$id",
                       json_string ("ge://schema/combat.fire_photon.json"));
  json_object_set_new (root, "$schema",
                       json_string ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", props);
  json_t *required = json_array ();
  json_array_append_new (required, json_string ("sector_id"));
  json_array_append_new (required, json_string ("target_ship_id"));
  json_object_set_new (root, "required", required);
  json_object_set_new (root, "additionalProperties", json_false ());
  return root;
}


json_t *
schema_fighters_recall (void)
{
  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/fighters.recall.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));


  json_t *required = json_array ();


  json_array_append_new (required, json_string ("sector_id"));
  json_array_append_new (required, json_string ("asset_id"));
  json_object_set_new (root, "required", required);


  json_object_set_new (root, "additionalProperties", json_boolean (0));


  json_t *props = json_object ();


  json_object_set_new (root, "properties", props);


  json_t *sector_id_prop = json_object ();


  json_object_set_new (sector_id_prop, "type", json_string ("integer"));
  json_object_set_new (props, "sector_id", sector_id_prop);


  json_t *asset_id_prop = json_object ();


  json_object_set_new (asset_id_prop, "type", json_string ("integer"));
  json_object_set_new (props, "asset_id", asset_id_prop);


  return root;
}


json_t *
schema_combat_deploy_mines (void)
{
  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/combat.deploy_mines.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));


  json_t *required = json_array ();


  json_array_append_new (required, json_string ("amount"));
  json_object_set_new (root, "required", required);


  json_object_set_new (root, "additionalProperties", json_boolean (0));


  json_t *props = json_object ();


  json_object_set_new (root, "properties", props);


  json_t *amount_prop = json_object ();


  json_object_set_new (amount_prop, "type", json_string ("integer"));
  json_object_set_new (props, "amount", amount_prop);


  json_t *offense_prop = json_object ();


  json_object_set_new (offense_prop, "type", json_string ("integer"));
  json_object_set_new (props, "offense", offense_prop);


  json_t *corp_prop = json_object ();


  json_object_set_new (corp_prop, "type", json_string ("integer"));
  json_object_set_new (props, "corporation_id", corp_prop);


  json_t *mine_type_prop = json_object ();


  json_t *mine_type_type = json_array ();
  json_array_append_new (mine_type_type, json_string ("string"));
  json_array_append_new (mine_type_type, json_string ("integer"));
  json_object_set_new (mine_type_prop, "type", mine_type_type);
  json_t *mine_type_values = json_array ();
  json_array_append_new (mine_type_values, json_string ("armid"));
  json_array_append_new (mine_type_values, json_string ("limpet"));
  json_array_append_new (mine_type_values, json_integer (1));
  json_array_append_new (mine_type_values, json_integer (4));
  json_object_set_new (mine_type_prop, "enum", mine_type_values);
  json_object_set_new (props, "mine_type", mine_type_prop);

  json_t *type_prop = json_object ();
  json_object_set_new (type_prop, "type", json_string ("string"));
  json_t *type_values = json_array ();
  json_array_append_new (type_values, json_string ("armid"));
  json_array_append_new (type_values, json_string ("limpet"));
  json_object_set_new (type_prop, "enum", type_values);
  json_object_set_new (props, "type", type_prop);


  return root;
}


json_t *
schema_mines_recall (void)
{
  json_t *root = json_object ();
  json_object_set_new (root,
		       "$id", json_string ("ge://schema/mines.recall.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));


  json_t *required = json_array ();


  json_array_append_new (required, json_string ("sector_id"));
  json_array_append_new (required, json_string ("asset_id"));
  json_object_set_new (root, "required", required);


  json_object_set_new (root, "additionalProperties", json_boolean (0));


  json_t *props = json_object ();


  json_object_set_new (root, "properties", props);


  json_t *sector_id_prop = json_object ();


  json_object_set_new (sector_id_prop, "type", json_string ("integer"));
  json_object_set_new (props, "sector_id", sector_id_prop);


  json_t *asset_id_prop = json_object ();


  json_object_set_new (asset_id_prop, "type", json_string ("integer"));
  json_object_set_new (props, "asset_id", asset_id_prop);


  return root;
}


/* --- Deploy --- */
json_t *
schema_deploy_fighters_list (void)
{
  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/deploy.fighters.list.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", json_object ());
  // Empty properties object
  json_object_set_new (root, "required", json_array ());
  // No required properties
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


json_t *
schema_deploy_mines_list (void)
{
  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/deploy.mines.list.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", json_object ());
  // Empty properties object
  json_object_set_new (root, "required", json_array ());
  // No required properties
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


/* --- Chat --- */
json_t *
schema_chat_send (void)
{
  json_t *props = json_object ();

  json_t *to_player_prop = json_object ();
  json_object_set_new (to_player_prop, "type", json_string ("string"));
  json_object_set_new (to_player_prop, "minLength", json_integer (1));
  json_object_set_new (props, "to_player", to_player_prop);

  json_t *to_id_prop = json_object ();
  json_object_set_new (to_id_prop, "type", json_string ("integer"));
  json_object_set_new (to_id_prop, "minimum", json_integer (1));
  json_object_set_new (props, "to_id", to_id_prop);

  json_t *message_prop = json_object ();
  json_object_set_new (message_prop, "type", json_string ("string"));
  json_object_set_new (message_prop, "minLength", json_integer (1));
  json_object_set_new (props, "message", message_prop);

  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/chat.send.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", props);

  json_t *required = json_array ();
  json_array_append_new (required, json_string ("message"));
  json_object_set_new (root, "required", required);
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


json_t *
schema_chat_broadcast (void)
{
  json_t *props = json_object ();

  json_t *message_prop = json_object ();
  json_object_set_new (message_prop, "type", json_string ("string"));
  json_object_set_new (message_prop, "minLength", json_integer (1));
  json_object_set_new (props, "message", message_prop);

  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/chat.broadcast.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", props);

  json_t *required = json_array ();
  json_array_append_new (required, json_string ("message"));
  json_object_set_new (root, "required", required);
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


json_t *
schema_chat_history (void)
{
  json_t *props = json_object ();

  json_t *channel_prop = json_object ();
  json_object_set_new (channel_prop, "type", json_string ("string"));
  json_object_set_new (props, "channel", channel_prop);

  json_t *limit_prop = json_object ();
  json_object_set_new (limit_prop, "type", json_string ("integer"));
  json_object_set_new (limit_prop, "minimum", json_integer (1));
  json_object_set_new (limit_prop, "maximum", json_integer (100));
  json_object_set_new (props, "limit", limit_prop);

  json_t *root = json_object ();
  json_object_set_new (root,
		       "$id", json_string ("ge://schema/chat.history.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", props);
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


/* --- Mail --- */
json_t *
schema_mail_send (void)
{
  json_t *data_properties = json_object ();

  json_t *recipient_id = json_object ();
  json_object_set_new (recipient_id, "type", json_string ("integer"));
  json_object_set_new (data_properties, "recipient_id", recipient_id);
  json_t *to_id = json_object ();
  json_object_set_new (to_id, "type", json_string ("integer"));
  json_object_set_new (data_properties, "to_id", to_id);

  json_t *to = json_object ();
  json_object_set_new (to, "type", json_string ("string"));
  json_object_set_new (data_properties, "to", to);
  json_t *to_player_name = json_object ();
  json_object_set_new (to_player_name, "type", json_string ("string"));
  json_object_set_new (data_properties, "to_player_name", to_player_name);

  json_t *subject = json_object ();
  json_object_set_new (subject, "type", json_string ("string"));
  json_object_set_new (data_properties, "subject", subject);
  json_t *body = json_object ();
  json_object_set_new (body, "type", json_string ("string"));
  json_object_set_new (data_properties, "body", body);
  json_t *idempotency_key = json_object ();
  json_object_set_new (idempotency_key, "type", json_string ("string"));
  json_object_set_new (data_properties, "idempotency_key", idempotency_key);


  json_t *data_schema = json_object ();


  json_object_set_new (data_schema, "$id",
		       json_string ("ge://schema/mail.send.json"));
  json_object_set_new (data_schema, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (data_schema, "type", json_string ("object"));
  json_object_set_new (data_schema, "properties", data_properties);


  json_t *required = json_array ();


  json_array_append_new (required, json_string ("body"));
  json_object_set_new (data_schema, "required", required);


  json_object_set_new (data_schema, "additionalProperties", json_boolean (0));


  return data_schema;
}


json_t *
schema_mail_inbox (void)
{
  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/mail.inbox.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", json_object ());
  // Empty properties object
  json_object_set_new (root, "required", json_array ());
  // No required properties
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


json_t *
schema_mail_read (void)
{
  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/mail.read.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));


  json_t *props = json_object ();
  json_object_set_new (root, "properties", props);
  json_t *mail_id_prop = json_object ();
  json_object_set_new (mail_id_prop, "type", json_string ("integer"));
  json_object_set_new (props, "mail_id", mail_id_prop);
  json_t *id_prop = json_object ();
  json_object_set_new (id_prop, "type", json_string ("integer"));
  json_object_set_new (props, "id", id_prop);
  json_object_set_new (root, "required", json_array ());
  json_object_set_new (root, "additionalProperties", json_boolean (0));


  return root;
}


json_t *
schema_mail_delete (void)
{
  json_t *props = json_object ();

  json_t *mail_id_prop = json_object ();
  json_object_set_new (mail_id_prop, "type", json_string ("integer"));
  json_object_set_new (mail_id_prop, "minimum", json_integer (1));
  json_object_set_new (props, "mail_id", mail_id_prop);

  json_t *ids_prop = json_object ();
  json_object_set_new (ids_prop, "type", json_string ("array"));
  json_t *id_item = json_object ();
  json_object_set_new (id_item, "type", json_string ("integer"));
  json_object_set_new (ids_prop, "items", id_item);
  json_object_set_new (props, "ids", ids_prop);

  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/mail.delete.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", props);

  json_object_set_new (root, "required", json_array ());
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


/* --- Notice --- */
json_t *
schema_sys_notice_create (void)
{
  json_t *data_properties = json_object ();


  json_t *title_prop = json_object ();
  json_object_set_new (title_prop, "type", json_string ("string"));
  json_object_set_new (data_properties, "title", title_prop);


  json_t *body_prop = json_object ();


  json_object_set_new (body_prop, "type", json_string ("string"));
  json_object_set_new (data_properties, "body", body_prop);


  json_t *severity_prop = json_object ();


  json_object_set_new (severity_prop, "type", json_string ("string"));
  json_object_set_new (data_properties, "severity", severity_prop);


  json_t *expires_at_prop = json_object ();


  json_object_set_new (expires_at_prop, "type", json_string ("integer"));
  json_object_set_new (data_properties, "expires_at", expires_at_prop);


  json_t *data_schema = json_object ();


  json_object_set_new (data_schema, "$id",
		       json_string ("ge://schema/sys.notice.create.json"));
  json_object_set_new (data_schema, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (data_schema, "type", json_string ("object"));
  json_object_set_new (data_schema, "properties", data_properties);


  json_t *required = json_array ();


  json_array_append_new (required, json_string ("title"));
  json_array_append_new (required, json_string ("body"));
  json_object_set_new (data_schema, "required", required);


  json_object_set_new (data_schema, "additionalProperties", json_boolean (0));


  return data_schema;
}


json_t *
schema_sector_notice_event (void)
{
  json_t *root = json_object ();
  json_t *properties = json_object ();
  const char *integer_fields[] = {"notice_id", "sector_id", "player_id",
                                  "created_at", "expires_at"};
  const char *string_fields[] = {"subtype"};
  for (size_t i = 0; i < sizeof integer_fields / sizeof integer_fields[0]; ++i)
    {
      json_t *field = json_object ();
      json_object_set_new (field, "type", json_string ("integer"));
      json_object_set_new (properties, integer_fields[i], field);
    }
  for (size_t i = 0; i < sizeof string_fields / sizeof string_fields[0]; ++i)
    {
      json_t *field = json_object ();
      json_object_set_new (field, "type", json_string ("string"));
      json_object_set_new (properties, string_fields[i], field);
    }
  json_t *details = json_object ();
  json_object_set_new (details, "type", json_string ("object"));
  json_object_set_new (properties, "details", details);

  json_t *required = json_array ();
  const char *fields[] = {"notice_id", "sector_id", "subtype", "player_id",
                          "created_at", "expires_at", "details"};
  for (size_t i = 0; i < sizeof fields / sizeof fields[0]; ++i)
    json_array_append_new (required, json_string (fields[i]));
  json_object_set_new (root, "$id",
                       json_string ("ge://schema/sector.notice.json"));
  json_object_set_new (root, "$schema",
                       json_string ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", properties);
  json_object_set_new (root, "required", required);
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


json_t *
schema_notice_list (void)
{
  json_t *root = json_object ();
  json_t *properties = json_object ();
  json_t *limit = json_object ();
  json_t *cursor = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/notice.list.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (limit, "type", json_string ("integer"));
  json_object_set_new (limit, "minimum", json_integer (1));
  json_object_set_new (limit, "maximum", json_integer (100));
  json_object_set_new (cursor, "type", json_array ());
  json_t *cursor_types = json_object_get (cursor, "type");
  json_array_append_new (cursor_types, json_string ("string"));
  json_array_append_new (cursor_types, json_string ("null"));
  json_object_set_new (properties, "limit", limit);
  json_object_set_new (properties, "cursor", cursor);
  json_t *include_expired = json_object ();
  json_object_set_new (include_expired, "type", json_string ("boolean"));
  json_object_set_new (properties, "include_expired", include_expired);
  json_object_set_new (root, "properties", properties);
  json_object_set_new (root, "required", json_array ());
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}

json_t *
schema_events_resume (void)
{
  json_t *root = json_object ();
  json_t *properties = json_object ();
  if (!root || !properties)
    {
      if (root) json_decref (root);
      if (properties) json_decref (properties);
      return NULL;
    }
  json_object_set_new (root, "$id",
                       json_string ("ge://schema/events.resume.json"));
  json_object_set_new (root, "$schema",
                       json_string ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));

  const char *cursor_fields[] = {"after_cursor", "through_cursor"};
  for (size_t i = 0; i < sizeof cursor_fields / sizeof cursor_fields[0]; ++i)
    {
      json_t *field = json_object ();
      json_object_set_new (field, "type", json_string ("string"));
      json_object_set_new (properties, cursor_fields[i], field);
    }
  json_t *limit = json_object ();
  json_object_set_new (limit, "type", json_string ("integer"));
  json_object_set_new (limit, "minimum", json_integer (1));
  json_object_set_new (limit, "maximum", json_integer (500));
  json_object_set_new (properties, "limit", limit);
  json_object_set_new (root, "properties", properties);
  json_object_set_new (root, "required", json_array ());
  json_object_set_new (root, "additionalProperties", json_false ());
  return root;
}

json_t *
schema_events_resume_response (void)
{
  json_t *root = json_object ();
  json_t *properties = json_object ();
  json_t *events = json_object ();
  json_t *item = json_object ();
  json_t *item_properties = json_object ();
  if (!root || !properties || !events || !item || !item_properties)
    {
      json_decref (root);
      json_decref (properties);
      json_decref (events);
      json_decref (item);
      json_decref (item_properties);
      return NULL;
    }
  json_object_set_new (root, "$id",
                       json_string ("ge://schema/events.resume.response.json"));
  json_object_set_new (root, "$schema",
                       json_string ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));

  json_object_set_new (item, "type", json_string ("object"));
  const char *item_string_fields[] = {"id", "ts", "type"};
  for (size_t i = 0; i < sizeof item_string_fields / sizeof item_string_fields[0]; ++i)
    {
      json_t *field = json_object ();
      json_object_set_new (field, "type", json_string ("string"));
      json_object_set_new (item_properties, item_string_fields[i], field);
    }
  json_t *data = json_object ();
  json_object_set_new (data, "type", json_string ("object"));
  json_object_set_new (item_properties, "data", data);
  json_t *meta = json_object ();
  json_object_set_new (meta, "type", json_string ("object"));
  json_t *meta_properties = json_object ();
  const char *meta_string_fields[] = {"topic", "cursor"};
  for (size_t i = 0; i < sizeof meta_string_fields / sizeof meta_string_fields[0]; ++i)
    {
      json_t *field = json_object ();
      json_object_set_new (field, "type", json_string ("string"));
      json_object_set_new (meta_properties, meta_string_fields[i], field);
    }
  json_t *replayable = json_object ();
  json_object_set_new (replayable, "type", json_string ("boolean"));
  json_object_set_new (meta_properties, "replayable", replayable);
  json_object_set_new (meta, "properties", meta_properties);
  json_object_set_new (meta, "required",
                       json_pack ("[s]", "replayable"));
  json_object_set_new (meta, "additionalProperties", json_true ());
  json_object_set_new (item_properties, "meta", meta);
  json_object_set_new (item, "properties", item_properties);
  json_object_set_new (item, "required",
                       json_pack ("[sssss]", "id", "ts", "type", "data",
                                  "meta"));
  json_object_set_new (item, "additionalProperties", json_true ());
  json_object_set_new (events, "type", json_string ("array"));
  json_object_set_new (events, "items", item);
  json_object_set_new (properties, "events", events);

  const char *cursor_fields[] = {"next_cursor", "high_watermark"};
  for (size_t i = 0; i < sizeof cursor_fields / sizeof cursor_fields[0]; ++i)
    {
      json_t *field = json_object ();
      json_object_set_new (field, "type", json_string ("string"));
      json_object_set_new (properties, cursor_fields[i], field);
    }
  json_t *has_more = json_object ();
  json_object_set_new (has_more, "type", json_string ("boolean"));
  json_object_set_new (properties, "has_more", has_more);
  json_object_set_new (root, "properties", properties);
  json_object_set_new (root, "required",
                       json_pack ("[ssss]", "events", "next_cursor",
                                  "high_watermark", "has_more"));
  json_object_set_new (root, "additionalProperties", json_false ());
  return root;
}


json_t *
schema_notice_ack (void)
{
  json_t *data_properties = json_object ();
  json_t *notice_id_prop = json_object ();
  json_object_set_new (notice_id_prop, "type", json_string ("integer"));
  json_object_set_new (data_properties, "notice_id", notice_id_prop);
  json_t *id_prop = json_object ();
  json_object_set_new (id_prop, "type", json_string ("integer"));
  json_object_set_new (data_properties, "id", id_prop);


  json_t *data_schema = json_object ();


  json_object_set_new (data_schema, "$id",
		       json_string ("ge://schema/notice.ack.json"));
  json_object_set_new (data_schema, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (data_schema, "type", json_string ("object"));
  json_object_set_new (data_schema, "properties", data_properties);


  json_object_set_new (data_schema, "required", json_array ());


  json_object_set_new (data_schema, "additionalProperties", json_boolean (0));
  return data_schema;
}


/* --- Insurance --- */
json_t *
schema_insurance_policies_list (void)
{
  json_t *data_schema = json_object ();
  json_object_set_new (data_schema, "$id",
		       json_string
		       ("ge://schema/insurance.policies.list.json"));
  json_object_set_new (data_schema, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (data_schema, "type", json_string ("object"));
  json_object_set_new (data_schema, "properties", json_object ());
  json_object_set_new (data_schema, "required", json_array ());
  json_object_set_new (data_schema, "additionalProperties", json_boolean (0));
  return data_schema;
}


json_t *
schema_insurance_policies_buy (void)
{
  json_t *data_properties = json_object ();


  json_t *subject_type_prop = json_object ();
  json_object_set_new (subject_type_prop, "type", json_string ("string"));
  json_t *subject_type_enum = json_array ();


  json_array_append_new (subject_type_enum, json_string ("ship"));
  json_object_set_new (subject_type_prop, "enum", subject_type_enum);
  json_object_set_new (data_properties, "subject_type", subject_type_prop);


  json_t *subject_id_prop = json_object ();


  json_object_set_new (subject_id_prop, "type", json_string ("integer"));
  json_object_set_new (data_properties, "subject_id", subject_id_prop);


  json_t *duration_prop = json_object ();


  json_object_set_new (duration_prop, "type", json_string ("integer"));
  json_object_set_new (data_properties, "duration", duration_prop);


  json_t *premium_prop = json_object ();


  json_object_set_new (premium_prop, "type", json_string ("integer"));
  json_object_set_new (data_properties, "premium", premium_prop);

  json_t *payout_prop = json_object (); json_object_set_new (payout_prop, "type", json_string ("integer"));
  json_object_set_new (data_properties, "payout", payout_prop);
  json_t *fund_prop = json_object (); json_object_set_new (fund_prop, "type", json_string ("integer"));
  json_object_set_new (data_properties, "fund_id", fund_prop);


  json_t *data_schema = json_object ();


  json_object_set_new (data_schema, "$id",
		       json_string
		       ("ge://schema/insurance.policies.buy.json"));
  json_object_set_new (data_schema, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (data_schema, "type", json_string ("object"));
  json_object_set_new (data_schema, "properties", data_properties);


  json_t *required = json_array ();


  json_array_append_new (required, json_string ("subject_type"));
  json_array_append_new (required, json_string ("subject_id"));
  json_array_append_new (required, json_string ("duration"));
  json_array_append_new (required, json_string ("premium"));
  json_array_append_new (required, json_string ("payout"));
  json_array_append_new (required, json_string ("fund_id"));
  json_object_set_new (data_schema, "required", required);


  json_object_set_new (data_schema, "additionalProperties", json_boolean (0));
  return data_schema;
}


json_t *
schema_insurance_claim_file (void)
{
  json_t *data_properties = json_object ();


  json_t *policy_id_prop = json_object ();
  json_object_set_new (policy_id_prop, "type", json_string ("integer"));
  json_object_set_new (data_properties, "policy_id", policy_id_prop);

  json_t *claim_id_prop = json_object (); json_object_set_new (claim_id_prop, "type", json_string ("integer"));
  json_object_set_new (data_properties, "claim_id", claim_id_prop);
  json_t *event_id_prop = json_object (); json_object_set_new (event_id_prop, "type", json_string ("string"));
  json_object_set_new (data_properties, "event_id", event_id_prop);
  json_t *amount_prop = json_object (); json_object_set_new (amount_prop, "type", json_string ("integer"));
  json_object_set_new (data_properties, "amount", amount_prop);


  json_t *incident_desc_prop = json_object ();


  json_object_set_new (incident_desc_prop, "type", json_string ("string"));
  json_object_set_new (data_properties,
		       "incident_description", incident_desc_prop);


  json_t *data_schema = json_object ();


  json_object_set_new (data_schema, "$id",
		       json_string ("ge://schema/insurance.claim.file.json"));
  json_object_set_new (data_schema, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (data_schema, "type", json_string ("object"));
  json_object_set_new (data_schema, "properties", data_properties);


  json_t *required = json_array ();


  json_array_append_new (required, json_string ("claim_id"));
  json_array_append_new (required, json_string ("event_id"));
  json_array_append_new (required, json_string ("amount"));
  json_object_set_new (data_schema, "required", required);


  json_object_set_new (data_schema, "additionalProperties", json_boolean (0));
  return data_schema;
}


/* --- Fines --- */
json_t *
schema_fine_list (void)
{
  json_t *data_schema = json_object ();
  json_object_set_new (data_schema, "$id",
		       json_string ("ge://schema/fine.list.json"));
  json_object_set_new (data_schema, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (data_schema, "type", json_string ("object"));
  json_object_set_new (data_schema, "properties", json_object ());
  json_object_set_new (data_schema, "required", json_array ());
  json_object_set_new (data_schema, "additionalProperties", json_boolean (0));
  return data_schema;
}


json_t *
schema_fine_pay (void)
{
  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/fine.pay.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));


  json_t *props = json_object ();


  json_object_set_new (root, "properties", props);


  json_t *fine_id_prop = json_object ();


  json_object_set_new (fine_id_prop, "type", json_string ("integer"));
  json_object_set_new (props, "fine_id", fine_id_prop);


  json_t *amount_prop = json_object ();


  json_object_set_new (amount_prop, "type", json_string ("integer"));
  json_object_set_new (props, "amount", amount_prop);


  json_t *req = json_array ();


  json_array_append_new (req, json_string ("fine_id"));


  json_object_set_new (root, "required", req);


  json_object_set_new (root, "additionalProperties", json_false ());


  return root;
}


/* --- News --- */
json_t *
schema_news_read (void)
{
  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/news.read.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", json_object ());
  // Empty properties object
  json_object_set_new (root, "required", json_array ());
  // No required properties
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


/* --- Subscribe --- */
json_t *
schema_subscribe_add (void)
{
  json_t *props = json_object ();

  json_t *topic_prop = json_object ();
  json_object_set_new (topic_prop, "type", json_string ("string"));
  json_object_set (props, "topic", topic_prop);
  json_object_set (props, "event_type", topic_prop);
  json_decref (topic_prop);
  json_t *filter_prop = json_object ();
  json_object_set_new (filter_prop, "type", json_string ("string"));
  json_object_set_new (props, "filter_json", filter_prop);

  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/subscribe.add.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", props);

  json_t *any_of = json_array ();
  json_t *topic_required = json_object ();
  json_t *topic_array = json_array ();
  json_array_append_new (topic_array, json_string ("topic"));
  json_object_set_new (topic_required, "required", topic_array);
  json_array_append_new (any_of, topic_required);
  json_t *event_required = json_object ();
  json_t *event_array = json_array ();
  json_array_append_new (event_array, json_string ("event_type"));
  json_object_set_new (event_required, "required", event_array);
  json_array_append_new (any_of, event_required);
  json_object_set_new (root, "anyOf", any_of);
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


json_t *
schema_subscribe_remove (void)
{
  json_t *props = json_object ();

  json_t *topic_prop = json_object ();
  json_object_set_new (topic_prop, "type", json_string ("string"));
  json_object_set (props, "topic", topic_prop);
  json_object_set (props, "event_type", topic_prop);
  json_decref (topic_prop);

  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/subscribe.remove.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", props);

  json_t *any_of = json_array ();
  json_t *topic_required = json_object ();
  json_t *topic_array = json_array ();
  json_array_append_new (topic_array, json_string ("topic"));
  json_object_set_new (topic_required, "required", topic_array);
  json_array_append_new (any_of, topic_required);
  json_t *event_required = json_object ();
  json_t *event_array = json_array ();
  json_array_append_new (event_array, json_string ("event_type"));
  json_object_set_new (event_required, "required", event_array);
  json_array_append_new (any_of, event_required);
  json_object_set_new (root, "anyOf", any_of);
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


json_t *
schema_subscribe_list (void)
{
  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/subscribe.list.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", json_object ());
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


json_t *
schema_subscribe_catalog (void)
{
  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/subscribe.catalog.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", json_object ());
  // Empty properties object
  json_object_set_new (root, "required", json_array ());
  // No required properties
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


/* --- Bulk --- */
json_t *
schema_bulk_execute (void)
{
  json_t *props = json_object ();

  json_t *commands_prop = json_object ();
  json_object_set_new (commands_prop, "type", json_string ("array"));
  json_object_set_new (commands_prop, "minItems", json_integer (1));
  json_object_set_new (props, "commands", commands_prop);

  json_t *root = json_object ();
  json_object_set_new (root,
		       "$id", json_string ("ge://schema/bulk.execute.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", props);

  json_t *required = json_array ();
  json_array_append_new (required, json_string ("commands"));
  json_object_set_new (root, "required", required);
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


/* --- Player --- */
json_t *
schema_player_set_trade_account_preference (void)
{
  json_t *data_props = json_object ();


  json_t *pref_prop = json_object ();
  json_object_set_new (pref_prop, "type", json_string ("integer"));
  json_t *pref_enum = json_array ();


  json_array_append_new (pref_enum, json_integer (0));
  json_array_append_new (pref_enum, json_integer (1));
  json_object_set_new (pref_prop, "enum", pref_enum);
  json_object_set_new (data_props, "preference", pref_prop);


  json_t *data_schema = json_object ();


  json_object_set_new (data_schema,
		       "$id",
		       json_string
		       ("ge://schema/player.set_trade_account_preference.json"));
  json_object_set_new (data_schema, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (data_schema, "type", json_string ("object"));
  json_object_set_new (data_schema, "properties", data_props);


  json_t *required = json_array ();


  json_array_append_new (required, json_string ("preference"));
  json_object_set_new (data_schema, "required", required);


  json_object_set_new (data_schema, "additionalProperties", json_boolean (0));
  return data_schema;
}


/* --- Player --- */
json_t *
schema_player_my_info (void)
{
  json_t *data_schema = json_object ();
  json_object_set_new (data_schema, "$id",
		       json_string ("ge://schema/player.my_info.json"));
  json_object_set_new (data_schema, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (data_schema, "type", json_string ("object"));
  json_object_set_new (data_schema, "properties", json_object ());
  // Empty properties object
  json_object_set_new (data_schema, "required", json_array ());
  // No required properties
  json_object_set_new (data_schema, "additionalProperties", json_boolean (0));
  return data_schema;
}


json_t *
schema_player_computer_recommend_routes (void)
{
  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string
		       ("ge://schema/player.computer.recommend_routes.json"));
  json_object_set_new (root, "type", json_string ("object"));

  json_t *props = json_object ();
  json_object_set_new (root, "properties", props);

  json_t *max_hops_between = json_object ();
  json_object_set_new (max_hops_between, "type", json_string ("integer"));
  json_object_set_new (max_hops_between, "default", json_integer (10));
  json_object_set_new (props, "max_hops_between", max_hops_between);

  json_t *max_hops_from_player = json_object ();
  json_object_set_new (max_hops_from_player, "type", json_string ("integer"));
  json_object_set_new (max_hops_from_player, "default", json_integer (20));
  json_object_set_new (props, "max_hops_from_player", max_hops_from_player);

  json_t *require_two_way = json_object ();
  json_object_set_new (require_two_way, "type", json_string ("boolean"));
  json_object_set_new (require_two_way, "default", json_false ());
  json_object_set_new (props, "require_two_way", require_two_way);

  json_t *limit = json_object ();
  json_object_set_new (limit, "type", json_string ("integer"));
  json_object_set_new (limit, "default", json_integer (10));
  json_object_set_new (props, "limit", limit);

  return root;
}

json_t *
schema_player_computer_trade_routes_response (void)
{
  json_t *route_props = json_object ();
  const char *string_fields[] = {"port_a_name", "port_b_name", "commodity"};
  const char *integer_fields[] = {"port_a_id", "port_b_id", "sector_a_id",
				  "sector_b_id", "approach_sector_id",
				  "hops_between", "hops_from_player",
				  "estimated_profit_a_to_b",
				  "estimated_profit_b_to_a"};
  const char *boolean_fields[] = {"is_two_way", "a_to_b", "b_to_a"};
  for (size_t i = 0; i < sizeof string_fields / sizeof string_fields[0]; ++i)
    {
      json_t *prop = json_object ();
      json_object_set_new (prop, "type", json_string ("string"));
      json_object_set_new (route_props, string_fields[i], prop);
    }
  for (size_t i = 0; i < sizeof integer_fields / sizeof integer_fields[0]; ++i)
    {
      json_t *prop = json_object ();
      json_object_set_new (prop, "type", json_string ("integer"));
      json_object_set_new (route_props, integer_fields[i], prop);
    }
  for (size_t i = 0; i < sizeof boolean_fields / sizeof boolean_fields[0]; ++i)
    {
      json_t *prop = json_object ();
      json_object_set_new (prop, "type", json_string ("boolean"));
      json_object_set_new (route_props, boolean_fields[i], prop);
    }
  json_t *route = json_object ();
  json_object_set_new (route, "type", json_string ("object"));
  json_object_set_new (route, "properties", route_props);
  json_t *routes = json_object ();
  json_object_set_new (routes, "type", json_string ("array"));
  json_object_set_new (routes, "items", route);

  json_t *props = json_object ();
  json_object_set_new (props, "routes", routes);
  const char *string_top[] = {"pathing_model"};
  const char *integer_top[] = {"pairs_checked"};
  const char *boolean_top[] = {"truncated"};
  for (size_t i = 0; i < sizeof string_top / sizeof string_top[0]; ++i)
    {
      json_t *prop = json_object ();
      json_object_set_new (prop, "type", json_string ("string"));
      json_object_set_new (props, string_top[i], prop);
    }
  for (size_t i = 0; i < sizeof integer_top / sizeof integer_top[0]; ++i)
    {
      json_t *prop = json_object ();
      json_object_set_new (prop, "type", json_string ("integer"));
      json_object_set_new (props, integer_top[i], prop);
    }
  for (size_t i = 0; i < sizeof boolean_top / sizeof boolean_top[0]; ++i)
    {
      json_t *prop = json_object ();
      json_object_set_new (prop, "type", json_string ("boolean"));
      json_object_set_new (props, boolean_top[i], prop);
    }
  json_t *root = json_object ();
  json_object_set_new (root, "$id", json_string ("ge://schema/player.computer.trade_routes.json"));
  json_object_set_new (root, "$schema", json_string ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", props);
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


/* --- Player --- */
json_t *
schema_player_info (void)
{
  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/player.info.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));

  json_t *props = json_object ();


  json_object_set_new (root, "properties", props);

  /* Player Object */
  json_t *player = json_object ();


  json_object_set_new (props, "player", player);
  json_object_set_new (player, "type", json_string ("object"));
  json_t *p_props = json_object ();


  json_object_set_new (player, "properties", p_props);

  json_t *id_prop = json_object ();


  json_object_set_new (id_prop, "type", json_string ("integer"));
  json_object_set_new (p_props, "id", id_prop);


  json_t *user_prop = json_object ();


  json_object_set_new (user_prop, "type", json_string ("string"));
  json_object_set_new (p_props, "username", user_prop);


  json_t *credits_prop = json_object ();


  json_object_set_new (credits_prop, "type", json_string ("string"));
  json_object_set_new (p_props, "credits", credits_prop);


  json_t *exp_prop = json_object ();


  json_object_set_new (exp_prop, "type", json_string ("integer"));
  json_object_set_new (p_props, "experience", exp_prop);


  json_t *align_prop = json_object ();


  json_object_set_new (align_prop, "type", json_string ("integer"));
  json_object_set_new (p_props, "alignment", align_prop);


  json_t *score_prop = json_object ();


  json_object_set_new (score_prop, "type", json_string ("integer"));
  json_object_set_new (p_props, "score", score_prop);

  json_t *turns_prop = json_object ();


  json_object_set_new (turns_prop, "type", json_string ("integer"));
  json_object_set_new (p_props, "turns_remaining", turns_prop);

  /* Ships Array */
  json_t *ships = json_object ();


  json_object_set_new (props, "ships", ships);
  json_object_set_new (ships, "type", json_string ("array"));
  json_t *ship_item = json_object ();


  json_object_set_new (ships, "items", ship_item);
  json_object_set_new (ship_item, "type", json_string ("object"));

  json_t *ship_props = json_object ();


  json_object_set_new (ship_item, "properties", ship_props);
  json_t *ship_id_prop = json_object ();


  json_object_set_new (ship_id_prop, "type", json_string ("integer"));
  json_object_set_new (ship_props, "id", ship_id_prop);


  json_t *ship_name_prop = json_object ();


  json_object_set_new (ship_name_prop, "type", json_string ("string"));
  json_object_set_new (ship_props, "name", ship_name_prop);

  json_object_set_new (root, "additionalProperties", 0);
  return root;
}


json_t *
schema_player_list_online_request (void)
{
  json_t *properties = json_object ();
  json_t *required = json_array ();
  json_t *page = json_object ();
  json_object_set_new (page, "type", json_string ("integer"));
  json_object_set_new (page, "minimum", json_integer (1));
  json_object_set_new (page, "default", json_integer (1));
  json_object_set_new (properties, "page", page);
  json_t *limit = json_object ();
  json_object_set_new (limit, "type", json_string ("integer"));
  json_object_set_new (limit, "minimum", json_integer (1));
  json_object_set_new (limit, "maximum", json_integer (1000));
  json_object_set_new (limit, "default", json_integer (50));
  json_object_set_new (properties, "limit", limit);


  json_t *data_schema = json_object ();


  json_object_set_new (data_schema, "$id",
		       json_string
		       ("ge://schema/player.list_online.request.json"));
  json_object_set_new (data_schema, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (data_schema, "type", json_string ("object"));
  json_object_set_new (data_schema, "properties", properties);
  json_object_set_new (data_schema, "required", required);
  json_object_set_new (data_schema, "additionalProperties", json_boolean (0));


  return data_schema;
}


json_t *
schema_player_list_online_response (void)
{
  json_t *properties = json_object ();
  json_t *required = json_array ();


  // total_online property
  json_t *total_online_prop = json_object ();
  json_object_set_new (total_online_prop, "type", json_string ("integer"));
  json_object_set_new (properties, "total_online", total_online_prop);
  json_array_append_new (required, json_string ("total_online"));


  // returned_count property
  json_t *returned_count_prop = json_object ();


  json_object_set_new (returned_count_prop, "type", json_string ("integer"));
  json_object_set_new (properties, "returned_count", returned_count_prop);
  json_array_append_new (required, json_string ("returned_count"));


  json_t *page_prop = json_object ();
  json_object_set_new (page_prop, "type", json_string ("integer"));
  json_object_set_new (properties, "page", page_prop);
  json_array_append_new (required, json_string ("page"));


  // limit property
  json_t *limit_prop = json_object ();


  json_object_set_new (limit_prop, "type", json_string ("integer"));
  json_object_set_new (properties, "limit", limit_prop);
  json_array_append_new (required, json_string ("limit"));


  // Public allowlist only: no session, address, sector or connection data.
  json_t *player_props = json_object ();
  json_t *player_required = json_array ();
  const char *field_names[] = {"player_id", "username", "corporation", "alignment"};
  const char *field_types[] = {"integer", "string", NULL, "integer"};
  for (size_t i = 0; i < 4; ++i)
    {
      json_t *field = json_object ();
      if (i == 2)
        {
          json_t *types = json_array ();
          json_array_append_new (types, json_string ("string"));
          json_array_append_new (types, json_string ("null"));
          json_object_set_new (field, "type", types);
        }
      else
        json_object_set_new (field, "type", json_string (field_types[i]));
      json_object_set_new (player_props, field_names[i], field);
      json_array_append_new (player_required, json_string (field_names[i]));
    }
  json_t *player_item_schema = json_object ();
  json_object_set_new (player_item_schema, "type", json_string ("object"));
  json_object_set_new (player_item_schema, "properties", player_props);
  json_object_set_new (player_item_schema, "required", player_required);
  json_object_set_new (player_item_schema, "additionalProperties", json_false ());


  json_t *players_prop = json_object ();


  json_object_set_new (players_prop, "type", json_string ("array"));
  json_object_set_new (players_prop, "items", player_item_schema);
  json_object_set_new (properties, "players", players_prop);
  json_array_append_new (required, json_string ("players"));


  json_t *data_schema = json_object ();


  json_object_set_new (data_schema, "$id",
		       json_string
		       ("ge://schema/player.list_online.response.json"));
  json_object_set_new (data_schema, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (data_schema, "type", json_string ("object"));
  json_object_set_new (data_schema, "properties", properties);
  json_object_set_new (data_schema, "required", required);
  json_object_set_new (data_schema, "additionalProperties", json_boolean (0));


  return data_schema;
}


static json_t *
schema_bank_amount_request (const char *id)
{
  json_t *amount = json_object ();
  json_object_set_new (amount, "type", json_string ("integer"));
  json_object_set_new (amount, "minimum", json_integer (1));
  json_t *properties = json_object ();
  json_object_set_new (properties, "amount", amount);
  json_t *required = json_array ();
  json_array_append_new (required, json_string ("amount"));
  json_t *root = json_object ();
  json_object_set_new (root, "$id", json_string (id));
  json_object_set_new (root, "$schema", json_string ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", properties);
  json_object_set_new (root, "required", required);
  json_object_set_new (root, "additionalProperties", json_false ());
  return root;
}

json_t *
schema_bank_deposit (void)
{
  return schema_bank_amount_request ("ge://schema/bank.deposit.json");
}

json_t *
schema_bank_withdraw (void)
{
  return schema_bank_amount_request ("ge://schema/bank.withdraw.json");
}

json_t *
schema_bank_transfer (void)
{
  json_t *properties = json_object ();
  json_t *amount = json_object ();
  json_object_set_new (amount, "type", json_string ("integer"));
  json_object_set_new (amount, "minimum", json_integer (1));
  json_object_set_new (properties, "amount", amount);
  const char *recipient_keys[] = {"to_player_id", "recipient_id"};
  for (size_t i = 0; i < sizeof recipient_keys / sizeof recipient_keys[0]; ++i)
    {
      json_t *recipient = json_object ();
      json_object_set_new (recipient, "type", json_string ("integer"));
      json_object_set_new (recipient, "minimum", json_integer (1));
      json_object_set_new (properties, recipient_keys[i], recipient);
    }
  /* Older clients send these fields; the current handler accepts but ignores
     them, so keep them described while clients migrate to the supported args. */
  json_t *recipient_type = json_object ();
  json_object_set_new (recipient_type, "type", json_string ("string"));
  json_object_set_new (properties, "recipient_type", recipient_type);
  json_t *memo = json_object ();
  json_object_set_new (memo, "type", json_string ("string"));
  json_object_set_new (properties, "memo", memo);
  json_t *required = json_array ();
  json_array_append_new (required, json_string ("amount"));
  json_t *recipient_by_id = json_object ();
  json_t *recipient_by_id_required = json_array ();
  json_array_append_new (recipient_by_id_required, json_string ("to_player_id"));
  json_object_set_new (recipient_by_id, "required", recipient_by_id_required);
  json_t *recipient_by_alias = json_object ();
  json_t *recipient_by_alias_required = json_array ();
  json_array_append_new (recipient_by_alias_required, json_string ("recipient_id"));
  json_object_set_new (recipient_by_alias, "required", recipient_by_alias_required);
  json_t *recipient_requirement = json_array ();
  json_array_append_new (recipient_requirement, recipient_by_id);
  json_array_append_new (recipient_requirement, recipient_by_alias);
  json_t *root = json_object ();
  json_object_set_new (root, "$id", json_string ("ge://schema/bank.transfer.json"));
  json_object_set_new (root, "$schema", json_string ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", properties);
  json_object_set_new (root, "required", required);
  json_object_set_new (root, "anyOf", recipient_requirement);
  return root;
}

json_t *
schema_combat_attack_planet (void)
{
  json_t *planet_id = json_object ();
  json_object_set_new (planet_id, "type", json_string ("integer"));
  json_object_set_new (planet_id, "minimum", json_integer (1));
  json_t *properties = json_object ();
  json_object_set_new (properties, "planet_id", planet_id);
  json_t *enslave = json_object ();
  json_object_set_new (enslave, "type", json_string ("boolean"));
  json_object_set_new (properties, "enslave_colonists", enslave);
  json_t *required = json_array ();
  json_array_append_new (required, json_string ("planet_id"));
  json_t *root = json_object ();
  json_object_set_new (root, "$id", json_string ("ge://schema/combat.attack_planet.json"));
  json_object_set_new (root, "$schema", json_string ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", properties);
  json_object_set_new (root, "required", required);
  json_object_set_new (root, "additionalProperties", json_false ());
  return root;
}

json_t *
schema_bank_balance (void)
{
  json_t *data_schema = json_object ();
  json_object_set_new (data_schema, "$id",
		       json_string ("ge://schema/bank.balance.json"));
  json_object_set_new (data_schema, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (data_schema, "type", json_string ("object"));
  json_object_set_new (data_schema, "properties", json_object ());
  json_object_set_new (data_schema, "required", json_array ());
  json_object_set_new (data_schema, "additionalProperties", json_boolean (0));
  return data_schema;
}

static json_t *
schema_corp_object (const char *id, const char *field, const char *type,
                    const char *required_field, long long minimum)
{
  json_t *properties = json_object ();
  if (field)
    {
      json_t *property = json_object ();
      json_object_set_new (property, "type", json_string (type));
      if (minimum > 0)
        json_object_set_new (property, "minimum", json_integer (minimum));
      json_object_set_new (properties, field, property);
    }
  json_t *required = json_array ();
  if (required_field)
    json_array_append_new (required, json_string (required_field));
  json_t *root = json_object ();
  json_object_set_new (root, "$id", json_string (id));
  json_object_set_new (root, "$schema", json_string ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", properties);
  json_object_set_new (root, "required", required);
  json_object_set_new (root, "additionalProperties", json_false ());
  return root;
}

json_t *
schema_corp_no_args (void)
{
  return schema_corp_object ("ge://schema/corp.request.json", NULL, NULL,
                             NULL, 0);
}

json_t *
schema_corp_create (void)
{
  return schema_corp_object ("ge://schema/corp.create.json", "name",
                             "string", "name", 0);
}

json_t *
schema_corp_join (void)
{
  return schema_corp_object ("ge://schema/corp.join.json", "corp_id",
                             "integer", "corp_id", 1);
}

json_t *
schema_corp_roster (void)
{
  return schema_corp_object ("ge://schema/corp.roster.json", "corp_id",
                             "integer", "corp_id", 1);
}

json_t *
schema_corp_target_player (void)
{
  return schema_corp_object ("ge://schema/corp.target_player.json",
                             "target_player_id", "integer",
                             "target_player_id", 1);
}

json_t *
schema_corp_amount (void)
{
  return schema_corp_object ("ge://schema/corp.amount.json", "amount",
                             "integer", "amount", 1);
}

json_t *
schema_corp_member_transfer (void)
{
  json_t *properties = json_object ();
  json_t *target = json_object ();
  json_object_set_new (target, "type", json_string ("integer"));
  json_object_set_new (target, "minimum", json_integer (1));
  json_object_set_new (properties, "target_player_id", target);
  json_t *asset = json_object ();
  json_object_set_new (asset, "type", json_string ("string"));
  json_t *asset_enum = json_array ();
  json_array_append_new (asset_enum, json_string ("credits"));
  json_array_append_new (asset_enum, json_string ("fighters"));
  json_array_append_new (asset_enum, json_string ("mines"));
  json_array_append_new (asset_enum, json_string ("shields"));
  json_object_set_new (asset, "enum", asset_enum);
  json_object_set_new (properties, "asset", asset);
  json_t *quantity = json_object ();
  json_object_set_new (quantity, "type", json_string ("integer"));
  json_object_set_new (quantity, "minimum", json_integer (1));
  json_object_set_new (properties, "quantity", quantity);
  json_t *required = json_array ();
  json_array_append_new (required, json_string ("target_player_id"));
  json_array_append_new (required, json_string ("asset"));
  json_array_append_new (required, json_string ("quantity"));
  json_t *root = json_object ();
  json_object_set_new (root, "$id",
                       json_string ("ge://schema/corp.member.transfer.json"));
  json_object_set_new (root, "$schema",
                       json_string ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", properties);
  json_object_set_new (root, "required", required);
  json_object_set_new (root, "additionalProperties", json_false ());
  return root;
}

json_t *
schema_corp_statement (void)
{
  return schema_corp_object ("ge://schema/corp.statement.json", "limit",
                             "integer", NULL, 1);
}

static void
schema_nav_add_field (json_t *properties, const char *name, const char *type,
                      long long minimum)
{
  json_t *field = json_object ();
  json_object_set_new (field, "type", json_string (type));
  if (minimum > 0)
    json_object_set_new (field, "minimum", json_integer (minimum));
  json_object_set_new (properties, name, field);
}

static json_t *
schema_nav_request (const char *id, json_t *properties, json_t *required)
{
  json_t *root = json_object ();
  json_object_set_new (root, "$id", json_string (id));
  json_object_set_new (root, "$schema", json_string ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", properties);
  json_object_set_new (root, "required", required);
  json_object_set_new (root, "additionalProperties", json_false ());
  return root;
}

static void
schema_nav_require (json_t *required, const char *field)
{
  json_array_append_new (required, json_string (field));
}

json_t *
schema_nav_no_args (void)
{
  return schema_nav_request ("ge://schema/nav.empty.json", json_object (),
                             json_array ());
}

json_t *
schema_nav_bookmark_add (void)
{
  json_t *properties = json_object ();
  json_t *required = json_array ();
  schema_nav_add_field (properties, "name", "string", 0);
  schema_nav_add_field (properties, "sector_id", "integer", 1);
  schema_nav_require (required, "name");
  schema_nav_require (required, "sector_id");
  return schema_nav_request ("ge://schema/nav.bookmark.add.json", properties,
                             required);
}

json_t *
schema_nav_bookmark_remove (void)
{
  json_t *properties = json_object ();
  json_t *required = json_array ();
  schema_nav_add_field (properties, "name", "string", 0);
  schema_nav_require (required, "name");
  return schema_nav_request ("ge://schema/nav.bookmark.remove.json", properties,
                             required);
}

json_t *
schema_nav_bookmark_set (void)
{
  json_t *bookmark_properties = json_object ();
  schema_nav_add_field (bookmark_properties, "name", "string", 0);
  schema_nav_add_field (bookmark_properties, "sector_id", "integer", 1);
  json_t *bookmark = json_object ();
  json_object_set_new (bookmark, "type", json_string ("object"));
  json_object_set_new (bookmark, "properties", bookmark_properties);
  json_t *items = json_object ();
  json_object_set_new (items, "type", json_string ("array"));
  json_object_set_new (items, "items", bookmark);
  json_t *properties = json_object ();
  json_object_set_new (properties, "bookmarks", items);
  json_t *required = json_array ();
  schema_nav_require (required, "bookmarks");
  return schema_nav_request ("ge://schema/nav.bookmark.set.json", properties,
                             required);
}

json_t *
schema_nav_avoid_sector (void)
{
  json_t *properties = json_object ();
  json_t *required = json_array ();
  schema_nav_add_field (properties, "sector_id", "integer", 1);
  schema_nav_require (required, "sector_id");
  return schema_nav_request ("ge://schema/nav.avoid.sector.json", properties,
                             required);
}

json_t *
schema_nav_avoid_set (void)
{
  json_t *integer = json_object ();
  json_object_set_new (integer, "type", json_string ("integer"));
  json_object_set_new (integer, "minimum", json_integer (1));
  json_t *items = json_object ();
  json_object_set_new (items, "type", json_string ("array"));
  json_object_set_new (items, "items", integer);
  json_t *properties = json_object ();
  json_object_set_new (properties, "avoid", items);
  json_t *required = json_array ();
  schema_nav_require (required, "avoid");
  return schema_nav_request ("ge://schema/nav.avoid.set.json", properties,
                             required);
}

json_t *
schema_note_list (void)
{
  json_t *properties = json_object ();
  schema_nav_add_field (properties, "scope", "string", 0);
  return schema_nav_request ("ge://schema/notes.list.json", properties,
                             json_array ());
}

json_t *
schema_note_set (void)
{
  json_t *properties = json_object ();
  json_t *required = json_array ();
  schema_nav_add_field (properties, "scope", "string", 0);
  schema_nav_add_field (properties, "key", "string", 0);
  schema_nav_add_field (properties, "note", "string", 0);
  schema_nav_require (required, "scope");
  schema_nav_require (required, "key");
  schema_nav_require (required, "note");
  return schema_nav_request ("ge://schema/notes.set.json", properties, required);
}

json_t *
schema_note_delete (void)
{
  json_t *properties = json_object ();
  json_t *required = json_array ();
  schema_nav_add_field (properties, "scope", "string", 0);
  schema_nav_add_field (properties, "key", "string", 0);
  schema_nav_require (required, "scope");
  schema_nav_require (required, "key");
  return schema_nav_request ("ge://schema/notes.delete.json", properties,
                             required);
}

static json_t *
schema_player_simple (const char *id, json_t *properties, json_t *required,
                      int allow_extra)
{
  json_t *root = schema_nav_request (id, properties, required);
  if (allow_extra)
    json_object_set_new (root, "additionalProperties", json_true ());
  return root;
}

static json_t *
schema_ship_sale_request (const char *id)
{
  json_t *properties = json_object ();
  json_t *required = json_array ();
  schema_nav_add_field (properties, "ship_id", "integer", 1);
  schema_nav_add_field (properties, "replacement_ship_id", "integer", 1);
  schema_nav_require (required, "ship_id");
  schema_nav_require (required, "replacement_ship_id");
  return schema_nav_request (id, properties, required);
}

json_t *
schema_ship_sell (void)
{
  return schema_ship_sale_request ("ge://schema/ship.sell.json");
}

json_t *
schema_shipyard_sell (void)
{
  return schema_ship_sale_request ("ge://schema/shipyard.sell.json");
}

json_t *
schema_ship_transfer (void)
{
  json_t *properties = json_object ();
  json_t *required = json_array ();
  schema_nav_add_field (properties, "ship_id", "integer", 1);
  schema_nav_add_field (properties, "target_player_id", "integer", 1);
  schema_nav_require (required, "ship_id");
  schema_nav_require (required, "target_player_id");
  return schema_nav_request ("ge://schema/ship.transfer.json", properties,
                             required);
}

json_t *
schema_player_get_prefs (void)
{
  return schema_player_simple ("ge://schema/player.get_prefs.json",
                               json_object (), json_array (), 0);
}

json_t *
schema_player_set_prefs (void)
{
  json_t *item_props = json_object ();
  schema_nav_add_field (item_props, "key", "string", 0);
  schema_nav_add_field (item_props, "type", "string", 0);
  json_object_set_new (item_props, "value", json_object ());
  json_t *item = json_object ();
  json_object_set_new (item, "type", json_string ("object"));
  json_object_set_new (item, "properties", item_props);
  json_t *items = json_object ();
  json_object_set_new (items, "type", json_string ("array"));
  json_object_set_new (items, "items", item);
  json_t *properties = json_object ();
  json_object_set_new (properties, "items", items);
  /* Legacy clients send arbitrary primitive keys at the top level. */
  return schema_player_simple ("ge://schema/player.set_prefs.json",
                               properties, json_array (), 1);
}

json_t *
schema_player_get_settings (void)
{
  return schema_player_simple ("ge://schema/player.get_settings.json",
                               json_object (), json_array (), 0);
}

json_t *
schema_player_set_settings (void)
{
  json_t *properties = json_object ();
  const char *arrays[] = {"bookmarks", "avoid", "subscriptions"};
  for (size_t i = 0; i < sizeof arrays / sizeof arrays[0]; ++i)
    {
      json_t *array = json_object ();
      json_object_set_new (array, "type", json_string ("array"));
      json_object_set_new (properties, arrays[i], array);
    }
  json_object_set_new (properties, "prefs", json_object ());
  return schema_player_simple ("ge://schema/player.set_settings.json",
                               properties, json_array (), 0);
}

json_t *
schema_player_get_topics (void)
{
  return schema_player_simple ("ge://schema/player.get_topics.json",
                               json_object (), json_array (), 0);
}

json_t *
schema_player_set_topics (void)
{
  json_t *properties = json_object ();
  json_t *topics = json_object ();
  json_object_set_new (topics, "type", json_string ("array"));
  json_object_set_new (properties, "topics", topics);
  json_t *subscriptions = json_object ();
  json_object_set_new (subscriptions, "type", json_string ("array"));
  json_object_set_new (properties, "subscriptions", subscriptions);
  return schema_player_simple ("ge://schema/player.set_topics.json",
                               properties, json_array (), 0);
}

json_t *
schema_move_transwarp (void)
{
  json_t *properties = json_object ();
  schema_nav_add_field (properties, "to_sector_id", "integer", 1);
  schema_nav_add_field (properties, "sector_id", "integer", 1);
  schema_nav_add_field (properties, "toll_offer_id", "string", 0);
  schema_nav_add_field (properties, "toll_accept", "boolean", 0);
  return schema_player_simple ("ge://schema/move.transwarp.json",
                               properties, json_array (), 0);
}

json_t *
schema_dock_status (void)
{
  json_t *properties = json_object ();
  schema_nav_add_field (properties, "action", "string", 0);
  return schema_player_simple ("ge://schema/dock.status.json",
                               properties, json_array (), 0);
}

json_t *
schema_news_no_args (void)
{
  return schema_player_simple ("ge://schema/news.request.json",
                               json_object (), json_array (), 0);
}

json_t *
schema_shipyard_upgrade (void)
{
  json_t *properties = json_object ();
  json_t *required = json_array ();
  schema_nav_add_field (properties, "new_type_id", "integer", 1);
  schema_nav_add_field (properties, "new_ship_name", "string", 0);
  schema_nav_add_field (properties, "used_inventory_id", "integer", 1);
  json_t *root = schema_player_simple ("ge://schema/shipyard.upgrade.json",
                                       properties, required, 0);

  /* Exactly one acquisition mode is valid: a new hull needs its type/name,
   * while used inventory is selected by its persistent listing identifier. */
  json_t *new_hull = json_object ();
  json_t *new_hull_required = json_array ();
  json_array_append_new (new_hull_required, json_string ("new_type_id"));
  json_array_append_new (new_hull_required, json_string ("new_ship_name"));
  json_object_set_new (new_hull, "required", new_hull_required);

  json_t *used_hull = json_object ();
  json_t *used_hull_required = json_array ();
  json_array_append_new (used_hull_required, json_string ("used_inventory_id"));
  json_object_set_new (used_hull, "required", used_hull_required);

  json_t *one_of = json_array ();
  json_array_append_new (one_of, new_hull);
  json_array_append_new (one_of, used_hull);
  json_object_set_new (root, "oneOf", one_of);
  return root;
}

static json_t *
schema_shipyard_response (const char *id, json_t *properties,
                          json_t *required)
{
  return schema_player_simple (id, properties, required, 0);
}

json_t *
schema_shipyard_list_response (void)
{
  json_t *properties = json_object ();
  schema_nav_add_field (properties, "sector_id", "integer", 1);
  schema_nav_add_field (properties, "is_shipyard", "boolean", 0);
  json_t *current_ship = json_object ();
  json_object_set_new (current_ship, "type", json_string ("object"));
  json_object_set_new (properties, "current_ship", current_ship);
  json_t *available = json_object ();
  json_object_set_new (available, "type", json_string ("array"));
  json_object_set_new (properties, "available", available);
  json_t *used_available = json_object ();
  json_object_set_new (used_available, "type", json_string ("array"));
  json_object_set_new (properties, "used_available", used_available);
  json_t *required = json_array ();
  const char *fields[] = {"sector_id", "is_shipyard", "current_ship", "available", "used_available"};
  for (size_t i = 0; i < sizeof fields / sizeof fields[0]; ++i)
    schema_nav_require (required, fields[i]);
  return schema_shipyard_response ("ge://schema/shipyard.list_v1.json",
                                  properties, required);
}

json_t *
schema_shipyard_upgraded_response (void)
{
  json_t *properties = json_object ();
  schema_nav_add_field (properties, "ship_id", "integer", 1);
  schema_nav_add_field (properties, "new_type_id", "integer", 1);
  schema_nav_add_field (properties, "new_ship_name", "string", 0);
  schema_nav_add_field (properties, "credits_spent", "integer", 0);
  schema_nav_add_field (properties, "used_inventory_id", "integer", 1);
  json_t *required = json_array ();
  const char *fields[] = {"ship_id", "new_type_id", "new_ship_name", "credits_spent"};
  for (size_t i = 0; i < sizeof fields / sizeof fields[0]; ++i)
    schema_nav_require (required, fields[i]);
  return schema_shipyard_response ("ge://schema/shipyard.upgraded_v1.json",
                                  properties, required);
}

json_t *
schema_ship_sold_response (void)
{
  json_t *properties = json_object ();
  json_t *required = json_array ();
  schema_nav_add_field (properties, "ship_id", "integer", 1);
  schema_nav_add_field (properties, "replacement_ship_id", "integer", 1);
  schema_nav_add_field (properties, "shipyard_port_id", "integer", 1);
  schema_nav_add_field (properties, "hull_valuation", "integer", 1);
  schema_nav_add_field (properties, "installed_equipment_valuation", "integer", 1);
  schema_nav_add_field (properties, "sale_factor_bp", "integer", 1);
  schema_nav_add_field (properties, "sale_proceeds", "integer", 1);
  schema_nav_add_field (properties, "updated_credits", "integer", 1);
  schema_nav_add_field (properties, "cargo_forfeited", "boolean", 0);
  schema_nav_add_field (properties, "insurance_terminated", "boolean", 0);
  schema_nav_add_field (properties, "sale_id", "integer", 1);
  schema_nav_add_field (properties, "used_inventory_id", "integer", 1);
  const char *fields[] = {
    "ship_id", "replacement_ship_id", "shipyard_port_id",
    "hull_valuation", "installed_equipment_valuation", "sale_factor_bp",
    "sale_proceeds", "updated_credits", "cargo_forfeited",
    "insurance_terminated", "sale_id", "used_inventory_id"
  };
  for (size_t i = 0; i < sizeof fields / sizeof fields[0]; ++i)
    schema_nav_require (required, fields[i]);
  return schema_shipyard_response ("ge://schema/ship.sold_v1.json",
                                   properties, required);
}


json_t *
schema_bank_history (void)
{
  json_t *root = json_object ();
  json_object_set_new (root,
		       "$id", json_string ("ge://schema/bank.history.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "required", json_array ());
  json_object_set_new (root, "additionalProperties", json_boolean (0));


  json_t *props = json_object ();


  json_object_set_new (root, "properties", props);


  json_t *limit_prop = json_object ();


  json_object_set_new (limit_prop, "type", json_string ("integer"));
  json_object_set_new (limit_prop, "minimum", json_integer (1));
  json_object_set_new (limit_prop, "maximum", json_integer (50));
  json_object_set_new (props, "limit", limit_prop);


  json_t *cursor_prop = json_object ();


  json_object_set_new (cursor_prop, "type", json_string ("string"));
  json_object_set_new (props, "cursor", cursor_prop);


  json_t *tx_type_enum = json_array ();


  json_array_append_new (tx_type_enum, json_string ("DEPOSIT"));
  json_array_append_new (tx_type_enum, json_string ("WITHDRAWAL"));
  json_array_append_new (tx_type_enum, json_string ("TRANSFER"));
  json_array_append_new (tx_type_enum, json_string ("INTEREST"));
  json_array_append_new (tx_type_enum, json_string ("FEE"));
  json_array_append_new (tx_type_enum, json_string ("WIRE"));
  json_array_append_new (tx_type_enum, json_string ("TAX"));
  json_array_append_new (tx_type_enum, json_string ("TRADE_BUY_FEE"));
  json_array_append_new (tx_type_enum, json_string ("TRADE_SELL_FEE"));
  json_array_append_new (tx_type_enum, json_string ("WITHDRAWAL_FEE"));
  json_array_append_new (tx_type_enum, json_string ("ADJUSTMENT"));


  json_t *tx_type_prop = json_object ();


  json_object_set_new (tx_type_prop, "type", json_string ("string"));
  json_object_set_new (tx_type_prop, "enum", tx_type_enum);
  json_object_set_new (props, "tx_type", tx_type_prop);


  json_t *start_date_prop = json_object ();


  json_object_set_new (start_date_prop, "type", json_string ("integer"));
  json_object_set_new (props, "start_date", start_date_prop);


  json_t *end_date_prop = json_object ();


  json_object_set_new (end_date_prop, "type", json_string ("integer"));
  json_object_set_new (props, "end_date", end_date_prop);


  json_t *min_amount_prop = json_object ();


  json_object_set_new (min_amount_prop, "type", json_string ("integer"));
  json_object_set_new (min_amount_prop, "minimum", json_integer (0));
  json_object_set_new (props, "min_amount", min_amount_prop);


  json_t *max_amount_prop = json_object ();


  json_object_set_new (max_amount_prop, "type", json_string ("integer"));
  json_object_set_new (max_amount_prop, "minimum", json_integer (0));
  json_object_set_new (props, "max_amount", max_amount_prop);


  return root;
}


json_t *
schema_bank_leaderboard (void)
{
  json_t *data_properties = json_object ();


  json_t *limit_prop = json_object ();
  json_object_set_new (limit_prop, "type", json_string ("integer"));
  json_object_set_new (limit_prop, "minimum", json_integer (1));
  json_object_set_new (limit_prop, "maximum", json_integer (100));
  json_object_set_new (data_properties, "limit", limit_prop);


  json_t *data_schema = json_object ();


  json_object_set_new (data_schema, "$id",
		       json_string ("ge://schema/bank.leaderboard.json"));
  json_object_set_new (data_schema, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (data_schema, "type", json_string ("object"));
  json_object_set_new (data_schema, "properties", data_properties);
  json_object_set_new (data_schema, "required", json_array ());
  json_object_set_new (data_schema, "additionalProperties", json_boolean (0));
  return data_schema;
}

json_t *
schema_bank_orders_create (void)
{
  return json_loads (
    "{\"$id\":\"ge://schema/bank.orders.create.json\","
    "\"$schema\":\"https://json-schema.org/draft/2020-12/schema\","
    "\"type\":\"object\",\"properties\":{"
    "\"recipient_player_id\":{\"type\":\"integer\",\"minimum\":1},"
    "\"amount\":{\"type\":\"integer\",\"minimum\":1},"
    "\"frequency\":{\"enum\":[\"daily\",\"weekly\",\"monthly\"]},"
    "\"time_utc\":{\"type\":\"string\",\"pattern\":\"^(?:[01][0-9]|2[0-3]):[0-5][0-9]$\"},"
    "\"weekday\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":7},"
    "\"day_of_month\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":31}},"
    "\"required\":[\"recipient_player_id\",\"amount\",\"frequency\",\"time_utc\"],"
    "\"additionalProperties\":false}", 0, NULL);
}

json_t *
schema_bank_orders_list (void)
{
  return json_loads (
    "{\"$id\":\"ge://schema/bank.orders.list.json\","
    "\"$schema\":\"https://json-schema.org/draft/2020-12/schema\","
    "\"type\":\"object\",\"properties\":{"
    "\"page\":{\"type\":\"integer\",\"minimum\":1},"
    "\"limit\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":100}},"
    "\"additionalProperties\":false}", 0, NULL);
}

json_t *
schema_bank_orders_cancel (void)
{
  return json_loads (
    "{\"$id\":\"ge://schema/bank.orders.cancel.json\","
    "\"$schema\":\"https://json-schema.org/draft/2020-12/schema\","
    "\"type\":\"object\",\"properties\":{"
    "\"order_id\":{\"type\":\"integer\",\"minimum\":1}},"
    "\"required\":[\"order_id\"],\"additionalProperties\":false}",
    0, NULL);
}

json_t *
schema_bank_orders_created_response (void)
{
  return json_loads (
    "{\"$id\":\"ge://schema/bank.orders.created.json\","
    "\"$schema\":\"https://json-schema.org/draft/2020-12/schema\","
    "\"type\":\"object\",\"properties\":{"
    "\"order_id\":{\"type\":\"integer\",\"minimum\":1},"
    "\"recipient_player_id\":{\"type\":\"integer\",\"minimum\":1},"
    "\"amount\":{\"type\":\"integer\",\"minimum\":1},"
    "\"frequency\":{\"enum\":[\"daily\",\"weekly\",\"monthly\"]},"
    "\"time_utc\":{\"type\":\"string\"},"
    "\"next_run_at\":{\"type\":\"integer\"}},"
    "\"required\":[\"order_id\",\"recipient_player_id\",\"amount\","
    "\"frequency\",\"time_utc\",\"next_run_at\"],"
    "\"additionalProperties\":false}", 0, NULL);
}

json_t *
schema_bank_orders_list_response (void)
{
  return json_loads (
    "{\"$id\":\"ge://schema/bank.orders.list_v1.json\","
    "\"$schema\":\"https://json-schema.org/draft/2020-12/schema\","
    "\"type\":\"object\",\"properties\":{"
    "\"orders\":{\"type\":\"array\",\"items\":{\"type\":\"object\"}},"
    "\"page\":{\"type\":\"integer\",\"minimum\":1},"
    "\"limit\":{\"type\":\"integer\",\"minimum\":1}},"
    "\"required\":[\"orders\",\"page\",\"limit\"],"
    "\"additionalProperties\":false}", 0, NULL);
}

json_t *
schema_bank_orders_cancelled_response (void)
{
  return json_loads (
    "{\"$id\":\"ge://schema/bank.orders.cancelled.json\","
    "\"$schema\":\"https://json-schema.org/draft/2020-12/schema\","
    "\"type\":\"object\",\"properties\":{"
    "\"order_id\":{\"type\":\"integer\",\"minimum\":1},"
    "\"cancelled\":{\"type\":\"boolean\"}},"
    "\"required\":[\"order_id\",\"cancelled\"],"
    "\"additionalProperties\":false}", 0, NULL);
}


json_t *
schema_hardware_list (void)
{
  json_t *root = json_object ();
  json_object_set_new (root, "$id",
		       json_string ("ge://schema/hardware.list.json"));
  json_object_set_new (root, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", json_object ());
  json_object_set_new (root, "required", json_array ());
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}


json_t *
schema_hardware_buy (void)
{
  json_t *data_properties = json_object ();


  json_t *code_prop = json_object ();
  json_object_set_new (code_prop, "type", json_string ("string"));
  json_object_set_new (data_properties, "code", code_prop);


  json_t *qty_prop = json_object ();


  json_object_set_new (qty_prop, "type", json_string ("integer"));
  json_object_set_new (qty_prop, "minimum", json_integer (1));
  json_object_set_new (data_properties, "quantity", qty_prop);


  json_t *idem_prop = json_object ();


  json_object_set_new (idem_prop, "type", json_string ("string"));
  json_object_set_new (data_properties, "idempotency_key", idem_prop);


  json_t *data_required = json_array ();


  json_array_append_new (data_required, json_string ("code"));
  json_array_append_new (data_required, json_string ("quantity"));


  json_t *data_schema = json_object ();


  json_object_set_new (data_schema, "$id",
		       json_string ("ge://schema/hardware.buy.json"));
  json_object_set_new (data_schema, "$schema",
		       json_string
		       ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (data_schema, "type", json_string ("object"));
  json_object_set_new (data_schema, "properties", data_properties);
  json_object_set_new (data_schema, "required", data_required);
  json_object_set_new (data_schema, "additionalProperties", json_boolean (0));
  return data_schema;
}

static json_t *
ferengi_deal_payload_schema (const char *id)
{
  json_t *root = json_object ();
  json_t *properties = json_object ();
  const char *integer_fields[] = {"deal_id", "trader_id", "quantity",
                                  "unit_price", "reputation"};
  const char *string_fields[] = {"trader_code", "display_name", "commodity",
                                 "side", "status", "expires_at"};
  for (size_t i = 0; i < sizeof integer_fields / sizeof integer_fields[0]; ++i)
    {
      json_t *field = json_object ();
      json_object_set_new (field, "type", json_string ("integer"));
      json_object_set_new (properties, integer_fields[i], field);
    }
  for (size_t i = 0; i < sizeof string_fields / sizeof string_fields[0]; ++i)
    {
      json_t *field = json_object ();
      json_object_set_new (field, "type", json_string ("string"));
      json_object_set_new (properties, string_fields[i], field);
    }
  json_t *required = json_array ();
  const char *fields[] = {"deal_id", "trader_id", "trader_code", "display_name",
                          "commodity", "side", "quantity", "unit_price",
                          "status", "expires_at", "reputation"};
  for (size_t i = 0; i < sizeof fields / sizeof fields[0]; ++i)
    json_array_append_new (required, json_string (fields[i]));
  json_object_set_new (root, "$id", json_string (id));
  json_object_set_new (root, "$schema", json_string ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", properties);
  json_object_set_new (root, "required", required);
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}

json_t *
schema_ferengi_deal_response (void)
{
  return ferengi_deal_payload_schema ("ge://schema/ferengi.deal.response.json");
}

json_t *
schema_ferengi_offer_event (void)
{
  return ferengi_deal_payload_schema ("ge://schema/ferengi.trader.offer_v1.json");
}

static json_t *
ferengi_offer_list_item_schema (void)
{
  json_t *item = json_object ();
  json_t *properties = json_object ();
  const char *integer_fields[] = {"deal_id", "trader_id", "quantity",
                                  "unit_price", "trader_sector_id"};
  const char *string_fields[] = {"trader_code", "display_name", "commodity",
                                 "side", "status", "expires_at"};
  for (size_t i = 0; i < sizeof integer_fields / sizeof integer_fields[0]; ++i)
    {
      json_t *field = json_object ();
      json_object_set_new (field, "type", json_string ("integer"));
      json_object_set_new (properties, integer_fields[i], field);
    }
  for (size_t i = 0; i < sizeof string_fields / sizeof string_fields[0]; ++i)
    {
      json_t *field = json_object ();
      json_object_set_new (field, "type", json_string ("string"));
      json_object_set_new (properties, string_fields[i], field);
    }
  json_object_set_new (item, "type", json_string ("object"));
  json_object_set_new (item, "properties", properties);
  json_object_set_new (item, "additionalProperties", json_boolean (0));
  return item;
}

json_t *
schema_ferengi_traders_response (void)
{
  json_t *root = json_object ();
  json_t *properties = json_object ();
  json_t *sector = json_object ();
  json_object_set_new (sector, "type", json_string ("integer"));
  json_object_set_new (properties, "sector_id", sector);

  json_t *trader = json_object ();
  json_object_set_new (trader, "type", json_string ("object"));
  json_t *trader_props = json_object ();
  const char *trader_ints[] = {"trader_id", "faction_reputation", "reputation",
                               "ship_id", "sector_id", "visit_number"};
  const char *trader_strings[] = {"trader_code", "display_name"};
  for (size_t i = 0; i < sizeof trader_ints / sizeof trader_ints[0]; ++i)
    {
      json_t *field = json_object ();
      json_object_set_new (field, "type", json_string ("integer"));
      json_object_set_new (trader_props, trader_ints[i], field);
    }
  for (size_t i = 0; i < sizeof trader_strings / sizeof trader_strings[0]; ++i)
    {
      json_t *field = json_object ();
      json_object_set_new (field, "type", json_string ("string"));
      json_object_set_new (trader_props, trader_strings[i], field);
    }
  json_t *offers = json_object ();
  json_object_set_new (offers, "type", json_string ("array"));
  json_object_set_new (offers, "items", ferengi_offer_list_item_schema ());
  json_object_set_new (trader_props, "offers", offers);
  json_object_set_new (trader, "properties", trader_props);
  json_t *traders = json_object ();
  json_object_set_new (traders, "type", json_string ("array"));
  json_object_set_new (traders, "items", trader);
  json_object_set_new (properties, "traders", traders);

  json_t *open_offers = json_object ();
  json_object_set_new (open_offers, "type", json_string ("array"));
  json_object_set_new (open_offers, "items", ferengi_offer_list_item_schema ());
  json_object_set_new (properties, "offers", open_offers);
  json_t *required = json_array ();
  json_array_append_new (required, json_string ("sector_id"));
  json_array_append_new (required, json_string ("traders"));
  json_array_append_new (required, json_string ("offers"));
  json_object_set_new (root, "$id", json_string ("ge://schema/ferengi.traders.response.json"));
  json_object_set_new (root, "$schema", json_string ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (root, "type", json_string ("object"));
  json_object_set_new (root, "properties", properties);
  json_object_set_new (root, "required", required);
  json_object_set_new (root, "additionalProperties", json_boolean (0));
  return root;
}
