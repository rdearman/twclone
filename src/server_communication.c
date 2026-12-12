#include "db/repo/repo_communication.h"
/* src/server_communication.c */
#include <jansson.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <stdlib.h>
#include <stdio.h>
#include <errno.h>
#include <inttypes.h>
#include <stdint.h>
#include <ctype.h>

/* local includes */
#include "server_communication.h"
#include "server_envelope.h"
#include "server_players.h"
#include "errors.h"
#include "config.h"
#include "game_db.h"
#include "server_cmds.h"
#include "db/repo/repo_database.h"
#include "server_loop.h"
#include "repo_player_settings.h"
#include "server_log.h"
#include "repo_cmd.h"
#include "db/db_api.h"
#include "db/sql_driver.h"


enum
{ MAX_SUBSCRIPTIONS_PER_PLAYER = 64 };


static int
matches_pattern (const char *topic, const char *pattern)
{
  const char *star = strchr (pattern, '*');
  if (!star)
    {
      return strcasecmp (topic, pattern) == 0;	/* exact */
    }
  /* suffix wildcard: "prefix.*" */
  size_t plen = (size_t) (star - pattern);


  return strncmp (topic, pattern, plen) == 0;
}


/* ---- topic validation ----
   Accept either exact catalogue items or simple suffix wildcard "prefix.*".
   Adjust ALLOWED list as you add more feeds. */
static const char *ALLOWED_TOPICS[] = {
  "system.notice",
  "system.events",
  "broadcast.global",
  "sector.*",
  "corp.*",
  "player.*",
  "chat.global",
  "corp.mail",
  "corp.log",
  "iss.move",
  "iss.warp",
  "npc.*",
  "nav.*",
  "chat.*",
  "engine.tick",
  "sector.notice",
  NULL
};


static int
is_allowed_topic (const char *t)
{
  static const char *const allowed[] = {
    "system.notice",
    "sector.*",
    "sector.player_entered",
    "npc.*",
    "chat.sector",
    "chat.global",
    "combat.*",
    "trade.*",
    "iss.move",
    "iss.warp",
    "engine.tick",
    "sector.notice",
    NULL
  };
  if (!t)
    {
      return 0;
    }
  for (int i = 0; allowed[i]; ++i)
    {
      if (matches_pattern (t, allowed[i]))
	{
	  return 1;
	}
    }
  return 0;
}


extern void attach_rate_limit_meta (json_t * env, client_ctx_t * ctx);
extern void rl_tick (client_ctx_t * ctx);
extern void send_all_json (int fd, json_t * obj);

typedef struct sub_node
{
  char *topic;
  struct sub_node *next;
} sub_node_t;
typedef struct sub_map
{
  client_ctx_t *ctx;
  sub_node_t *head;
  struct sub_map *next;
} sub_map_t;
static sub_map_t *g_submaps = NULL;

struct live_notice_ctx
{
  json_t *data;
};

static int
deliver_live_notice (int player_id, void *arg)
{
  struct live_notice_ctx *notice = (struct live_notice_ctx *) arg;
  if (!notice || player_id <= 0)
    return 0;

  pthread_mutex_lock (&g_clients_mu);
  for (client_node_t *node = g_clients; node; node = node->next)
    {
      client_ctx_t *ctx = node->ctx;
      if (!ctx || ctx->player_id != player_id || ctx->fd < 0)
        continue;

      json_t *env = json_object ();
      json_t *meta = json_object ();
      if (!env || !meta)
        {
          if (env) json_decref (env);
          if (meta) json_decref (meta);
          continue;
        }
      json_object_set_new (env, "status", json_string ("ok"));
      json_object_set_new (env, "type", json_string ("system.notice_v1"));
      json_object_set (env, "data", notice->data);
      json_object_set_new (meta, "topic", json_string ("system.notice"));
      json_object_set_new (meta, "mandatory", json_true ());
      json_object_set_new (meta, "persistent", json_true ());
      json_object_set_new (env, "meta", meta);
      attach_rate_limit_meta (env, ctx);
      rl_tick (ctx);
      send_all_json (ctx->fd, env);
      json_decref (env);
    }
  pthread_mutex_unlock (&g_clients_mu);
  return 0;
}


static void
broadcast_system_notice (int notice_id,
			 const char *title,
			 const char *body,
			 const char *severity,
			 time_t created_at, time_t expires_at)
{
  json_t *data = json_object ();
  if (!data || !json_is_object (data))
    return;
  json_object_set_new (data, "id", json_integer (notice_id));
  json_object_set_new (data, "title", json_string (title ? title : ""));
  json_object_set_new (data, "body", json_string (body ? body : ""));
  json_object_set_new (data, "severity",
		       json_string (severity ? severity : "info"));
  json_object_set_new (data, "created_at", json_integer ((int) created_at));
  json_object_set_new (data, "expires_at", json_integer ((int) expires_at));
  struct live_notice_ctx notice = {.data = data};
  db_t *db = game_db_get_handle ();
  if (!db || db_for_each_subscriber (db, "system.notice",
                                    deliver_live_notice, &notice) != 0)
    LOGE ("could not enumerate system.notice subscribers for live delivery");
  json_decref (data);
}


static int
cmd_sys_notice_create_impl (client_ctx_t *ctx, json_t *root, int *created_out)
{
  if (created_out)
    *created_out = 0;
  /* SEC-009: fail closed. An unauthenticated or non-SysOp caller must never
     reach notice creation, regardless of any upstream dispatch gate. */
  if (ctx->player_id <= 0
      || auth_player_get_type (ctx->player_id) != PLAYER_TYPE_SYSOP)
    {
      send_response_refused_steal (ctx,
				   root,
				   ERR_PERMISSION_DENIED,
				   "Permission denied", NULL);
      return 0;
    }
  json_t *data = json_object_get (root, "data");
  const char *title = json_string_value (json_object_get (data, "title"));
  const char *body = json_string_value (json_object_get (data, "body"));
  const char *sev = json_string_value (json_object_get (data, "severity"));
  json_t *exp = json_object_get (data, "expires_at");


  if (!title || !body)
    {
      send_response_error (ctx,
			   root,
			   ERR_BAD_REQUEST, "title and body are required");
      return 0;
    }
  if (!sev
      || (strcasecmp (sev, "info") && strcasecmp (sev, "warn")
	  && strcasecmp (sev, "error")))
    {
      sev = "info";
    }

  db_t *db = game_db_get_handle ();


  if (!db)
    {
      send_response_error (ctx, root, ERR_SERVER_ERROR, "db error");
      return 0;
    }

  int64_t notice_id = 0;
  time_t now = time (NULL);
  int64_t expires_at = (exp
			&& json_is_integer (exp)) ? json_integer_value (exp) :
    0;

  if (repo_comm_create_system_notice
      (db, (int64_t) now, title, body, sev, expires_at, &notice_id) != 0)
    {
      send_response_error (ctx, root, ERR_SERVER_ERROR, "db error");
      return 0;
    }

  /* Immediate push to online users */
  broadcast_system_notice ((int) notice_id, title, body, sev, now,
			   now + (24 * 60 * 60));

  /* Build reply */
  json_t *resp = json_object ();


  json_object_set_new (resp, "id", json_integer (notice_id));
  json_object_set_new (resp, "title", json_string (title));
  json_object_set_new (resp, "body", json_string (body));
  json_object_set_new (resp, "severity", json_string (sev));

  if (exp && json_is_integer (exp))
    {
      json_object_set (resp, "expires_at", exp);
    }
  send_response_ok_take (ctx, root, "announce.created", &resp);
  if (created_out)
    *created_out = 1;
  return 0;
}

int
cmd_sys_notice_create (client_ctx_t *ctx, json_t *root)
{
  return cmd_sys_notice_create_impl (ctx, root, NULL);
}

int
cmd_sys_notice_create_audited (client_ctx_t *ctx, json_t *root,
                               int *created_out)
{
  return cmd_sys_notice_create_impl (ctx, root, created_out);
}


int
cmd_notice_list (client_ctx_t *ctx, json_t *root)
{
  json_t *data = json_object_get (root, "data");
  int include_expired =
    json_is_true (json_object_get (data, "include_expired"));
  int limit = 100;
  char cursor_ts_buf[128] = { 0 };
  const char *cursor_ts = NULL;
  int64_t cursor_id = 0;
  if (data)
    {
      json_t *jlim = json_object_get (data, "limit");
      json_t *jcursor = json_object_get (data, "cursor");


      if (jlim && json_is_integer (jlim))
	{
	  limit = (int) json_integer_value (jlim);
	}

      if (jcursor && !json_is_null (jcursor))
        {
          const char *cursor = json_is_string (jcursor) ? json_string_value (jcursor) : NULL;
          if (!cursor || !cursor[0] || strlen (cursor) >= 128)
            {
              send_response_error (ctx, root, ERR_BAD_REQUEST, "invalid cursor");
              return 0;
            }
          snprintf (cursor_ts_buf, sizeof (cursor_ts_buf), "%s", cursor);
          char *sep = strchr (cursor_ts_buf, '_');
          if (!sep || sep == cursor_ts_buf || !sep[1])
            {
              send_response_error (ctx, root, ERR_BAD_REQUEST, "invalid cursor");
              return 0;
            }
          *sep++ = '\0';
          cursor_ts = cursor_ts_buf;
          char *end_id = NULL;
          errno = 0;
          cursor_id = strtoll (sep, &end_id, 10);
          if (errno == ERANGE || strlen (cursor_ts_buf) < 19 || !end_id || *end_id
              || cursor_id <= 0)
            {
              cursor_ts = NULL;
              send_response_error (ctx, root, ERR_BAD_REQUEST, "invalid cursor");
              return 0;
            }
        }
    }

  if (limit < 1 || limit > 100)
    limit = 100;

  db_t *db = game_db_get_handle ();


  if (!db)
    {
      send_response_error (ctx, root, ERR_SERVER_ERROR, "db error");
      return 0;
    }

  db_res_t *res = NULL;
  db_error_t err;
  json_t *items = NULL;
  json_t *resp = NULL;
  int rc = 0;

  const char *now_expr = sql_now_timestamptz (db);
  if (!now_expr)
    {
      send_response_error (ctx, root, ERR_SERVER_ERROR, "db error");
      return 0;
    }

  if ((res =
       repo_comm_list_notices (db, now_expr, ctx->player_id,
			       include_expired ? 1 : 0, limit + 1,
			       cursor_ts, cursor_id, &err)) == NULL)
    {
      send_response_error (ctx, root, ERR_SERVER_ERROR, "db error");
      rc = 0;
      goto cleanup;
    }

  items = json_array ();


  int count = 0;
  char last_created[128] = { 0 };
  int last_id = 0;
  int has_more = 0;
  while (db_res_step (res, &err))
    {
      int id = db_res_col_i32 (res, 0, &err);
      const char *t = db_res_col_text (res, 1, &err);
      const char *b = db_res_col_text (res, 2, &err);
      const char *sv = db_res_col_text (res, 3, &err);
      const char *created_text = db_res_col_text (res, 4, &err);
      const char *expires = db_res_col_is_null (res, 5) ? NULL :
	db_res_col_text (res, 5, &err);
      const char *seen_at = db_res_col_is_null (res, 6) ? NULL :
	db_res_col_text (res, 6, &err);
      const char *scope = db_res_col_text (res, 7, &err);
      int sector_id = db_res_col_is_null (res, 8) ? 0 :
	db_res_col_i32 (res, 8, &err);
      const char *meta_text = db_res_col_is_null (res, 9) ? NULL :
	db_res_col_text (res, 9, &err);

      if (count == limit)
	{
	  has_more = 1;
	  break;
	}

      json_t *row = json_object ();


      json_object_set_new (row, "id", json_integer (id));
      json_object_set_new (row, "title", json_string (t ? t : ""));
      json_object_set_new (row, "body", json_string (b ? b : ""));
      json_object_set_new (row, "severity", json_string (sv ? sv : "info"));
      json_object_set_new (row, "scope",
			   json_string (scope ? scope : "global"));
      if (sector_id > 0)
	json_object_set_new (row, "sector_id", json_integer (sector_id));
      if (meta_text)
	{
	  json_error_t meta_error;
	  json_t *meta = json_loads (meta_text, 0, &meta_error);
	  if (meta)
	    json_object_set_new (row, "meta", meta);
	}
      json_object_set_new (row, "created_at",
			   json_string (created_text ? created_text : ""));


      if (expires)
	{
	  json_object_set_new (row, "expires_at", json_string (expires));
	}


      if (seen_at)
	{
	  json_object_set_new (row, "seen_at", json_string (seen_at));
	}
      json_array_append_new (items, row);
      count++;
      if (created_text)
	snprintf (last_created, sizeof (last_created), "%s", created_text);
      last_id = id;
    }

  resp = json_object ();
  json_object_set_new (resp, "items", items);
  items = NULL;
  if (has_more && last_created[0] && last_id > 0)
    {
      char next_cursor[192];
      snprintf (next_cursor, sizeof (next_cursor), "%s_%d",
		last_created, last_id);
      json_object_set_new (resp, "next_cursor", json_string (next_cursor));
    }
  else
    json_object_set_new (resp, "next_cursor", json_null ());
  send_response_ok_take (ctx, root, "notice.list_v1", &resp);
  resp = NULL;
  rc = 0;

cleanup:
  if (res)
    db_res_finalize (res);
  if (items)
    json_decref (items);
  if (resp)
    json_decref (resp);
  return rc;
}


int
cmd_notice_ack (client_ctx_t *ctx, json_t *root)
{
  json_t *data = json_object_get (root, "data");
  json_t *j_id = json_object_get (data, "notice_id");
  if (!j_id)
    j_id = json_object_get (data, "id");
  int id = (int) json_integer_value (j_id);
  if (id <= 0)
    {
      send_response_error (ctx, root, ERR_BAD_REQUEST, "id required");
      return 0;
    }

  db_t *db = game_db_get_handle ();


  if (!db)
    {
      send_response_error (ctx, root, ERR_SERVER_ERROR, "db error");
      return 0;
    }

  time_t now = time (NULL);

  if (repo_comm_mark_notice_seen (db, id, ctx->player_id, (int64_t) now) != 0)
    {
      send_response_error (ctx, root, ERR_SERVER_ERROR, "db error");
      return 0;
    }

  /* Optional: return the updated row */
  json_t *resp = json_object ();


  json_object_set_new (resp, "id", json_integer (id));
  json_object_set_new (resp, "seen_at", json_integer (now));

  send_response_ok_take (ctx, root, "notice.acknowledged", &resp);
  return 0;
}


static int
is_ascii_printable (const char *s)
{
  if (!s)
    {
      return 0;
    }
  for (const unsigned char *p = (const unsigned char *)s; *p; ++p)
    {
      if (*p < 0x20 || *p > 0x7E)
	{
	  return 0;
	}
    }
  return 1;
}


static int
len_leq (const char *s, size_t m)
{
  return s && strlen (s) <= m;
}


struct bc_ctx
{
  const char *event_type;
  const char *topic;
  json_t *data;
  int deliveries;
};


static int
bc_cb (int player_id, void *arg)
{
  struct bc_ctx *bc = (struct bc_ctx *) arg;
  if (server_deliver_to_player_topic (player_id, bc->topic,
                                      bc->event_type, bc->data) == 0)
    {
      bc->deliveries++;
    }
  return 0;			// continue
}


int
server_broadcast_event (const char *type, json_t *data)
{
  if (!type || !data)
    {
      return -1;
    }
  db_t *db = game_db_get_handle ();


  if (!db)
    {
      return -1;
    }
  struct bc_ctx bc = {.event_type = type,.topic = type,.data = data,
                      .deliveries = 0 };
  int rc = db_for_each_subscriber (db, type, bc_cb, &bc);


  return (rc == 0) ? bc.deliveries : rc;
}


int
server_broadcast_to_sector (int sid, const char *name, json_t *payload)
{
  if (!name || !payload || sid <= 0)
    {
      return -1;
    }
  // Create a copy of the payload for each recipient as comm_publish_sector_event consumes the reference
  json_t *payload_copy = json_deep_copy (payload);


  if (!payload_copy)
    {
      LOGE
	("server_broadcast_to_sector: Failed to deep copy payload for sector %d.",
	 sid);
      return -1;
    }
  // This function acts as a wrapper to comm_publish_sector_event, ensuring sector-specific filtering
  comm_publish_sector_event (sid, name, payload_copy);
  return 0;			// Success
}


void
comm_broadcast_message (comm_scope_t scope,
			long long id, const char *msg, json_t *extra)
{
  if (!msg || !*msg)
    {
      if (extra)
	{
	  json_decref (extra);
	}
      return;
    }
  char topic[64] = { 0 };


  switch (scope)
    {
    case COMM_SCOPE_GLOBAL:
      snprintf (topic, sizeof (topic), "broadcast.global");
      break;
    case COMM_SCOPE_SECTOR:
      snprintf (topic, sizeof (topic), "sector.%lld", id);
      break;
    case COMM_SCOPE_CORP:
      snprintf (topic, sizeof (topic), "corp.%lld", id);
      break;
    case COMM_SCOPE_PLAYER:
      snprintf (topic, sizeof (topic), "player.%lld", id);
      break;
    default:
      if (extra)
	{
	  json_decref (extra);
	}
      return;
    }
  /* Prebuild common data object; clone per recipient if needed */
  json_t *base = json_object ();


  json_object_set_new (base, "message", json_string (msg));
  json_object_set_new (base, "scope",
		       json_string ((scope == COMM_SCOPE_GLOBAL) ? "global" :
				    (scope ==
				     COMM_SCOPE_SECTOR) ? "sector" :
				    (scope ==
				     COMM_SCOPE_CORP) ? "corp" : "player"));
  json_object_set_new (base, "scope_id", json_integer ((json_int_t) id));


  if (!base)
    {
      if (extra)
	{
	  json_decref (extra);
	}
      return;
    }
  if (extra)
    {
      /* merge: extra wins on key collisions */
      const char *k;
      json_t *v = NULL;
      void *it = json_object_iter (extra);


      while (it)
	{
	  k = json_object_iter_key (it);
	  v = json_object_iter_value (it);
	  json_object_set (base, k, v);
	  it = json_object_iter_next (extra, it);
	}
      json_decref (extra);
    }
  /* Fan-out to subscribers of the computed topic */
  for (sub_map_t * m = g_submaps; m; m = m->next)
    {
      int deliver = 0;


      for (sub_node_t * n = m->head; n; n = n->next)
	{
	  if (matches_pattern (topic, n->topic))
	    {
	      deliver = 1;
	      break;
	    }
	}
      if (!deliver)
	{
	  continue;
	}
      json_t *env = json_object ();


      if (!env)
	{
	  continue;
	}
      json_t *data = json_deep_copy (base);


      json_object_set_new (env, "status", json_string ("ok"));
      json_object_set_new (env, "type", json_string ("broadcast.message_v1"));
      json_object_set_new (env, "data", data);
      json_t *meta = json_object ();


      if (meta)
	{
	  json_object_set_new (meta, "topic", json_string (topic));
	  json_object_set_new (env, "meta", meta);
	}
      attach_rate_limit_meta (env, m->ctx);
      rl_tick (m->ctx);
      send_all_json (m->ctx->fd, env);
      json_decref (env);
    }
  json_decref (base);
}


void
comm_publish_sector_event (int sid, const char *name, json_t *data)
{
  if (sid <= 0 || !name || !*name)
    {
      if (data)
	{
	  json_decref (data);
	}
      return;
    }


  db_t *db = game_db_get_handle ();


  if (!db)
    {
      if (data)
	{
	  json_decref (data);
	}
      return;
    }


  /* Build concrete topic once (e.g., "sector.42") */
  char topic[64];


  snprintf (topic, sizeof (topic), "sector.%d", sid);


  struct bc_ctx bc = {.event_type = name,.topic = topic,.data = data,
    .deliveries = 0
  };


  /* Route by sector scope and event type. The repository de-duplicates players
   * subscribed through both an exact scope and an event/topic pattern. */
  db_for_each_scoped_subscriber (db, topic, name, bc_cb, &bc);


  json_decref (data);
}


void
push_unseen_notices_for_player (client_ctx_t *ctx, int pid)
{
  db_t *db = game_db_get_handle ();
  if (!db)
    {
      return;
    }
  json_t *arr = NULL;
  db_notice_list_unseen_for_player (db, pid, &arr);


  if (!arr)
    {
      return;
    }
  size_t i, n = json_array_size (arr);


  for (i = 0; i < n; i++)
    {
      json_t *it = json_array_get (arr, i);


      if (!it || !json_is_object (it))
	{
	  continue;
	}
      int id = (int) json_integer_value (json_object_get (it, "id"));
      const char *ttl = json_string_value (json_object_get (it, "title"));
      const char *bod = json_string_value (json_object_get (it, "body"));
      const char *sev = json_string_value (json_object_get (it, "severity"));
      int created =
	(int) json_integer_value (json_object_get (it, "created_at"));
      int expires =
	(int) json_integer_value (json_object_get (it, "expires_at"));
      /* Send a single envelope to this ctx only */
      json_t *env = json_object ();


      if (!env)
	{
	  continue;
	}
      json_object_set_new (env, "status", json_string ("ok"));
      json_object_set_new (env, "type", json_string ("system.notice_v1"));
      json_t *data = json_object ();


      json_object_set_new (data, "id", json_integer (id));
      json_object_set_new (data, "title", json_string (ttl ? ttl : ""));
      json_object_set_new (data, "body", json_string (bod ? bod : ""));
      json_object_set_new (data, "severity",
			   json_string (sev ? sev : "info"));
      json_object_set_new (data, "created_at", json_integer (created));
      json_object_set_new (data, "expires_at", json_integer (expires));


      if (data)
	{
	  json_object_set_new (env, "data", data);
	}
      json_t *meta = json_object ();


      if (meta)
	{
	  json_object_set_new (meta, "topic", json_string ("system.notice"));
	  json_object_set_new (meta, "mandatory", json_true ());
	  json_object_set_new (meta, "persistent", json_true ());
	  json_object_set_new (env, "meta", meta);
	}
      attach_rate_limit_meta (env, ctx);
      rl_tick (ctx);
      send_all_json (ctx->fd, env);
      json_decref (env);
    }
  json_decref (arr);
}


int
cmd_admin_notice_create (client_ctx_t *ctx, json_t *root)
{
  json_t *data = json_object_get (root, "data");
  if (!json_is_object (data))
    {
      send_response_error (ctx, root, REF_NOT_IN_SECTOR, "Bad request");
      return 1;
    }
  const char *title = json_string_value (json_object_get (data, "title"));
  const char *body = json_string_value (json_object_get (data, "body"));
  const char *sev = json_string_value (json_object_get (data, "severity"));
  int expires_at =
    (int) json_integer_value (json_object_get (data, "expires_at"));


  if (!title || !body)
    {
      send_response_error (ctx, root, REF_NOT_IN_SECTOR,
			   "Missing title/body");
      return 1;
    }
  db_t *db = game_db_get_handle ();


  if (!db)
    {
      send_response_error (ctx, root, ERR_PLANET_NOT_FOUND, "DB unavailable");
      return 1;
    }
  int id =
    db_notice_create (db, title, body, sev ? sev : "info",
		      (time_t) expires_at);


  if (id < 0)
    {
      send_response_error (ctx, root, ERR_PLANET_NOT_FOUND, "DB error");
      return 1;
    }
  /* Broadcast to all online sessions */
  time_t now = time (NULL);


  broadcast_system_notice (id, title, body, sev ? sev : "info", now,
			   (time_t) expires_at);
  json_t *ok = json_object ();


  json_object_set_new (ok, "notice_id", json_integer (id));


  send_response_ok_take (ctx, root, "admin.notice.created_v1", &ok);
  return 0;
}


int
cmd_notice_dismiss (client_ctx_t *ctx, json_t *root)
{
  if (ctx->player_id <= 0)
    {
      send_response_refused_steal (ctx,
				   root,
				   ERR_NOT_IMPLEMENTED,
				   "Auth required", NULL);
      return 1;
    }
  json_t *data = json_object_get (root, "data");


  if (!json_is_object (data))
    {
      send_response_error (ctx, root, REF_NOT_IN_SECTOR, "Bad request");
      return 1;
    }
  int notice_id =
    (int) json_integer_value (json_object_get (data, "notice_id"));


  if (notice_id <= 0)
    {
      send_response_error (ctx, root, REF_NOT_IN_SECTOR, "Missing notice_id");
      return 1;
    }
  db_t *db = game_db_get_handle ();


  if (!db)
    {
      send_response_error (ctx, root, ERR_PLANET_NOT_FOUND, "DB unavailable");
      return 1;
    }
  if (db_notice_mark_seen (db, notice_id, ctx->player_id) != 0)
    {
      send_response_error (ctx, root, ERR_PLANET_NOT_FOUND, "DB error");
      return 1;
    }
  json_t *ok = json_object ();


  json_object_set_new (ok, "notice_id", json_integer (notice_id));


  send_response_ok_take (ctx, root, "notice.dismissed_v1", &ok);
  return 0;
}


/* ---- shared helpers (module-local) ---- */
static inline int
require_auth (client_ctx_t *ctx, json_t *root)
{
  if (ctx->player_id > 0)
    {
      return 1;
    }
  send_response_refused_steal (ctx,
			       root,
			       ERR_SECTOR_NOT_FOUND,
			       "Not authenticated", NULL);
  return 0;
}


static inline int
niy (client_ctx_t *ctx, json_t *root, const char *which)
{
  char buf[256];
  snprintf (buf, sizeof (buf), "Not implemented: %s", which);
  send_response_error (ctx, root, ERR_NOT_IMPLEMENTED, buf);
  return 0;
}


int
cmd_chat_send (client_ctx_t *ctx, json_t *root)
{
  if (!require_auth (ctx, root))
    return 0;

  db_t *db = game_db_get_handle ();
  if (!db)
    return 0;

  json_t *data = json_object_get (root, "data");
  if (!data)
    {
      send_response_error (ctx, root, ERR_BAD_REQUEST, "Missing data");
      return 0;
    }

  const char *field;
  json_t *field_value;
  json_object_foreach (data, field, field_value)
    {
      (void) field_value;
      if (strcmp (field, "message") != 0
          && strcmp (field, "to_player") != 0
          && strcmp (field, "to_id") != 0)
        {
          send_response_error (ctx, root, ERR_INVALID_ARG,
                               "Unknown chat.send field");
          return 0;
        }
    }

  const char *to_player = json_string_value (json_object_get (data, "to_player"));
  json_t *to_id_value = json_object_get (data, "to_id");
  bool has_to_player = to_player && *to_player;
  bool has_to_id = json_is_integer (to_id_value) && json_integer_value (to_id_value) > 0;
  int to_id = has_to_id ? (int) json_integer_value (to_id_value) : 0;
  const char *message = json_string_value (json_object_get (data, "message"));

  if (!message || !*message || has_to_player == has_to_id)
    {
      send_response_error (ctx, root, ERR_INVALID_ARG,
                           "message and exactly one of to_player or to_id are required");
      return 0;
    }

  if (to_id <= 0 && to_player)
    {
      repo_comm_get_player_id_by_name (db, to_player, &to_id);
    }

  if (to_id <= 0)
    {
      send_response_error (ctx, root, 1900, "Recipient not found");
      return 0;
    }

  int64_t chat_id = 0;
  int rc = repo_comm_insert_chat (db, ctx->player_id, to_id, 0, message, &chat_id);
  if (rc != 0)
    {
      LOGE ("cmd_chat_send: Failed to save chat: rc=%d", rc);
      send_response_error (ctx, root, ERR_SERVER_ERROR, "Failed to save chat");
      return 0;
    }

  /* Deliver to recipient if online */
  json_t *evt = json_object ();
  json_object_set_new (evt, "chat_id", json_integer (chat_id));
  json_object_set_new (evt, "sender_id", json_integer (ctx->player_id));
  json_object_set_new (evt, "message", json_string (message));
  server_deliver_to_player (to_id, "chat.private_v1", evt);
  json_decref (evt);

  send_response_ok_take (ctx, root, "chat.sent", NULL);
  return 0;
}


int
cmd_chat_broadcast (client_ctx_t *ctx, json_t *root)
{
  if (!require_auth (ctx, root))
    return 0;

  db_t *db = game_db_get_handle ();
  if (!db)
    return 0;

  json_t *data = json_object_get (root, "data");
  if (!data)
    {
      send_response_error (ctx, root, ERR_BAD_REQUEST, "Missing data");
      return 0;
    }

  const char *message = json_string_value (json_object_get (data, "message"));
  if (!message || !*message)
    {
      send_response_error (ctx, root, ERR_INVALID_ARG, "Message required");
      return 0;
    }

  int64_t chat_id = 0;
  int rc = repo_comm_insert_chat (db, ctx->player_id, 0, 0, message, &chat_id);
  if (rc != 0)
    {
      LOGE ("cmd_chat_broadcast: Failed to save chat: rc=%d", rc);
      send_response_error (ctx, root, ERR_SERVER_ERROR, "Failed to save chat");
      return 0;
    }

  /* Broadcast to online users */
  json_t *extra = json_object ();
  json_object_set_new (extra, "chat_id", json_integer (chat_id));
  json_object_set_new (extra, "sender_id", json_integer (ctx->player_id));
  comm_broadcast_message (COMM_SCOPE_GLOBAL, 0, message, extra);

  send_response_ok_take (ctx, root, "chat.broadcast_v1", NULL);
  return 0;
}


int
cmd_chat_history (client_ctx_t *ctx, json_t *root)
{
  if (!require_auth (ctx, root))
    return 0;

  db_t *db = game_db_get_handle ();
  if (!db)
    return 0;

  json_t *data = json_object_get (root, "data");
  int limit = 50;
  if (data)
    {
      json_t *jlim = json_object_get (data, "limit");
      if (jlim && json_is_integer (jlim))
	limit = (int) json_integer_value (jlim);
    }

  db_res_t *res = NULL;
  db_error_t err;
  if ((res =
       repo_comm_list_chat (db, ctx->player_id, ctx->sector_id, limit,
			    &err)) == NULL)
    {
      send_response_error (ctx, root, ERR_SERVER_ERROR, "db error");
      return 0;
    }

  json_t *items = json_array ();
  while (db_res_step (res, &err))
    {
      json_t *row = json_object ();
      json_object_set_new (row, "id", json_integer (db_res_col_i32 (res, 0, &err)));
      json_object_set_new (row, "sender_id", json_integer (db_res_col_i32 (res, 1, &err)));
      json_object_set_new (row, "sender_name", json_string (db_res_col_text (res, 2, &err)));
      if (!db_res_col_is_null (res, 3))
	{
	  json_object_set_new (row, "recipient_id", json_integer (db_res_col_i32 (res, 3, &err)));
	  json_object_set_new (row, "recipient_name", json_string (db_res_col_text (res, 4, &err)));
	}
      if (!db_res_col_is_null (res, 5))
	{
	  json_object_set_new (row, "sector_id", json_integer (db_res_col_i32 (res, 5, &err)));
	}
      json_object_set_new (row, "message", json_string (db_res_col_text (res, 6, &err)));
      json_object_set_new (row, "sent_at", json_string (db_res_col_text (res, 7, &err)));
      json_array_append_new (items, row);
    }
  db_res_finalize (res);

  json_t *resp = json_object ();
  json_object_set_new (resp, "messages", items);
  send_response_ok_take (ctx, root, "chat.history_v1", &resp);
  return 0;
}


int
cmd_mail_send (client_ctx_t *ctx, json_t *root)
{
  if (!require_auth (ctx, root))
    {
      return 0;
    }
  db_t *db = game_db_get_handle ();


  if (!db)
    {
      send_response_error (ctx, root, ERR_SERVER_ERROR, "db error");
      return 0;
    }
  json_t *data = json_object_get (root, "data");


  if (!data)
    {
      send_response_error (ctx,
			   root,
			   ERR_INVALID_SCHEMA, "Invalid request schema");
      return 0;
    }
  /* Parse inputs */
  const char *to_name = NULL, *subject = NULL, *body = NULL, *idem = NULL;
  int to_id = 0;
  json_t *j_to_id = json_object_get (data, "recipient_id");
  if (!j_to_id)
    {
      j_to_id = json_object_get (data, "to_id");
    }


  if (j_to_id && json_is_integer (j_to_id))
    {
      to_id = (int) json_integer_value (j_to_id);
    }
  json_t *j_to = json_object_get (data, "to");
  if (!j_to)
    j_to = json_object_get (data, "to_player_name");


  if (j_to && json_is_string (j_to))
    {
      to_name = json_string_value (j_to);
    }
  json_t *j_subject = json_object_get (data, "subject");


  if (j_subject && json_is_string (j_subject))
    {
      subject = json_string_value (j_subject);
    }
  json_t *j_body = json_object_get (data, "body");


  if (j_body && json_is_string (j_body))
    {
      body = json_string_value (j_body);
    }
  json_t *j_idem = json_object_get (data, "idempotency_key");


  if (j_idem && json_is_string (j_idem))
    {
      idem = json_string_value (j_idem);
    }
  /* Basic validation */
  if ((!to_name && to_id <= 0) || !body)
    {
      send_response_error (ctx,
			   root,
			   ERR_MISSING_FIELD,
			   "Missing required field: to/to_id and body");
      return 0;
    }
  /* Resolve recipient by name if needed */


  if (to_id <= 0 && to_name)
    {
      if (repo_comm_get_player_id_by_name (db, to_name, &to_id) != 0
	  || to_id <= 0)
	{
	  send_response_error (ctx, root, 1900, "Recipient not found");
	  return 0;
	}
    }
  /* Check if recipient has blocked the sender */
  {
    int blocked = 0;
    if (repo_comm_check_player_blocked (db, to_id, ctx->player_id, &blocked)
	!= 0)
      {
	blocked = 0;
      }
    if (blocked)
      {
	send_response_error (ctx,
			     root,
			     ERR_HARDWARE_NOT_AVAILABLE, "Muted or blocked");
	return 0;
      }
  }
  /* Idempotency */
  int64_t mail_id = 0;


  if (idem && *idem)
    {
      repo_comm_get_mail_id_by_idem (db, idem, to_id, &mail_id);
    }
  /* Insert if not already present */
  if (mail_id == 0)
    {
      if (repo_comm_insert_mail
	  (db, ctx->player_id, to_id, subject, body, idem, &mail_id) != 0)
	{
	  /* Re-check idempotency in case of race */
	  if (idem && *idem)
	    {
	      repo_comm_get_mail_id_by_idem (db, idem, to_id, &mail_id);
	    }
	  if (mail_id == 0)
	    {
	      send_response_error (ctx, root, ERR_SERVER_ERROR, "db error");
	      return 0;
	    }
	}
    }
  /* Respond */
  json_t *resp = json_object ();


  json_object_set_new (resp, "id", json_integer (mail_id));
  send_response_ok_take (ctx, root, "mail.sent", &resp);
  return 0;
}


int
cmd_mail_inbox (client_ctx_t *ctx, json_t *root)
{
  db_t *db = game_db_get_handle ();
  if (!db)
    {
      send_response_error (ctx, root, ERR_SERVER_ERROR, "db error");
      return 0;
    }
  json_t *data = json_object_get (root, "data");
  int limit = 50;
  int after_id = 0;


  if (data)
    {
      json_t *jlim = json_object_get (data, "limit");


      if (jlim && json_is_integer (jlim))
	{
	  limit = (int) json_integer_value (jlim);
	}
      json_t *jaft = json_object_get (data, "after_id");


      if (jaft && json_is_integer (jaft))
	{
	  after_id = (int) json_integer_value (jaft);
	}
    }
  if (limit <= 0 || limit > 200)
    {
      limit = 50;
    }

  db_res_t *res = NULL;
  db_error_t err;

  if ((res =
       repo_comm_list_inbox (db, ctx->player_id, after_id, limit,
			     &err)) == NULL)
    {
      send_response_error (ctx, root, ERR_SERVER_ERROR, "db error");
      return 0;
    }

  json_t *items = json_array ();
  int last_id = 0;


  while (db_res_step (res, &err))
    {
      int id = db_res_col_i32 (res, 0, &err);
      int thread_id = db_res_col_is_null (res, 1) ? 0 : db_res_col_i32 (res,
									1,
									&err);
      int sender_id = db_res_col_i32 (res, 2, &err);
      const char *sender_name = db_res_col_text (res, 3, &err);
      const char *subject = db_res_col_text (res, 4, &err);
      const char *sent_at = db_res_col_text (res, 5, &err);
      const char *read_at = db_res_col_is_null (res,
						6) ? NULL :
	db_res_col_text (res,
			 6,
			 &err);

      json_t *row = json_object ();


      json_object_set_new (row, "id", json_integer (id));
      json_object_set_new (row, "thread_id", json_integer (thread_id));
      json_object_set_new (row, "sender_id", json_integer (sender_id));
      json_object_set_new (row, "sender_name",
			   json_string (sender_name ? sender_name : ""));
      json_object_set_new (row, "subject",
			   json_string (subject ? subject : ""));
      json_object_set_new (row, "sent_at",
			   json_string (sent_at ? sent_at : ""));


      if (read_at)
	{
	  json_object_set_new (row, "read_at", json_string (read_at));
	}
      json_array_append_new (items, row);
      last_id = id;
    }
  db_res_finalize (res);

  json_t *resp = json_object ();


  json_object_set_new (resp, "items", items);


  if (json_array_size (items) == (size_t) limit)
    {
      json_object_set_new (resp, "next_after_id", json_integer (last_id));
    }
  send_response_ok_take (ctx, root, "mail.inbox_v1", &resp);
  return 0;
}


int
cmd_mail_read (client_ctx_t *ctx, json_t *root)
{
  db_t *db = game_db_get_handle ();
  if (!db)
    {
      send_response_error (ctx, root, ERR_SERVER_ERROR, "db error");
      return 0;
    }
  json_t *data = json_object_get (root, "data");


  if (!data)
    {
      send_response_error (ctx,
			   root,
			   ERR_INVALID_SCHEMA, "Invalid request schema");
      return 0;
    }
  json_t *j_id = json_object_get (data, "mail_id");
  if (!j_id)
    j_id = json_object_get (data, "id");
  int id = (int) json_integer_value (j_id);


  if (id <= 0)
    {
      send_response_error (ctx,
			   root,
			   ERR_MISSING_FIELD, "Missing required field: id");
      return 0;
    }
  LOGI ("cmd_mail_read: reading mail id %d for player %d", id,
	ctx->player_id);
  /* Load and verify ownership */
  db_res_t *res = NULL;
  db_error_t err;

  if ((res =
       repo_comm_get_mail_details (db, id, ctx->player_id, &err)) == NULL)
    {
      LOGE ("cmd_mail_read: query failed: %s", err.message);
      send_response_error (ctx, root, ERR_SERVER_ERROR, "db error");
      return 0;
    }

  if (!db_res_step (res, &err))
    {
      LOGI ("cmd_mail_read: mail not found or not owner");
      db_res_finalize (res);
      send_response_error (ctx,
			   root,
			   1900, "Recipient not found or message not yours");
      return 0;
    }

  LOGI ("cmd_mail_read: mail found, processing...");
  int thread_id = db_res_col_is_null (res, 1) ? 0 : db_res_col_i32 (res, 1,
								    &err);
  int sender_id = db_res_col_i32 (res, 2, &err);
  const char *tmp_sender_name = db_res_col_text (res, 3, &err);
  const char *tmp_subject = db_res_col_text (res, 4, &err);
  const char *tmp_body = db_res_col_text (res, 5, &err);
  const char *tmp_sent_at = db_res_col_text (res, 6, &err);
  const char *tmp_read_at = db_res_col_is_null (res,
						7) ? NULL :
    db_res_col_text (res,
		     7,
		     &err);

  char *sender_name = strdup (tmp_sender_name ? tmp_sender_name : "");
  char *subject = strdup (tmp_subject ? tmp_subject : "");
  char *body = strdup (tmp_body ? tmp_body : "");
  char *sent_at = strdup (tmp_sent_at ? tmp_sent_at : "");
  char *read_at = tmp_read_at ? strdup (tmp_read_at) : NULL;


  db_res_finalize (res);

  /* Mark read if needed */
  if (!read_at)
    {
      repo_comm_mark_mail_read (db, id, (int64_t) time (NULL));
    }

  json_t *resp = json_object ();


  json_object_set_new (resp, "id", json_integer (id));
  json_object_set_new (resp, "thread_id", json_integer (thread_id));
  json_object_set_new (resp, "sender_id", json_integer (sender_id));
  json_object_set_new (resp, "sender_name", json_string (sender_name));
  json_object_set_new (resp, "subject", json_string (subject));
  json_object_set_new (resp, "body", json_string (body));
  json_object_set_new (resp, "sent_at", json_string (sent_at));


  if (read_at)
    {
      json_object_set_new (resp, "read_at", json_string (read_at));
    }
  else
    {
      /* echo now-ish for UX; server truth is in DB */
      time_t now = time (NULL);
      char iso[32];


      strftime (iso, sizeof iso, "%Y-%m-%dT%H:%M:%SZ", gmtime (&now));
      json_object_set_new (resp, "read_at", json_string (iso));
    }
  send_response_ok_take (ctx, root, "mail.read_v1", &resp);

  free (sender_name);
  free (subject);
  free (body);
  free (sent_at);
  if (read_at)
    {
      free (read_at);
    }
  return 0;
}


int
cmd_mail_delete (client_ctx_t *ctx, json_t *root)
{
  db_t *db = game_db_get_handle ();
  if (!db)
    {
      send_response_error (ctx, root, ERR_SERVER_ERROR, "db error");
      return 0;
    }
  json_t *data = json_object_get (root, "data");
  json_t *ids = data ? json_object_get (data, "ids") : NULL;
  json_t *single_id = data ? json_object_get (data, "mail_id") : NULL;


  if ((!ids || !json_is_array (ids))
      && (!single_id || !json_is_integer (single_id)))
    {
      send_response_error (ctx,
			   root,
			   ERR_INVALID_SCHEMA,
			   "Invalid request schema: ids[] required");
      return 0;
    }
  /* Build a parameterised IN (...) safely (<= 200 ids) */
  size_t n = json_is_array (ids) ? json_array_size (ids) : 1;


  if (n == 0)
    {
      json_t *res = json_object ();


      json_object_set_new (res, "count", json_integer (0));
      send_response_ok_take (ctx, root, "mail.deleted", &res);
      return 0;
    }
  if (n > 200)
    {
      send_response_error (ctx,
			   root,
			   ERR_TOO_MANY_BULK_ITEMS, "Too many bulk items");
      return 0;
    }

  int *id_array = malloc (n * sizeof (int));
  if (!id_array)
    {
      send_response_error (ctx, root, ERR_SERVER_ERROR, "out of memory");
      return 0;
    }

  for (size_t i = 0; i < n; i++)
    {
      id_array[i] = (int) json_integer_value (json_is_array (ids) ?
							       json_array_get (ids, i) :
							       single_id);
    }

  int64_t rows_affected = 0;

  if (repo_comm_delete_mail_bulk
      (db, ctx->player_id, id_array, (int) n, &rows_affected) != 0)
    {
      free (id_array);
      send_response_error (ctx, root, ERR_SERVER_ERROR, "db error");
      return 0;
    }
  free (id_array);

  json_t *resp = json_object ();


  json_object_set_new (resp, "count", json_integer (rows_affected));
  send_response_ok_take (ctx, root, "mail.deleted", &resp);
  return 0;
}


void
comm_clear_subscriptions (client_ctx_t *ctx)
{
  sub_map_t **pp = &g_submaps;
  for (; *pp; pp = &(*pp)->next)
    {
      if ((*pp)->ctx == ctx)
	{
	  sub_map_t *dead = *pp;


	  *pp = dead->next;
	  sub_node_t *n = dead->head;


	  while (n)
	    {
	      sub_node_t *next = n->next;


	      free (n->topic);
	      free (n);
	      n = next;
	    }
	  free (dead);
	  return;
	}
    }
}

static int
parse_event_cursor (const char *cursor, char stream_id[37], int64_t *sequence)
{
  if (!cursor || strncmp (cursor, "v1.", 3) != 0
      || strlen (cursor) < 41 || cursor[39] != '.')
    return -1;
  for (int i = 0; i < 36; ++i)
    {
      const char c = cursor[i + 3];
      if (i == 8 || i == 13 || i == 18 || i == 23)
        {
          if (c != '-') return -1;
        }
      else if (!isxdigit ((unsigned char)c))
        return -1;
      stream_id[i] = c;
    }
  stream_id[36] = '\0';
  const char *digits = cursor + 40;
  if (!*digits)
    return -1;
  for (const char *p = digits; *p; ++p)
    if (!isdigit ((unsigned char)*p)) return -1;
  errno = 0;
  char *end = NULL;
  long long parsed = strtoll (digits, &end, 10);
  if (errno == ERANGE || !end || *end || parsed < 0)
    return -1;
  *sequence = (int64_t) parsed;
  return 0;
}

static void
send_event_cursor_error (client_ctx_t *ctx, json_t *root, const char *message)
{
  json_t *details = json_object ();
  if (!details)
    {
      send_response_error (ctx, root, ERR_CURSOR_INVALID, message);
      return;
    }
  json_object_set_new (details, "resync_required", json_true ());
  send_response_error_data (ctx, root, ERR_CURSOR_INVALID, message, details);
  json_decref (details);
}

int
cmd_events_resume (client_ctx_t *ctx, json_t *root)
{
  if (!ctx || ctx->player_id <= 0)
    {
      send_response_error (ctx, root, ERR_NOT_AUTHENTICATED,
                           "authentication required");
      return 0;
  }
  json_t *data = json_object_get (root, "data");
  if (data && !json_is_object (data) && !json_is_null (data))
    {
      send_response_error (ctx, root, ERR_INVALID_SCHEMA,
                           "data must be an object");
      return 0;
    }
  int limit = 100;
  json_t *limit_value = data ? json_object_get (data, "limit") : NULL;
  if (json_is_integer (limit_value))
    limit = (int) json_integer_value (limit_value);
  if (limit < 1 || limit > 500)
    {
      send_response_error (ctx, root, ERR_INVALID_SCHEMA,
                           "limit must be between 1 and 500");
      return 0;
    }

  db_t *db = game_db_get_handle ();
  if (!db)
    {
      send_response_error (ctx, root, ERR_SERVER_ERROR, "database unavailable");
      return 0;
    }
  char stream_id[37];
  int64_t high_water = 0, pruned_through = 0;
  if (repo_comm_event_stream_state (db, ctx->player_id, stream_id,
                                    &high_water, &pruned_through) != 0)
    {
      send_response_error (ctx, root, ERR_SERVER_ERROR,
                           "event stream unavailable");
      return 0;
    }

  const char *after_text = data ?
    json_string_value (json_object_get (data, "after_cursor")) : NULL;
  const char *through_text = data ?
    json_string_value (json_object_get (data, "through_cursor")) : NULL;
  char after_stream[37], through_stream[37];
  int64_t after = high_water, through = high_water;
  if (after_text
      && (parse_event_cursor (after_text, after_stream, &after) != 0
          || strcasecmp (after_stream, stream_id) != 0
          || after > high_water || after < pruned_through))
    {
      send_event_cursor_error (ctx, root, "event cursor is invalid or expired");
      return 0;
    }
  if (through_text
      && (parse_event_cursor (through_text, through_stream, &through) != 0
          || strcasecmp (through_stream, stream_id) != 0
          || through > high_water || through < after
          || through < pruned_through))
    {
      send_event_cursor_error (ctx, root, "event watermark is invalid or expired");
      return 0;
    }

  db_error_t err;
  db_res_t *res = repo_comm_event_page (db, ctx->player_id, stream_id,
                                        after, through, limit, &err);
  if (!res)
    {
      send_response_error (ctx, root, ERR_SERVER_ERROR,
                           "event page unavailable");
      return 0;
    }
  json_t *events = json_array ();
  if (!events)
    {
      db_res_finalize (res);
      send_response_error (ctx, root, ERR_SERVER_ERROR, "out of memory");
      return 0;
    }
  int64_t last_sequence = after;
  int count = 0;
  int failed = 0;
  while (db_res_step (res, &err))
    {
      const char *id = db_res_col_text (res, 0, &err);
      const char *event_type = db_res_col_text (res, 1, &err);
      const char *payload_text = db_res_col_text (res, 2, &err);
      const char *timestamp = db_res_col_text (res, 3, &err);
      const char *topic = db_res_col_is_null (res, 4) ? NULL :
        db_res_col_text (res, 4, &err);
      int64_t sequence = db_res_col_i64 (res, 5, &err);
      if (err.code || !id || !event_type || !payload_text || !timestamp
          || sequence != last_sequence + 1)
        {
          failed = 1;
          break;
        }
      json_error_t parse_error;
      json_t *payload = json_loads (payload_text, JSON_REJECT_DUPLICATES,
                                   &parse_error);
      json_t *event = json_object ();
      json_t *meta = json_object ();
      char cursor[96];
      snprintf (cursor, sizeof cursor, "v1.%s.%" PRId64, stream_id,
                sequence);
      if (!payload || !event || !meta)
        {
          if (payload) json_decref (payload);
          if (event) json_decref (event);
          if (meta) json_decref (meta);
          failed = 1;
          break;
        }
      json_object_set_new (event, "id", json_string (id));
      json_object_set_new (event, "type", json_string (event_type));
      json_object_set_new (event, "ts", json_string (timestamp));
      json_object_set_new (event, "data", payload);
      if (topic)
        json_object_set_new (meta, "topic", json_string (topic));
      json_object_set_new (meta, "cursor", json_string (cursor));
      json_object_set_new (meta, "replayable", json_true ());
      json_object_set_new (event, "meta", meta);
      json_array_append_new (events, event);
      last_sequence = sequence;
      ++count;
    }
  if (err.code || (last_sequence < through && count < limit))
    failed = 1;
  db_res_finalize (res);
  if (failed)
    {
      json_decref (events);
      send_event_cursor_error (ctx, root,
                               "event history has expired; resynchronization required");
      return 0;
    }

  json_t *response = json_object ();
  char next_cursor[96], watermark[96];
  snprintf (next_cursor, sizeof next_cursor, "v1.%s.%" PRId64, stream_id,
            last_sequence);
  snprintf (watermark, sizeof watermark, "v1.%s.%" PRId64, stream_id,
            through);
  if (!response)
    {
      json_decref (events);
      send_response_error (ctx, root, ERR_SERVER_ERROR, "out of memory");
      return 0;
    }
  json_object_set_new (response, "events", events);
  json_object_set_new (response, "next_cursor", json_string (next_cursor));
  json_object_set_new (response, "high_watermark", json_string (watermark));
  json_object_set_new (response, "has_more",
                       json_boolean (last_sequence < through));
  send_response_ok_take (ctx, root, "events.resume_v1", &response);
  return 0;
}


int
cmd_subscribe_add (client_ctx_t *ctx, json_t *root)
{
  if (ctx->player_id <= 0)
    {
      send_response_error (ctx, root, ERR_NOT_AUTHENTICATED, "auth required");
      return 0;
    }
  json_t *data = json_object_get (root, "data");


  if (!json_is_object (data))
    {
      send_response_error (ctx, root, ERR_INVALID_SCHEMA,
			   "data must be object");
      return 0;
    }
  json_t *v = json_object_get (data, "topic");
  if (!v)
    v = json_object_get (data, "event_type");


  if (!json_is_string (v))
    {
      send_response_error (ctx, root, ERR_MISSING_FIELD,
			   "missing field: topic");
      return 0;
    }
  const char *topic = json_string_value (v);


  if (!is_ascii_printable (topic) || !len_leq (topic, 64)
      || !is_allowed_topic (topic))
    {
      send_response_error (ctx, root, ERR_INVALID_ARG, "invalid topic");
      return 0;
    }
  const char *filter_json = NULL;


  v = json_object_get (data, "filter_json");
  if (v)
    {
      if (!json_is_string (v))
	{
	  send_response_error (ctx,
			       root,
			       ERR_INVALID_ARG, "filter_json must be string");
	  return 0;
	}
      filter_json = json_string_value (v);
      /* sanity-parse filter JSON so we don't store garbage */
      json_error_t jerr;
      json_t *probe = json_loads (filter_json, 0, &jerr);


      if (!probe)
	{
	  send_response_error (ctx,
			       root,
			       ERR_INVALID_ARG,
			       "filter_json is not valid JSON");
	  return 0;
	}
      json_decref (probe);
    }
  /* Cap check */
  db_t *db = game_db_get_handle ();


  if (!db)
    {
      send_response_error (ctx, root, ERR_SERVER_ERROR, "db error");
      return 0;
    }

  int have = 0;
  if (repo_comm_get_subscription_count (db, ctx->player_id, &have) != 0)
    {
      send_response_error (ctx, root, ERR_UNKNOWN, "db error");
      return 0;
    }

  if (have >= MAX_SUBSCRIPTIONS_PER_PLAYER)
    {
      json_t *meta = json_object ();


      json_object_set_new (meta, "max",
			   json_integer (MAX_SUBSCRIPTIONS_PER_PLAYER));
      json_object_set_new (meta, "have", json_integer (have));


      send_response_refused_steal (ctx,
				   root,
				   ERR_LIMIT_EXCEEDED,
				   "too many subscriptions", meta);
      return 0;
    }
  /* Upsert subscription */
  int rc = db_subscribe_upsert (db, ctx->player_id, topic, filter_json,
				0 /*locked */ );


  if (rc != 0)
    {
      send_response_error (ctx, root, ERR_UNKNOWN, "db error");
      return 0;
    }
  json_t *resp = json_object ();


  json_object_set_new (resp, "topic", json_string (topic));
  json_object_set_new (resp, "added", json_true ());


  send_response_ok_take (ctx, root, "subscribe.ack_v1", &resp);
  return 0;
}


int
cmd_subscribe_remove (client_ctx_t *ctx, json_t *root)
{
  if (ctx->player_id <= 0)
    {
      send_response_error (ctx, root, ERR_NOT_AUTHENTICATED, "auth required");
      return 0;
    }
  json_t *data = json_object_get (root, "data");


  if (!json_is_object (data))
    {
      send_response_error (ctx, root, ERR_INVALID_SCHEMA,
			   "data must be object");
      return 0;
    }
  json_t *v = json_object_get (data, "topic");
  if (!v)
    v = json_object_get (data, "event_type");


  if (!json_is_string (v))
    {
      send_response_error (ctx, root, ERR_MISSING_FIELD,
			   "missing field: topic");
      return 0;
    }
  const char *topic = json_string_value (v);


  if (!is_ascii_printable (topic) || !len_leq (topic, 64)
      || !is_allowed_topic (topic))
    {
      send_response_error (ctx, root, ERR_INVALID_ARG, "invalid topic");
      return 0;
    }

  db_t *db = game_db_get_handle ();


  if (!db)
    {
      send_response_error (ctx, root, ERR_SERVER_ERROR, "db error");
      return 0;
    }

  int was_locked = 0;
  int rc = db_subscribe_disable (db, ctx->player_id, topic, &was_locked);


  if (rc == +1 || was_locked)
    {
      send_response_refused_steal (ctx,
				   root,
				   1456 /* REF_SAFE_ZONE_ONLY used in org */ ,
				   "subscription locked by policy", NULL);
      return 0;
    }
  if (rc != 0)
    {
      send_response_error (ctx,
			   root,
			   ERR_USER_NOT_FOUND, "subscription not found");
      return 0;
    }
  json_t *resp = json_object ();


  json_object_set_new (resp, "topic", json_string (topic));
  json_object_set_new (resp, "removed", json_true ());


  send_response_ok_take (ctx, root, "subscribe.ack_v1", &resp);
  return 0;
}


int
cmd_subscribe_list (client_ctx_t *ctx, json_t *root)
{
  if (ctx->player_id <= 0)
    {
      send_response_error (ctx, root, ERR_NOT_AUTHENTICATED, "auth required");
      return 0;
    }

  db_t *db = game_db_get_handle ();


  if (!db)
    {
      send_response_error (ctx, root, ERR_SERVER_ERROR, "db error");
      return 0;
    }

  db_res_t *res = NULL;
  db_error_t err;

  if ((res = repo_comm_list_subscriptions (db, ctx->player_id, &err)) == NULL)
    {
      send_response_error (ctx, root, ERR_UNKNOWN, "db error");
      return 0;
    }

  json_t *items = json_array ();


  while (db_res_step (res, &err))
    {
      const char *tmp_topic = db_res_col_text (res, 0, &err);
      json_array_append_new (items,
                             json_string (tmp_topic ? tmp_topic : ""));
    }
  db_res_finalize (res);

  json_t *resp = json_object ();


  json_object_set_new (resp, "topics", items);
  send_response_ok_take (ctx, root, "subscribe.list_v1", &resp);
  return 0;
}


static const char *
topic_desc (const char *pattern)
{
  if (strcasecmp (pattern, "sector.*") == 0)
    {
      return
	"All sector-scoped events; use sector.{id} pattern, e.g., sector.42";
    }
  if (strcasecmp (pattern, "system.notice") == 0)
    {
      return "Server notices & maintenance";
    }
  if (strcasecmp (pattern, "system.events") == 0)
    {
      return "Raw system events stream (structured)";
    }
  if (strcasecmp (pattern, "corp.mail") == 0)
    {
      return "Corporation mail (membership required)";
    }
  if (strcasecmp (pattern, "corp.log") == 0)
    {
      return "Corporation activity log (membership required)";
    }
  if (strcasecmp (pattern, "npc.*") == 0)
    {
      return "Events from persistent and travelling NPCs";
    }
  if (strcasecmp (pattern, "chat.global") == 0)
    {
      return "Global chat/subspace mirror";
    }
  return "";
}


static json_t *
catalog_topics_json (void)
{
  json_t *arr = json_array ();
  if (!arr)
    {
      return NULL;
    }
  for (size_t i = 0; ALLOWED_TOPICS[i]; ++i)
    {
      const char *pat = ALLOWED_TOPICS[i];
      int is_wc = (strlen (pat) >= 2 && pat[strlen (pat) - 1] == '*'
		   && pat[strlen (pat) - 2] == '.');
      json_t *obj = json_object ();


      if (!obj)
	{
	  json_decref (arr);
	  return NULL;
	}
      json_object_set_new (obj, "pattern", json_string (pat));
      json_object_set_new (obj, "kind",
			   json_string (is_wc ? "wildcard" : "exact"));
      const char *desc = topic_desc (pat);


      if (desc && *desc)
	{
	  json_object_set_new (obj, "desc", json_string (desc));
	}
      if (is_wc)
	{
	  /* make example: replace trailing ".*" with ".42" */
	  size_t n = strlen (pat);
	  char example[128];


	  if (n < sizeof (example))
	    {
	      memcpy (example, pat, n - 1);	// copy up to '*'
	      example[n - 1] = '4';
	      example[n] = '2';
	      example[n + 1] = '\0';
	      json_object_set_new (obj, "example", json_string (example));	// e.g., "sector.42"
	    }
	}
      json_array_append_new (arr, obj);
    }
  return arr;
}


int
cmd_subscribe_catalog (client_ctx_t *ctx, json_t *root)
{
  json_t *topics = catalog_topics_json ();


  if (!topics)
    {
      send_response_error (ctx, root, ERR_PLANET_NOT_FOUND,
			   "Allocation failure");
      return 0;
    }
  json_t *data = json_object ();


  json_object_set_new (data, "topics", topics);


  if (!data)
    {
      json_decref (topics);
      send_response_error (ctx, root, ERR_PLANET_NOT_FOUND,
			   "Allocation failure");
      return 0;
    }
  send_response_ok_take (ctx, root, "subscribe.catalog_v1", &data);
  return 0;
}


static int
require_admin (client_ctx_t *ctx, json_t *root)
{
  if (ctx->player_id <= 0 ||
      auth_player_get_type (ctx->player_id) != PLAYER_TYPE_SYSOP)
    {
      send_response_refused_steal (ctx,
				   root,
				   ERR_PERMISSION_DENIED,
				   "Permission denied", NULL);
      return 0;
    }
  return 1;
}


int
cmd_admin_notice (client_ctx_t *ctx, json_t *root)
{
  if (!require_admin (ctx, root))
    {
      return 0;
    }

  json_t *data = json_object_get (root, "data");


  if (!data || !json_is_object (data))
    {
      send_response_error (ctx,
			   root,
			   ERR_INVALID_ARG,
			   "Missing or invalid data for admin.notice");
      return 0;
    }

  const char *title = json_string_value (json_object_get (data, "title"));
  const char *body = json_string_value (json_object_get (data, "body"));
  const char *severity =
    json_string_value (json_object_get (data, "severity"));
  json_int_t ttl_seconds_json = 0;
  json_t *ttl_json = json_object_get (data, "ttl_seconds");


  if (ttl_json && json_is_integer (ttl_json))
    {
      ttl_seconds_json = json_integer_value (ttl_json);
    }

  if (!title || !body)
    {
      send_response_error (ctx,
			   root,
			   ERR_MISSING_FIELD,
			   "Title and body are required for admin.notice");
      return 0;
    }

  broadcast_system_notice (0, title, body, severity ? severity : "info",
			   time (NULL), ttl_seconds_json);
  send_response_ok_take (ctx, root, "admin.notice", NULL);
  return 0;
}


int
cmd_admin_shutdown_warning (client_ctx_t *ctx, json_t *root)
{
  if (!require_admin (ctx, root))
    {
      return 0;
    }

  json_t *data = json_object_get (root, "data");


  if (!data || !json_is_object (data))
    {
      send_response_error (ctx,
			   root,
			   ERR_INVALID_ARG,
			   "Missing or invalid data for admin.shutdown_warning");
      return 0;
    }

  const char *body = json_string_value (json_object_get (data, "body"));
  json_int_t countdown_seconds_json = 0;
  json_t *countdown_json = json_object_get (data, "countdown_seconds");


  if (countdown_json && json_is_integer (countdown_json))
    {
      countdown_seconds_json = json_integer_value (countdown_json);
    }

  if (!body || countdown_seconds_json <= 0)
    {
      send_response_error (ctx,
			   root,
			   ERR_MISSING_FIELD,
			   "Body and countdown_seconds (positive integer) are required for admin.shutdown_warning");
      return 0;
    }

  // Use a fixed title and critical severity for shutdown warnings
  broadcast_system_notice (0,
			   "SERVER SHUTDOWN IMMINENT",
			   body,
			   "critical", time (NULL), countdown_seconds_json);
  send_response_ok_take (ctx, root, "admin.shutdown_warning", NULL);
  return 0;
}
