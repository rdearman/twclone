extends SceneTree

const CommandMenu = preload("res://CommandMenu.gd")

var failures: Array[String] = []
var captured: Array = []
var checks := 0

func _initialize() -> void:
	call_deferred("_run")

func _run() -> void:
	var menu = CommandMenu.new()
	root.add_child(menu)
	await process_frame
	menu.command_requested.connect(func(command: String, data: Dictionary, label: String, mutating: bool) -> void:
		captured.append({"command": command, "data": data, "label": label, "mutating": mutating})
	)
	menu._snapshot = {"authenticated": true, "disconnected": false, "hud": {"sector_id": 17}}
	menu._selection = {"kind": "port", "name": "Helix Trade Port", "data": {"port_id": 55}}
	menu._active_category = "NAVIGATION"
	menu._render_actions()
	await process_frame
	var photon_action: Dictionary = {}
	for candidate in CommandMenu.COMMANDS.get("OPERATIONS", []):
		if str(candidate.get("command", "")) == "combat.fire_photon":
			photon_action = candidate
	_check(photon_action.get("fields", []).size() == 2 and photon_action["fields"][0][0] == "sector_id" and photon_action["fields"][1][0] == "target_ship_id", "photon workflow does not request both adjacent sector and explicit target ship")
	var communication_mail_action: Dictionary = {}
	for candidate in CommandMenu.COMMANDS.get("COMMUNICATIONS", []):
		if str(candidate.get("command", "")) == "mail.inbox":
			communication_mail_action = candidate
	_check(communication_mail_action.get("fixed", null) is Dictionary and communication_mail_action["fixed"].is_empty(), "communications mail inbox sent unsupported request fields")
	var online_players_action: Dictionary = {}
	for candidate in CommandMenu.COMMANDS.get("COMMUNICATIONS", []):
		if str(candidate.get("command", "")) == "player.list_online":
			online_players_action = candidate
	_check(not online_players_action.is_empty(), "online player directory is absent from the Godot communications menu")
	menu._active_category = "COMMUNICATIONS"
	menu._render_actions()
	await process_frame
	var online_players_button := _action_button(menu, "Online players")
	var before_online_players := captured.size()
	_check(online_players_button != null and not online_players_button.disabled, "online player directory is unavailable in the Godot menu")
	if online_players_button != null:
		online_players_button.pressed.emit()
	_check(captured.size() == before_online_players + 1 and captured.back()["command"] == "player.list_online", "Godot online player menu did not dispatch the canonical command")
	captured.resize(before_online_players)
	menu._active_category = "NAVIGATION"
	menu._render_actions()
	await process_frame
	var stale_scan_button := _action_button(menu, "Scan adjacent sectors")
	_check(stale_scan_button != null and stale_scan_button.disabled and stale_scan_button.tooltip_text.contains("Refresh the current sector"), "scan was enabled without a fresh authoritative sector")
	var stale_density_button := _action_button(menu, "Sector density scan")
	_check(stale_density_button != null and stale_density_button.disabled, "density scan was enabled without a fresh authoritative sector")
	var stale_detailed_scan_button := _action_button(menu, "Detailed current-sector scan")
	_check(stale_detailed_scan_button != null and stale_detailed_scan_button.disabled, "detailed scan was enabled without a fresh authoritative sector")
	menu._active_category = "NAVIGATION"
	menu._render_actions()
	await process_frame
	var stale_transwarp_button := _action_button(menu, "Transwarp to sector")
	_check(stale_transwarp_button != null and stale_transwarp_button.disabled and stale_transwarp_button.tooltip_text.contains("Refresh the current sector"), "transwarp was enabled without a fresh authoritative sector")
	menu._snapshot["freshness"] = {"sector": "fresh"}
	menu._render_actions()
	await process_frame
	menu._active_category = "NAVIGATION"
	menu._choose_action({"label": "Sector density scan", "command": "sector.scan.density", "fixed": {}, "context_sector": true, "requires_fresh_sector": true})
	_check(captured.size() == 1 and captured[0]["command"] == "sector.scan.density", "density scan did not emit with a fresh confirmed sector")
	if captured.size() == 1:
		_check(captured[0]["data"] == {"sector_id": 17}, "density scan did not send the confirmed server sector ID")
	captured.clear()
	menu._snapshot["hud"] = {"sector_id": 0}
	menu._choose_action({"label": "Sector density scan", "command": "sector.scan.density", "fixed": {}, "context_sector": true, "requires_fresh_sector": true})
	_check(captured.is_empty(), "density scan sent a request without a confirmed sector ID")
	menu._snapshot["hud"] = {"sector_id": 17}
	menu._active_category = "NAVIGATION"
	menu._render_actions()
	await process_frame
	var fresh_transwarp_button := _action_button(menu, "Transwarp to sector")
	_check(fresh_transwarp_button != null and not fresh_transwarp_button.disabled, "transwarp stayed disabled with a fresh authoritative sector")
	# SHIP-02 acceptance boundary: transfer may use only an ID from the latest
	# authoritative owned-ship roster.  A stale roster selection must not become
	# a client-side protocol variant or an unscoped ownership mutation.
	menu._active_category = "COMPUTER"
	menu._render_actions()
	menu.set_owned_ship_roster({"ships": [{"ship_id": 61, "name": "Hauler", "active": false}]})
	var transfer_before := captured.size()
	menu._choose_action({"label": "Transfer owned ship by roster ID", "command": "ship.transfer", "fields": [["ship_id", "integer", "Ship ID", ""], ["target_player_id", "integer", "Recipient", ""]], "mutating": true})
	(menu._form_fields["ship_id"] as LineEdit).text = "61"
	(menu._form_fields["target_player_id"] as LineEdit).text = "42"
	menu._submit_form()
	_check(captured.size() == transfer_before + 1 and captured[transfer_before]["command"] == "ship.transfer", "valid roster ship was not transferable")
	if captured.size() > transfer_before:
		_check(captured[transfer_before]["data"] == {"ship_id": 61, "target_player_id": 42}, "ship transfer did not use the canonical roster ID payload")
	menu.set_owned_ship_roster({"ships": [{"ship_id": 62, "name": "Scout", "active": false}]})
	var stale_transfer_before := captured.size()
	menu._choose_action({"label": "Transfer owned ship by roster ID", "command": "ship.transfer", "fields": [["ship_id", "integer", "Ship ID", ""], ["target_player_id", "integer", "Recipient", ""]], "mutating": true})
	(menu._form_fields["ship_id"] as LineEdit).text = "61"
	(menu._form_fields["target_player_id"] as LineEdit).text = "42"
	menu._submit_form()
	_check(captured.size() == stale_transfer_before, "stale ship roster selection emitted a transfer request")
	menu._active_category = "TRADING"
	menu._render_actions()
	await process_frame
	var shipyard_action_button := _action_button(menu, "Shipyard catalogue")
	_check(shipyard_action_button != null and shipyard_action_button.disabled and shipyard_action_button.tooltip_text.contains("Dock at a supported shipyard"), "shipyard action was enabled without confirmed docked shipyard state")
	var shipyard_sale_button := _action_button(menu, "Sell current ship · unavailable")
	_check(shipyard_sale_button != null and shipyard_sale_button.disabled, "unimplemented shipyard sale was presented as executable")
	var before_shipyard_sale := captured.size()
	if shipyard_sale_button != null:
		shipyard_sale_button.pressed.emit()
	_check(captured.size() == before_shipyard_sale, "unavailable shipyard sale emitted a fabricated server request")
	menu._snapshot["ship"] = {"ported": 55}
	# Sector scans intentionally omit port class. A correlated port.info response
	# supplies local eligibility context only after docking.
	menu._snapshot["sector"] = {"ports": [{"port_id": 55, "name": "StarDock"}]}
	menu.set_confirmed_port_context({"port": {"id": 55, "type": 9, "sector": 17}}, 17)
	menu._render_actions()
	await process_frame
	shipyard_action_button = _action_button(menu, "Shipyard catalogue")
	_check(shipyard_action_button != null and not shipyard_action_button.disabled, "server-confirmed docked StarDock did not enable its shipyard action when sector scan omits port class")
	menu._active_category = "PORT"
	menu._render_actions()
	await process_frame
	captured.clear()
	var undock_action_button := _action_button(menu, "Undock from selected port")
	_check(undock_action_button != null and not undock_action_button.disabled, "confirmed dock state did not expose undocking")
	menu._snapshot["ship"]["ported"] = 0
	menu._render_actions()
	await process_frame
	var dock_action_button := _action_button(menu, "Dock at selected port")
	_check(dock_action_button != null and not dock_action_button.disabled, "undocked ship did not expose docking at the selected port")
	if dock_action_button != null:
		dock_action_button.pressed.emit()
		_check(menu._form_dialog.visible, "docking mutation did not require confirmation")
		(menu._form_dialog.get_ok_button() as Button).pressed.emit()
	_check(captured.size() == 1 and captured[0]["command"] == "dock.status" and captured[0]["data"] == {"action": "dock"} and captured[0]["mutating"], "dock action did not use the canonical state transition contract: %s" % str(captured))
	menu._snapshot["ship"]["ported"] = 55
	menu._render_actions()
	await process_frame
	undock_action_button = _action_button(menu, "Undock from selected port")
	if undock_action_button != null:
		undock_action_button.pressed.emit()
		(menu._form_dialog.get_ok_button() as Button).pressed.emit()
	_check(captured.size() == 2 and captured[1]["command"] == "dock.status" and captured[1]["data"] == {"action": "undock"}, "undock action did not use the canonical state transition contract: %s" % str(captured))
	captured.clear()
	var dock_button := _action_button(menu, "Dock · open port screen")
	_check(dock_button != null and not dock_button.disabled, "selected port docking action was unavailable")
	if dock_button != null:
		dock_button.pressed.emit()
	_check(captured.size() == 1 and captured[0]["command"] == "port.info" and captured[0]["data"] == {"port_id": 55}, "dock action did not send the selected authoritative port ID")
	captured.clear()
	menu._choose_action({"label": "Request commodity quote", "command": "trade.quote", "context_id": "port_id", "fields": [["commodity", "text", "Commodity", "ORE"], ["quantity", "integer", "Quantity", "2"]]})
	(menu._form_fields["commodity"] as LineEdit).text = "ORE"
	(menu._form_fields["quantity"] as LineEdit).text = "2"
	menu._submit_form()
	_check(captured.size() == 1 and captured[0]["command"] == "trade.quote", "selected-port quote action did not emit")
	if not captured.is_empty():
		_check(captured[0]["data"] == {"port_id": 55, "commodity": "ORE", "quantity": 2}, "quote request omitted authoritative port or commodity fields")
	menu._selection = {"kind": "ship", "name": "Unidentified vessel", "data": {"ship_id": 61}}
	menu._active_category = "SHIP"
	menu.set_owned_ship_roster({"ships": [{"ship_id": 61, "name": "Hauler", "active": false}]})
	menu._render_actions()
	var unavailable_sale := _action_button(menu, "Sell this ship · unavailable")
	_check(unavailable_sale != null and unavailable_sale.disabled, "ship sale was executable without an owned replacement")
	menu.set_owned_ship_roster({"ships": [
		{"ship_id": 61, "name": "Hauler", "active": false},
		{"ship_id": 62, "name": "Replacement", "active": true},
	]})
	menu._render_actions()
	var sale_button := _action_button(menu, "Sell this ship")
	_check(sale_button != null and not sale_button.disabled, "ship sale remained unavailable despite an owned replacement")
	if sale_button != null:
		sale_button.pressed.emit()
		if menu._form_fields.has("replacement_ship_id"):
			(menu._form_fields["replacement_ship_id"] as LineEdit).text = "62"
		menu._submit_form()
	_check(not captured.is_empty() and captured.back().get("command") == "ship.sell" \
		and captured.back().get("data") == {"ship_id": 61, "replacement_ship_id": 62}, "ship sale did not send selected hull and explicit replacement")
	menu._snapshot["hud"] = {"sector_id": 17, "ship_id": 61}
	menu._render_actions()
	await process_frame
	var active_inspect := _action_button(menu, "Inspect ship details")
	_check(active_inspect != null and not active_inspect.disabled, "active owned ship inspection was hidden from the selected-ship workflow")
	_check(_action_button(menu, "Transfer this ship") == null, "active ship transfer was exposed without an authoritative server eligibility decision")
	menu._snapshot["hud"] = {"sector_id": 17, "ship_id": 17}
	menu.set_owned_ship_roster({"ships": [{"ship_id": 61, "name": "Hauler", "active": false}]})
	menu._render_actions()
	menu._choose_action({"label": "Claim ship", "command": "ship.claim", "context_id": "ship_id", "mutating": true})
	menu._submit_form()
	_check(captured.size() == 3 and captured.back()["command"] == "ship.claim", "claim action did not emit for selected ship")
	if not captured.is_empty():
		_check(captured.back()["data"] == {"ship_id": 61} and captured.back()["mutating"], "claim action did not use selected ship identity")
	menu._choose_action({"label": "Tow ship", "command": "ship.tow", "context_id": "target_ship_id", "mutating": true})
	menu._submit_form()
	_check(captured.size() == 4 and captured.back()["data"] == {"target_ship_id": 61}, "tow action did not bind selected ship identity")
	menu._selection = {"kind": "planet", "name": "Nereid", "data": {"planet_id": 19}}
	menu._snapshot["ship"] = {"id": 88, "onplanet": 1}
	menu._snapshot["player"] = {"ship_id": 88, "last_planet_id": 19}
	menu._active_category = "PLANET"
	menu._render_actions()
	var planet_view_button := _action_button(menu, "Public planet overview")
	_check(planet_view_button != null and not planet_view_button.disabled, "landed planet public overview was unavailable")
	var before_planet_view := captured.size()
	if planet_view_button != null:
		planet_view_button.pressed.emit()
	_check(captured.size() == before_planet_view + 1, "planet overview action did not dispatch")
	if captured.size() > before_planet_view:
		_check(captured[before_planet_view]["command"] == "planet.view", "public overview dispatched a non-overview command")
		_check(captured[before_planet_view]["data"] == {"planet_id": 19}, "public overview did not bind the selected planet ID")
		_check(not captured[before_planet_view]["mutating"], "read-only planet overview was marked as a mutation")
	captured.resize(before_planet_view)
	var harvest_button := _action_button(menu, "Harvest planet production")
	_check(harvest_button != null and not harvest_button.disabled, "landed planet harvest workflow was unavailable despite its published V3 contract")
	var before_harvest := captured.size()
	if harvest_button != null:
		harvest_button.pressed.emit()
		_check(menu._form_dialog.visible, "planet harvest did not require confirmation before its mutating request")
		if menu._form_dialog.visible:
			(menu._form_dialog.get_ok_button() as Button).pressed.emit()
	_check(captured.size() == before_harvest + 1, "confirmed planet harvest did not dispatch the server command")
	if captured.size() > before_harvest:
		_check(captured[before_harvest]["command"] == "planet.harvest", "harvest workflow dispatched the wrong command")
		_check(captured[before_harvest]["data"] == {"planet_id": 19}, "harvest workflow did not bind the selected authoritative planet ID")
		_check(captured[before_harvest]["mutating"], "harvest workflow was not marked as a server mutation")
	# Keep the surrounding legacy command-count assertions independent of this
	# focused harvest dispatch check.
	captured.resize(before_harvest)
	var emancipate_button := _action_button(menu, "Emancipate planet slaves")
	_check(emancipate_button != null and not emancipate_button.disabled, "landed planet emancipation workflow was unavailable")
	var before_emancipate := captured.size()
	if emancipate_button != null:
		emancipate_button.pressed.emit()
		_check(menu._form_dialog.visible, "planet emancipation did not require confirmation")
		if menu._form_dialog.visible:
			(menu._form_dialog.get_ok_button() as Button).pressed.emit()
	_check(captured.size() == before_emancipate + 1, "confirmed emancipation did not dispatch the server command")
	if captured.size() > before_emancipate:
		_check(captured[before_emancipate]["command"] == "planet.emancipate", "emancipation dispatched the wrong command")
		_check(captured[before_emancipate]["data"] == {"planet_id": 19}, "emancipation did not bind the selected planet ID")
		_check(captured[before_emancipate]["mutating"], "emancipation was not marked as a server mutation")
	captured.resize(before_emancipate)
	var exchange_sale_button := _action_button(menu, "Sell planet surplus to Exchange")
	_check(exchange_sale_button != null and not exchange_sale_button.disabled, "landed planet Exchange sale workflow was unavailable")
	var before_exchange_sale := captured.size()
	if exchange_sale_button != null:
		exchange_sale_button.pressed.emit()
		_check(menu._inline_form_panel.visible, "Exchange sale did not open its input and confirmation form")
		if menu._inline_form_panel.visible:
			(menu._form_fields["commodity"] as LineEdit).text = "ORE"
			(menu._form_fields["quantity"] as LineEdit).text = "6"
			menu._inline_submit.pressed.emit()
	_check(captured.size() == before_exchange_sale + 1, "confirmed Exchange sale did not dispatch the server command")
	if captured.size() > before_exchange_sale:
		_check(captured[before_exchange_sale]["command"] == "planet.market.sell", "planet Exchange action dispatched the wrong command")
		_check(captured[before_exchange_sale]["data"] == {"planet_id": 19, "commodity": "ORE", "quantity": 6}, "planet Exchange action did not bind the selected planet and entered values")
		_check(captured[before_exchange_sale]["mutating"], "Exchange sale was not marked as a server mutation")
	captured.resize(before_exchange_sale)
	menu._choose_action({"label": "Planet information", "command": "planet.info", "context_id": "planet_id"})
	_check(captured.size() == before_harvest + 1, "planet information did not emit a command")
	if captured.size() > before_harvest:
		_check(captured[before_harvest]["command"] == "planet.info", "planet command name changed")
		_check(captured[before_harvest]["data"] == {"planet_id": 19}, "planet ID was not bound from authoritative selection")
	var before_invalid_planet := captured.size()
	menu._selection = {"kind": "planet", "name": "Unidentified planet", "data": {"planet_id": 0}}
	menu._choose_action({"label": "Land on planet", "command": "planet.land", "context_id": "planet_id", "mutating": true})
	_check(captured.size() == before_invalid_planet, "planet landing was sent with a non-authoritative zero ID")
	_check(menu._result_text.text.contains("no valid server identifier"), "invalid planet ID refusal was not explained")
	menu._selection = {"kind": "planet", "name": "Boolean-ID planet", "data": {"planet_id": true}}
	menu._snapshot["hud"] = {"sector_id": 17}
	menu._active_category = "PLANET"
	menu._render_actions()
	await process_frame
	var malformed_planet_notice := false
	for child in menu._action_list.get_children():
		if child is Label and (child as Label).text.contains("valid planet ID"):
			malformed_planet_notice = true
	_check(malformed_planet_notice, "malformed selected planet ID did not render an unavailable notice")
	var before_malformed_planet := captured.size()
	menu._choose_action({"label": "Attack this planet", "command": "combat.attack_planet", "context_id": "planet_id", "mutating": true})
	_check(captured.size() == before_malformed_planet, "malformed planet metadata emitted a request while rendering planet actions")
	menu._selection = {"kind": "planet", "name": "Malformed landing context", "data": {"planet_id": 19}}
	menu._snapshot["ship"] = {"id": 88, "onplanet": true}
	menu._render_actions()
	_check(_action_button(menu, "Launch from planet") == null, "boolean onplanet metadata exposed a launch action")
	menu._snapshot["ship"] = {"id": 88, "onplanet": 1.0}
	menu._render_actions()
	_check(_action_button(menu, "Launch from planet") == null, "floating-point onplanet metadata exposed a launch action")
	menu._selection = {"kind": "ship", "name": "Unidentified vessel", "data": {"ship_id": "not-a-number"}}
	var before_invalid_ship := captured.size()
	menu._choose_action({"label": "Inspect ship details", "command": "ship.inspect", "context_id": "ship_id"})
	_check(captured.size() == before_invalid_ship, "ship inspection was sent with a non-numeric ID")
	_check(menu._result_text.text.contains("no valid server identifier"), "invalid ship ID refusal was not explained")
	menu._selection = {"kind": "ship", "name": "Boolean-ID vessel", "data": {"ship_id": true}}
	menu._active_category = "SHIP"
	menu._render_actions()
	await process_frame
	_check(menu._result_text.text.contains("valid ship ID"), "malformed selected ship ID did not render an unavailable notice")
	var before_malformed_sector := captured.size()
	menu._snapshot["hud"] = {"sector_id": "17"}
	menu._choose_action({"label": "Deploy beacon", "command": "sector.set_beacon", "context_sector": true, "mutating": true})
	_check(captured.size() == before_malformed_sector, "malformed confirmed sector ID emitted a request")
	_check(menu._result_text.text.contains("valid server identifier"), "malformed confirmed sector ID refusal was not explained")
	menu._choose_action({"command": "hardware.buy", "label": "Buy ship hardware", "mutating": true, "idempotency": true, "fields": [["code", "text", "Hardware code", ""], ["quantity", "integer", "Quantity", "1"]]})
	menu._form_fields["code"].text = "MARKER_BEACON"
	menu._form_fields["quantity"].text = "2"
	menu._submit_form()
	_check(captured.size() == 6, "hardware purchase form did not emit")
	if captured.size() > 5:
		_check(captured[5]["command"] == "hardware.buy", "hardware purchase command changed")
		_check(captured[5]["data"].get("code") == "MARKER_BEACON" and captured[5]["data"].get("quantity") == 2, "hardware request does not match the server schema")
		_check(not str(captured[5]["data"].get("idempotency_key", "")).is_empty(), "hardware purchase omitted its idempotency key")
	menu._choose_action({"command": "mail.read", "label": "Read mail by ID", "mutating": true, "fields": [["mail_id", "integer", "Mail ID", ""]]})
	(menu._form_fields["mail_id"] as LineEdit).text = "52"
	menu._submit_form()
	_check(captured.size() == 7, "mail read form did not emit")
	if captured.size() > 6:
		_check(captured[6]["data"] == {"mail_id": 52}, "mail read request did not use the authoritative mail_id schema")
	menu._choose_action({"command": "mail.inbox", "label": "Mail inbox", "fixed": {}})
	_check(captured.size() == 8 and captured[7]["data"].is_empty(), "mail inbox sent unsupported fields")
	menu.show_shipyard({"available": [
		{"name": "Scout", "type_id": 7, "eligible": true, "net_cost": "100"},
		{"name": "Capital", "type_id": 8, "eligible": false, "reasons": ["insufficient holds"]},
	], "used_available": [{"used_inventory_id": 91, "ship_id": 42, "name": "Retained Scout", "ship_type": "Scout", "price": 12345, "hull_value": 10000, "installed_equipment_value": 5431}]}, "Bit Banger")
	_check(menu._shipyard_rows.get_child_count() == 4, "shipyard list did not render new and used hull choices")
	if menu._shipyard_rows.get_child_count() >= 3:
		_check((menu._shipyard_rows.get_child(0) as Button).disabled == false, "eligible shipyard hull was disabled")
		_check((menu._shipyard_rows.get_child(1) as Button).disabled, "ineligible shipyard hull was selectable")
	menu._choose_shipyard_hull(7, "Bit Banger")
	menu._shipyard_name_input.text = "New Scout"
	menu._submit_shipyard_upgrade()
	_check(captured.size() == 9 and captured[8]["command"] == "shipyard.upgrade", "shipyard selection did not submit upgrade")
	if captured.size() > 8:
		_check(captured[8]["data"] == {"new_type_id": 7, "new_ship_name": "New Scout"} and captured[8]["mutating"], "shipyard upgrade payload was incorrect")
	var used_hull_button := menu._shipyard_rows.get_child(3) as Button
	_check(not used_hull_button.disabled, "server-listed used hull was unavailable")
	var before_used_purchase := captured.size()
	used_hull_button.pressed.emit()
	_check(menu._form_dialog.visible, "used-hull purchase did not require confirmation")
	if menu._form_dialog.visible:
		(menu._form_dialog.get_ok_button() as Button).pressed.emit()
	_check(captured.size() == before_used_purchase + 1 and captured.back()["command"] == "shipyard.upgrade", "used-hull menu did not dispatch upgrade command")
	if captured.size() > before_used_purchase:
		_check(captured[before_used_purchase]["data"] == {"used_inventory_id": 91}, "used-hull request did not use the server-listed inventory ID")
		_check(captured[before_used_purchase]["mutating"], "used-hull purchase was not marked as a mutation")
	menu._choose_action({"command": "player.set_prefs", "label": "Set clock preference", "mutating": true, "preference_key": "ui.clock_24h", "preference_type": "bool", "fields": [["value", "boolean", "Use 24-hour clock", "false"]]})
	(menu._form_fields["value"] as CheckBox).button_pressed = false
	menu._submit_form()
	_check(captured.size() == 11 and captured[10]["data"] == {"items": [{"key": "ui.clock_24h", "type": "bool", "value": false}]}, "preference form did not construct the server's items payload")
	menu.show_deployed_assets({"entries": [{"asset_id": 21, "count": 12, "offense_mode": "DEFEND"}]}, "fighters", 17)
	await process_frame
	_check(menu._shipyard_rows.get_child_count() == 1, "deployed fighter asset was not rendered")
	menu._recall_asset(21)
	_check(captured.size() == 12 and captured[11]["command"] == "fighters.recall", "fighter recall did not emit the server command")
	if captured.size() > 11:
		_check(captured[11]["data"] == {"sector_id": 17, "asset_id": 21} and captured[11]["mutating"], "fighter recall omitted sector or asset identity")
	menu.show_deployed_assets({"entries": [
		{"asset_id": "22", "count": 4, "offense_mode": "DEFEND"},
		{"asset_id": true, "count": 4, "offense_mode": "DEFEND"},
		{"asset_id": 23, "count": 4, "offense_mode": "DEFEND"},
	]}, "fighters", 17)
	await process_frame
	_check(menu._shipyard_rows.get_child_count() == 1, "schema-mismatched deployment IDs became actionable recall rows")
	menu._recall_asset(23)
	_check(captured.size() == 13 and captured[12]["data"] == {"sector_id": 17, "asset_id": 23}, "valid authoritative deployment ID was not recallable")
	_check(not menu._categories().has("TAVERN"), "Tavern commands were exposed outside the StarDock tavern")
	menu._choose_action({"command": "tavern.dice.play", "label": "Play dice", "mutating": true})
	_check(captured.size() == 13, "a Tavern RPC was sent without Tavern access")
	menu.set_tavern_access(true)
	_check(menu._categories().has("TAVERN") and menu._active_category == "TAVERN", "entering the Tavern did not expose its command category")
	menu._choose_action({"label": "Post tavern graffiti", "command": "tavern.graffiti.post", "mutating": true, "fields": [["text", "text", "Graffiti", ""]]})
	(menu._form_fields["text"] as LineEdit).text = "Hello, spacefarers"
	menu._submit_form()
	_check(captured.size() == 14 and captured[13]["data"] == {"text": "Hello, spacefarers"}, "tavern graffiti did not send its handler-confirmed text field")
	menu._choose_action({"label": "Buy a rumour hint · 50 CR", "command": "tavern.rumour.get_hint", "mutating": true})
	menu._submit_form()
	_check(captured.size() == 15 and captured[14]["command"] == "tavern.rumour.get_hint" and captured[14]["data"].is_empty(), "paid rumour action did not confirm and send the empty server payload")
	menu.set_tavern_access(false)
	_check(not menu._categories().has("TAVERN") and menu._active_category != "TAVERN", "leaving the Tavern left its commands exposed")
	menu.set_activity_history(["Maintenance · Scheduled in ten minutes."])
	menu._choose_action({"local_activity": true})
	_check(captured.size() == 15, "opening recent event history emitted a server command")
	_check(menu._result_text.text == "Maintenance · Scheduled in ten minutes.", "recent event history did not show the sanitized event summary")
	menu._choose_action({"local_help": true})
	_check(captured.size() == 15, "opening the field guide emitted a server command")
	_check(menu._result_text.text.contains("Actions are discrete requests") and menu._result_text.text.contains("screen position of a marker is decorative"), "field guide omitted the authoritative command and decorative-coordinate rules")
	menu._choose_action({"label": "Jettison cargo", "command": "trade.jettison", "mutating": true, "form_notice": "Permanently destroys cargo and consumes one turn.", "fields": [["commodity", "text", "Commodity", "ore"], ["quantity", "integer", "Quantity", "1"]]})
	var jettison_notice_shown := false
	for form_child in menu._inline_form_content.get_children():
		if form_child is Label and (form_child as Label).text.contains("consumes one turn"):
			jettison_notice_shown = true
	_check(jettison_notice_shown, "jettison form did not explain cargo loss and turn cost")
	menu._form_fields["commodity"].text = "ore"
	menu._form_fields["quantity"].text = "3"
	menu._submit_form()
	_check(captured.size() == 16 and captured[15]["command"] == "trade.jettison", "handler-compatible cargo jettison command was not submitted")
	if captured.size() > 14:
		_check(captured[15]["data"] == {"commodity": "ore", "quantity": 3} and captured[15]["mutating"], "cargo jettison did not use the implemented commodity/quantity contract")
	menu._snapshot["freshness"] = {"sector": "fresh"}
	var navigation_actions: Array = CommandMenu.COMMANDS.get("NAVIGATION", [])
	var route_action: Dictionary = {}
	for candidate in navigation_actions:
		if str(candidate.get("command", "")) == "move.autopilot.start":
			route_action = candidate
	_check(not route_action.is_empty(), "navigation menu does not expose the implemented route planner")
	menu._choose_action(route_action)
	(menu._form_fields["to_sector_id"] as LineEdit).text = "42"
	menu._submit_form()
	_check(captured.size() == 17 and captured[16]["command"] == "move.autopilot.start", "route planner did not use the implemented compatible command")
	if captured.size() > 15:
		_check(captured[16]["data"] == {"to_sector_id": 42} and captured[16]["mutating"], "route planner did not mark the saved-route update as mutating")
	var autopilot_status_action: Dictionary = {}
	for candidate in navigation_actions:
		if str(candidate.get("command", "")) == "move.autopilot.status":
			autopilot_status_action = candidate
	_check(not autopilot_status_action.is_empty(), "navigation menu does not expose the implemented autopilot status query")
	menu._choose_action(autopilot_status_action)
	_check(captured.size() == 18 and captured[17]["command"] == "move.autopilot.status" and captured[17]["data"].is_empty() and not captured[17]["mutating"], "autopilot status did not issue the empty read-only command")
	var expected_controls := [
		{"label": "Autopilot · stop at next sector", "command": "move.autopilot.control", "data": {"action": "stop_at_next"}},
		{"label": "Autopilot · continue route", "command": "move.autopilot.control", "data": {"action": "continue"}},
		{"label": "Autopilot · express mode", "command": "move.autopilot.control", "data": {"action": "express"}},
		{"label": "Autopilot · stop saved route now", "command": "move.autopilot.stop", "data": {}},
	]
	for expected in expected_controls:
		var control_action: Dictionary = {}
		for candidate in navigation_actions:
			if str(candidate.get("label", "")) == str(expected["label"]):
				control_action = candidate
		_check(not control_action.is_empty(), "%s is not exposed in navigation controls" % str(expected["label"]))
		if control_action.is_empty():
			continue
		menu._choose_action(control_action)
		_check(menu._form_dialog.visible, "%s did not confirm its state-changing server request" % str(expected["label"]))
		menu._form_dialog.confirmed.emit()
		var sent: Dictionary = captured.back() if not captured.is_empty() else {}
		_check(sent.get("command") == expected["command"] and sent.get("data") == expected["data"] and sent.get("mutating", false), "%s sent a payload outside the documented autopilot contract" % str(expected["label"]))
	var warp_action: Dictionary = {}
	for candidate in navigation_actions:
		if str(candidate.get("command", "")) == "move.warp":
			warp_action = candidate
	_check(not warp_action.is_empty(), "navigation menu does not expose direct sector-number warp")
	_check(not warp_action.get("fields", []).is_empty() and str(warp_action["fields"][0][0]) == "to_sector_id", "numeric warp does not request the documented destination field")
	menu._choose_action(warp_action)
	(menu._form_fields["to_sector_id"] as LineEdit).text = "18"
	menu._submit_form()
	_check(captured.size() == 23 and captured[22]["command"] == "move.warp" and captured[22]["data"] == {"to_sector_id": 18} and captured[22]["mutating"], "numeric warp did not use the direct authoritative move command")
	menu._snapshot["disconnected"] = false
	menu._active_category = "COMPUTER"
	menu._render_actions()
	await process_frame
	_check(_action_button(menu, "Log out to login screen") != null, "logout was registered but unavailable from a player-facing menu")
	var session_commands: Array = CommandMenu.COMMANDS.get("SESSION", [])
	_check(session_commands.size() == 1 and session_commands[0].get("local_logout", false), "session category does not expose confirmed logout")
	menu._choose_action(session_commands[0])
	_check(menu._logout_dialog.visible, "logout did not require a confirmation step")
	menu._logout_dialog.confirmed.emit()
	_check(captured.size() == 24 and captured[23]["command"] == "auth.logout" and captured[23]["data"].is_empty(), "confirmed logout did not send the documented empty payload")
	var pinned_help := {"label": "Controls and command flow", "local_help": true}
	menu._pinned_actions.clear()
	menu._key_bindings.clear()
	menu._toggle_pin(pinned_help)
	_check(menu._categories().has("PINNED"), "pinning a command did not add the PINNED category")
	var help_key := menu._action_storage_key(pinned_help)
	menu._begin_shortcut_binding(help_key)
	var modified_key := InputEventKey.new()
	modified_key.pressed = true
	modified_key.keycode = KEY_K
	modified_key.ctrl_pressed = true
	_check(menu.capture_shortcut(modified_key) and menu._awaiting_binding_command == help_key and not menu._key_bindings.has(help_key), "shortcut binding accepted a modifier combination")
	var plain_key := InputEventKey.new()
	plain_key.pressed = true
	plain_key.keycode = KEY_H
	_check(menu.capture_shortcut(plain_key) and int(menu._key_bindings.get(help_key, 0)) == KEY_H, "pinned command did not accept a single-key binding")
	_check(menu.dispatch_shortcut(KEY_H) and menu._result_text.text.contains("COMMANDS AND SHORTCUTS"), "pinned keyboard shortcut did not run its local command")
	menu._choose_action(pinned_help)
	_check(menu._result_text.text.contains("Repair ship restores hull") and menu._result_text.text.contains("News feed shows published game headlines"), "field guide omitted ship service and news guidance")
	menu._toggle_pin(pinned_help)
	_check(not menu._categories().has("PINNED"), "unpinned command left an empty PINNED category")
	menu._selection.clear()
	menu._active_category = "COMPUTER"
	menu._render_actions()
	_check(_action_button(menu, "Help · controls and command flow") == null, "gear-only Help shortcut leaked into the Computer tab")
	_check(menu.invoke_local_action("Controls and command flow") and menu._result_text.text.contains("COMMANDS AND SHORTCUTS"), "gear Help shortcut did not open the field guide")
	var rename_button := _action_button(menu, "Rename ship")
	_check(rename_button != null and not rename_button.disabled, "supported ship rename stayed unavailable")
	var before_rename := captured.size()
	menu._choose_action({"label": "Rename ship", "command": "ship.rename", "fields": [["name", "text", "New ship name", ""]], "mutating": true})
	(menu._form_fields["name"] as LineEdit).text = "Aurora"
	menu._submit_form()
	_check(captured.size() == before_rename + 1 and captured.back()["command"] == "ship.rename" and captured.back()["data"] == {"name": "Aurora"}, "ship rename did not use the active-ship name contract")
	menu._active_category = "COMMUNICATIONS"
	menu._render_actions()
	var private_chat_button := _action_button(menu, "Private message")
	_check(private_chat_button != null and not private_chat_button.disabled, "supported private messaging stayed unavailable")
	var before_private_chat := captured.size()
	menu._choose_action({"label": "Private message", "command": "chat.send", "fields": [["to_player", "text", "Recipient player name", ""], ["message", "text", "Message", ""]], "mutating": true})
	(menu._form_fields["to_player"] as LineEdit).text = "Nova"
	(menu._form_fields["message"] as LineEdit).text = "Hello"
	menu._submit_form()
	_check(captured.size() == before_private_chat + 1 and captured.back()["command"] == "chat.send" and captured.back()["data"] == {"to_player": "Nova", "message": "Hello"}, "private chat did not use the corrected recipient contract")
	# Selected-ship context actions must preserve the authoritative owner ID when
	# the sector row supplies it; display names are only a server-supported
	# fallback for older/incomplete rows.
	menu._selection = {"kind": "ship", "name": "Target", "data": {"ship_id": 52, "owner_player_id": 17, "owner_name": "Renamed Captain"}}
	menu._choose_action({"label": "Private message", "command": "chat.send", "fixed": {"to_id": 17}, "fields": [["message", "text", "Message", ""]], "mutating": true})
	(menu._form_fields["message"] as LineEdit).text = "ID route"
	menu._submit_form()
	_check(captured.back()["command"] == "chat.send" and captured.back()["data"] == {"to_id": 17, "message": "ID route"}, "private chat did not preserve the authoritative owner ID")
	menu._active_category = "MAIL & SUBSCRIPTIONS"
	menu._render_actions()
	var send_mail_button := _action_button(menu, "Send mail")
	var delete_mail_button := _action_button(menu, "Delete mail")
	_check(send_mail_button != null and not send_mail_button.disabled and delete_mail_button != null and not delete_mail_button.disabled, "supported mail actions stayed unavailable")
	var before_mail := captured.size()
	menu._choose_action({"label": "Send mail", "command": "mail.send", "fields": [["to", "text", "Recipient name", ""], ["subject", "text", "Subject", ""], ["body", "text", "Message body", ""]], "mutating": true, "idempotency": true})
	(menu._form_fields["to"] as LineEdit).text = "Captain"
	(menu._form_fields["subject"] as LineEdit).text = "Hello"
	(menu._form_fields["body"] as LineEdit).text = "Meet at the dock"
	menu._submit_form()
	var mail_send_data: Dictionary = captured.back()["data"]
	_check(captured.size() == before_mail + 1 and captured.back()["command"] == "mail.send" and mail_send_data.get("to") == "Captain" and mail_send_data.get("subject") == "Hello" and mail_send_data.get("body") == "Meet at the dock" and typeof(mail_send_data.get("idempotency_key", null)) == TYPE_STRING and not str(mail_send_data.get("idempotency_key", "")).is_empty(), "mail send did not use the supported recipient and idempotency contract")
	menu._choose_action({"label": "Delete mail", "command": "mail.delete", "fields": [["mail_id", "integer", "Mail ID", ""]], "mutating": true})
	(menu._form_fields["mail_id"] as LineEdit).text = "42"
	menu._submit_form()
	_check(captured.size() == before_mail + 2 and captured.back()["command"] == "mail.delete" and captured.back()["data"] == {"mail_id": 42}, "mail delete did not use the supported mail_id contract")
	var add_subscription_button := _action_button(menu, "Add subscription")
	var remove_subscription_button := _action_button(menu, "Remove subscription")
	_check(add_subscription_button != null and not add_subscription_button.disabled and remove_subscription_button != null and not remove_subscription_button.disabled, "documented subscription actions were disabled")
	menu._active_category = "TRADING"
	menu._render_actions()
	await process_frame
	var insurance_list_button := _action_button(menu, "List hull insurance policies")
	var insurance_buy_button := _action_button(menu, "Buy hull insurance policy")
	var insurance_claim_button := _action_button(menu, "File server-created insurance claim")
	_check(insurance_list_button != null and not insurance_list_button.disabled and insurance_buy_button != null and not insurance_buy_button.disabled and insurance_claim_button != null and not insurance_claim_button.disabled, "implemented insurance workflows stayed unavailable")
	var insurance_actions: Array = CommandMenu.COMMANDS.get("NEWS & RECORDS", [])
	var insurance_buy_action: Dictionary = {}
	var insurance_claim_action: Dictionary = {}
	for candidate in insurance_actions:
		if str(candidate.get("command", "")) == "insurance.policies.buy": insurance_buy_action = candidate
		if str(candidate.get("command", "")) == "insurance.claim.file": insurance_claim_action = candidate
	var before_insurance := captured.size()
	menu._choose_action(insurance_buy_action)
	(menu._form_fields["subject_id"] as LineEdit).text = "42"
	(menu._form_fields["duration"] as LineEdit).text = "3600"
	(menu._form_fields["premium"] as LineEdit).text = "10"
	(menu._form_fields["payout"] as LineEdit).text = "500"
	(menu._form_fields["fund_id"] as LineEdit).text = "3"
	menu._submit_form()
	_check(captured.size() == before_insurance + 1 and captured.back()["command"] == "insurance.policies.buy" and captured.back()["data"] == {"subject_type": "ship", "subject_id": 42, "duration": 3600, "premium": 10, "payout": 500, "fund_id": 3}, "insurance purchase form did not emit the hull-only V3 request")
	menu._choose_action(insurance_claim_action)
	(menu._form_fields["claim_id"] as LineEdit).text = "9"
	(menu._form_fields["event_id"] as LineEdit).text = "destruction-17"
	(menu._form_fields["amount"] as LineEdit).text = "500"
	menu._submit_form()
	_check(captured.size() == before_insurance + 2 and captured.back()["command"] == "insurance.claim.file" and captured.back()["data"] == {"claim_id": 9, "event_id": "destruction-17", "amount": 500}, "insurance claim form did not emit the documented request")
	var count_before_unavailable := captured.size()
	menu._choose_action({"label": "Synthetic unavailable action", "unavailable_reason": "test unavailable"})
	_check(captured.size() == count_before_unavailable, "unavailable action emitted a server command")
	menu._choose_action({"label": "Add subscription", "unavailable_reason": "subscribe contract mismatch"})
	_check(captured.size() == count_before_unavailable, "unavailable subscription emitted a server command")
	var routes_action: Dictionary = {}
	for candidate in CommandMenu.COMMANDS.get("COMPUTER", []):
		if str(candidate.get("command", "")) == "player.computer.recommend_routes":
			routes_action = candidate
	menu._choose_action(routes_action)
	(menu._form_fields["max_hops_between"] as LineEdit).text = "7"
	(menu._form_fields["limit"] as LineEdit).text = "4"
	menu._submit_form()
	_check(captured.size() == count_before_unavailable + 1 and captured.back()["data"] == {"max_hops_between": 7, "require_two_way": 0, "limit": 4}, "route recommendation request omitted or misformatted its optional two-way filter")
	var display := menu._format_result({"credits": 0, "session_token": "secret", "cargo": [{"commodity": "ORE", "quantity": 1}]})
	_check(display.contains("Credits: 0"), "legitimate zero was not displayed")
	_check(not display.contains("secret") and not display.contains("session token"), "sensitive result data entered player output")
	var ship_inspection := menu.format_result("Inspect ship details", {"ship": {"ship_id": 1, "name": "Used Scout Marauder", "is_derelict": 0}})
	_check(ship_inspection.contains("Derelict ship: No"), "ship inspection did not explain a numeric false derelict flag in plain language")
	_check(not ship_inspection.contains("Is derelict: 0"), "ship inspection exposed the raw numeric derelict flag")
	var derelict_inspection := menu.format_result("Inspect ship details", {"ship": {"ship_id": 2, "name": "Derelict", "is_derelict": true}})
	_check(derelict_inspection.contains("Derelict ship: Yes"), "ship inspection did not explain a true derelict flag in plain language")
	var news_text := menu.format_result("News feed", {"articles": [{"headline": "Frontier Trade", "category": "market", "timestamp": "2026-09-27", "body": "Ports report increased demand."}]})
	_check(news_text.contains("Frontier Trade · market · 2026-09-27") and news_text.contains("Ports report increased demand."), "news feed was not rendered as readable article content")
	_check(menu.format_result("News feed", {"articles": []}) == "No news articles are available.", "empty news response was not explained clearly")
	var notice_text := menu.format_result("Notices", {"items": [{"title": "Beacon alert", "body": "Traffic ahead", "scope": "sector", "seen_at": null}]})
	_check(notice_text.contains("[NEW] Beacon alert · sector") and notice_text.contains("Traffic ahead"), "notice list was not rendered with read state and message")
	_check(menu.format_result("Notices", {"items": []}) == "No current notices.", "empty notice response was not explained clearly")
	var bounty_action: Dictionary = {}
	for candidate in CommandMenu.COMMANDS.get("COMMUNICATIONS", []):
		if str(candidate.get("command", "")) == "bounty.list":
			bounty_action = candidate
	_check(not bounty_action.is_empty() and bounty_action.get("fixed", {}) == {}, "read-only bounty board was not exposed through communications")
	var bounty_text := menu.format_result("Active bounties", {"bounties": [{"bounty_id": 19, "target_id": 7, "target_name": "Ranger", "reward": 2500}]})
	_check(bounty_text.contains("#19 · Ranger · 2500 CR"), "authoritative bounty row was not presented")
	_check(menu.format_result("Active bounties", {"bounties": []}) == "There are no active bounties.", "empty bounty response was not explained")
	var police_status_action: Dictionary = {}
	var police_bribe_action: Dictionary = {}
	var police_surrender_action: Dictionary = {}
	for candidate in CommandMenu.COMMANDS.get("COMPUTER", []):
		match str(candidate.get("command", "")):
			"police.status": police_status_action = candidate
			"police.bribe": police_bribe_action = candidate
			"police.surrender": police_surrender_action = candidate
	_check(not police_status_action.is_empty() and police_status_action.get("fixed", {}) == {}, "current police status was not exposed as a read-only current-context query")
	_check(police_bribe_action.get("mutating", false) and police_bribe_action.get("fields", [])[0][0] == "amount", "bribe control did not require the player's amount and mark the command as mutating")
	_check(police_surrender_action.get("mutating", false) and police_surrender_action.get("fixed", {}) == {}, "surrender control was not marked for confirmation")
	var police_status_text := menu.format_result("Police status", {"cluster_id": 4, "suspicion": 2, "wanted_level": 1, "banned": false})
	_check(police_status_text.contains("Suspicion: 2") and police_status_text.contains("Banned: false"), "police status did not show authoritative incident values")
	var police_outcome := menu.format_result("Offer a bribe", {"data": {"message": "Bribe accepted.", "suspicion_after": 0, "wanted_level_after": 0}})
	_check(police_outcome.contains("Bribe accepted.") and police_outcome.contains("Wanted level: 0"), "police outcome did not show the server result")
	var trade_sell_action: Dictionary = {}
	var trade_accept_action: Dictionary = {}
	for candidate in CommandMenu.COMMANDS.get("COMMUNICATIONS", []):
		if str(candidate.get("label", "")) == "Create sell offer":
			trade_sell_action = candidate
		if str(candidate.get("command", "")) == "trade.accept":
			trade_accept_action = candidate
	_check(trade_sell_action.get("command", "") == "trade.offer" and trade_sell_action.get("fixed", {}).get("mode", "") == "sell" and trade_sell_action.get("idempotency", false), "sell offer does not use the documented request and retry key")
	menu._choose_action(trade_sell_action)
	menu._form_fields["to_player_id"].text = "8"
	menu._form_fields["commodity"].text = "ORE"
	menu._form_fields["quantity"].text = "2"
	menu._form_fields["price"].text = "0"
	var offer_count := captured.size()
	menu._submit_form()
	_check(captured.size() == offer_count + 1 and captured.back()["command"] == "trade.offer", "player sell offer did not submit")
	if captured.size() > offer_count:
		_check(captured.back()["data"].get("mode") == "sell" and captured.back()["data"].get("price") == 0 and str(captured.back()["data"].get("idempotency_key", "")).length() > 0, "sell offer fields or idempotency key were not sent canonically")
	_check(trade_accept_action.get("mutating", false) and trade_accept_action.get("fields", [])[0][0] == "offer_id", "offer acceptance did not require a server-issued offer ID")
	var notice_ack_action: Dictionary = {}
	for candidate in CommandMenu.COMMANDS.get("COMMUNICATIONS", []):
		if str(candidate.get("command", "")) == "notice.ack":
			notice_ack_action = candidate
	_check(notice_ack_action.get("mutating", false) and not notice_ack_action.has("fixed"), "notice acknowledgement did not require a specific server-listed notice ID")
	var notice_ack_count := captured.size()
	menu._choose_action(notice_ack_action)
	if not notice_ack_action.is_empty():
		menu._form_fields["notice_id"].text = "72"
		menu._submit_form()
	_check(captured.size() == notice_ack_count + 1 and captured.back()["command"] == "notice.ack" and captured.back()["data"] == {"notice_id": 72} and captured.back()["mutating"], "notice acknowledgement did not send the selected notice ID as a mutation")
	var repair_action: Dictionary = {}
	for candidate in CommandMenu.COMMANDS.get("COMPUTER", []):
		if str(candidate.get("command", "")) == "ship.repair":
			repair_action = candidate
	_check(not repair_action.is_empty(), "ship computer does not expose ship repair")
	menu._snapshot = {"authenticated": true, "disconnected": false, "hud": {"sector_id": 17}, "freshness": {"sector": "fresh"}, "ship": {"ported": 0}, "sector": {"ports": [{"id": 55, "type": 9}]}}
	menu._selection.clear()
	menu._active_category = "COMPUTER"
	menu._render_actions()
	await process_frame
	var repair_button := _action_button(menu, "Repair ship at shipyard")
	_check(repair_button != null and repair_button.disabled, "ship repair was available without a shipyard dock")
	menu._snapshot["ship"] = {"ported": 55}
	menu.set_confirmed_port_context({"port": {"id": 55, "type": 9, "sector": 17}}, 17)
	menu._render_actions()
	await process_frame
	repair_button = _action_button(menu, "Repair ship at shipyard")
	_check(repair_button != null and not repair_button.disabled, "ship repair stayed unavailable at a confirmed shipyard")
	var before_repair := captured.size()
	menu._choose_action(repair_action)
	_check(menu._form_dialog.visible, "ship repair did not present its explicit action confirmation")
	menu._submit_form()
	_check(captured.size() == before_repair + 1 and captured.back()["command"] == "ship.repair" and captured.back()["data"].is_empty() and captured.back()["mutating"], "ship repair did not send the server-supported empty request")
	var password_action: Dictionary = {}
	for candidate in CommandMenu.COMMANDS.get("SETTINGS & NOTES", []):
		if str(candidate.get("command", "")) == "auth.change_password":
			password_action = candidate
	_check(not password_action.is_empty(), "settings do not expose the server-supported password change")
	menu._choose_action(password_action)
	_check((menu._form_fields["old_password"] as LineEdit).secret and (menu._form_fields["new_password"] as LineEdit).secret and (menu._form_fields["confirm_password"] as LineEdit).secret, "password fields are not masked")
	(menu._form_fields["old_password"] as LineEdit).text = "qa-old-ephemeral"
	(menu._form_fields["new_password"] as LineEdit).text = "qa-new-ephemeral-a"
	(menu._form_fields["confirm_password"] as LineEdit).text = "qa-new-ephemeral-b"
	var old_password_field: LineEdit = menu._form_fields["old_password"]
	var new_password_field: LineEdit = menu._form_fields["new_password"]
	var before_password_change := captured.size()
	menu._submit_form()
	_check(captured.size() == before_password_change, "mismatched password confirmation reached the server")
	(menu._form_fields["confirm_password"] as LineEdit).text = "qa-new-ephemeral-a"
	menu._submit_form()
	_check(captured.size() == before_password_change + 1, "matching password confirmation did not submit")
	if captured.size() > before_password_change:
		var password_request: Dictionary = captured.back()
		_check(password_request["command"] == "auth.change_password" and password_request["mutating"], "password change used the wrong command or was not marked mutating")
		_check(password_request["data"].keys().size() == 2 and password_request["data"].has("old_password") and password_request["data"].has("new_password"), "password confirmation leaked into or altered the published request fields")
		_check(not password_request["data"].has("confirm_password") and old_password_field.text.is_empty() and new_password_field.text.is_empty(), "password values remained in the form after submission")
	var before_corporation_actions := captured.size()
	menu._choose_action({"label": "Member roster", "command": "corp.roster", "context_player_corp_id": true})
	_check(captured.size() == before_corporation_actions, "corporation roster guessed a missing corporation ID")
	menu._snapshot["player"] = {"corp_id": 10}
	menu._snapshot["freshness"] = {"sector": "fresh"}
	menu._choose_action({"label": "Member roster", "command": "corp.roster", "context_player_corp_id": true})
	_check(captured.size() == before_corporation_actions + 1 and captured.back()["command"] == "corp.roster", "corporation roster action did not emit")
	if captured.size() > before_corporation_actions:
		_check(captured.back()["data"] == {"corp_id": 10}, "corporation roster did not use confirmed player corp_id")
	menu._active_category = "CORPORATION"
	menu._snapshot["player"] = {}
	menu._render_actions()
	_check(not menu._categories().has("CORPORATION") and _action_button(menu, "Treasury balance") == null, "corporation actions were exposed without membership")
	menu._snapshot["player"] = {"corp_id": 10}
	menu._rebuild_categories()
	menu._render_actions()
	await process_frame
	var treasury_button := _action_button(menu, "Treasury balance")
	_check(treasury_button != null and not treasury_button.disabled, "corporation treasury action stayed disabled for a member")
	menu._active_category = "PLANET"
	menu._selection = {"kind": "planet", "name": "Nereid", "data": {"planet_id": 19}}
	menu._snapshot["hud"]["sector_id"] = 17
	menu._render_actions()
	var attack_planet_button := _action_button(menu, "Attack this planet")
	_check(attack_planet_button != null and not attack_planet_button.disabled, "listed non-FedSpace planet attack was not available")
	menu._choose_action({"label": "Attack this planet", "command": "combat.attack_planet", "context_id": "planet_id", "mutating": true, "fields": [["enslave_colonists", "boolean", "Enslave colonists", "false"]]})
	if menu._form_fields.get("enslave_colonists") is CheckBox:
		(menu._form_fields["enslave_colonists"] as CheckBox).button_pressed = true
	menu._submit_form()
	_check(captured.size() == before_corporation_actions + 2 and captured.back()["data"] == {"planet_id": 19, "enslave_colonists": true}, "planet attack did not dispatch the selected planet and enslavement choice")
	menu._snapshot["hud"]["sector_id"] = 5
	menu._render_actions()
	await process_frame
	attack_planet_button = _action_button(menu, "Attack this planet")
	_check(attack_planet_button != null and not attack_planet_button.disabled, "planet attack was locally blocked in FedSpace instead of using the server contract")
	menu._snapshot["hud"]["sector_id"] = 17
	menu._selection["data"] = {"planet_id": 1}
	menu._render_actions()
	await process_frame
	attack_planet_button = _action_button(menu, "Attack this planet")
	_check(attack_planet_button != null and not attack_planet_button.disabled, "planet attack was locally blocked against Terra instead of using the server contract")
	menu._active_category = "COMPUTER"
	menu._choose_action({"label": "Ferengi traders and open offers", "command": "ferengi.traders", "fixed": {}})
	_check(captured.size() == before_corporation_actions + 3 and captured.back()["command"] == "ferengi.traders" and captured.back()["data"].is_empty(), "Ferengi trader listing did not use the published current-sector read command")
	menu._choose_action({"label": "Accept Ferengi offer", "command": "ferengi.deal.accept", "fields": [["deal_id", "integer", "Deal ID", ""]], "mutating": true})
	(menu._form_fields["deal_id"] as LineEdit).text = "91"
	menu._submit_form()
	_check(captured.size() == before_corporation_actions + 4 and captured.back()["command"] == "ferengi.deal.accept" and captured.back()["data"] == {"deal_id": 91} and captured.back()["mutating"], "Ferengi acceptance did not send the entered deal ID")
	menu._choose_action({"label": "Reject Ferengi offer", "command": "ferengi.deal.reject", "fields": [["deal_id", "integer", "Deal ID", ""]], "mutating": true})
	(menu._form_fields["deal_id"] as LineEdit).text = "92"
	menu._submit_form()
	_check(captured.size() == before_corporation_actions + 5 and captured.back()["command"] == "ferengi.deal.reject" and captured.back()["data"] == {"deal_id": 92} and captured.back()["mutating"], "Ferengi rejection did not send the entered deal ID")
	menu._choose_action({"label": "Create corporation", "command": "corp.create", "mutating": true, "fields": [["name", "text", "Corporation name", ""]]})
	(menu._form_fields["name"] as LineEdit).text = "Nova"
	menu._submit_form()
	_check(captured.size() == before_corporation_actions + 6 and captured.back()["data"] == {"name": "Nova"}, "corporation create included fields outside the published request schema")
	menu._active_category = "MAIL & SUBSCRIPTIONS"
	menu._render_actions()
	var add_subscription_button_again := _action_button(menu, "Add subscription")
	var remove_subscription_button_again := _action_button(menu, "Remove subscription")
	_check(add_subscription_button_again != null and not add_subscription_button_again.disabled, "documented subscription add remained unavailable")
	_check(remove_subscription_button_again != null and not remove_subscription_button_again.disabled, "documented subscription removal remained unavailable")
	menu._choose_action({"label": "Add subscription", "command": "subscribe.add", "fields": [["topic", "text", "Topic pattern", ""]], "mutating": true})
	(menu._form_fields["topic"] as LineEdit).text = "sector.*"
	menu._submit_form()
	_check(captured.back().get("command") == "subscribe.add" and captured.back().get("data") == {"topic": "sector.*"}, "subscription add did not send the canonical topic field")
	menu._choose_action({"label": "Remove subscription", "command": "subscribe.remove", "fields": [["topic", "text", "Topic", ""]], "mutating": true})
	(menu._form_fields["topic"] as LineEdit).text = "sector.42"
	menu._submit_form()
	_check(captured.back().get("command") == "subscribe.remove" and captured.back().get("data") == {"topic": "sector.42"}, "subscription removal did not send the canonical topic field")
	menu._selection = {"kind": "ship", "name": "Unidentified vessel", "data": {"ship_id": 61}}
	menu._active_category = "SHIP"
	menu._render_actions()
	var inspect_action_button := _action_button(menu, "Inspect ship details")
	_check(inspect_action_button != null and not inspect_action_button.disabled, "selected ship inspection stayed unavailable despite the server contract")
	var before_inspect := captured.size()
	menu._choose_action({"label": "Inspect ship details", "command": "ship.inspect", "context_id": "ship_id"})
	_check(captured.size() == before_inspect + 1 and captured.back()["command"] == "ship.inspect" and captured.back()["data"] == {"ship_id": 61}, "ship inspection did not bind the selected ship ID")
	var transfer_button := _action_button(menu, "Transfer cargo to this ship")
	_check(transfer_button != null and not transfer_button.disabled, "cargo transfer stayed unavailable for a selected ship")
	menu._choose_action({"label": "Transfer cargo to this ship", "command": "ship.transfer_cargo", "context_id": "target_ship_id", "fields": [["commodity_id", "integer", "Commodity ID", ""], ["quantity", "integer", "Quantity", "1"]], "mutating": true})
	(menu._form_fields["commodity_id"] as LineEdit).text = "2"
	(menu._form_fields["quantity"] as LineEdit).text = "3"
	menu._submit_form()
	_check(captured.back()["command"] == "ship.transfer_cargo" and captured.back()["data"] == {"commodity_id": 2, "quantity": 3, "target_ship_id": 61}, "cargo transfer did not bind target ship and canonical fields")
	var transfer_ship_action := {"label": "Transfer this ship", "command": "ship.transfer", "context_id": "ship_id", "fields": [["target_player_id", "integer", "Recipient player ID", ""]], "mutating": true}
	menu._choose_action(transfer_ship_action)
	(menu._form_fields["target_player_id"] as LineEdit).text = "42"
	menu._submit_form()
	_check(captured.back()["command"] == "ship.transfer" and captured.back()["data"] == {"ship_id": 61, "target_player_id": 42}, "ship transfer did not bind authoritative ship and recipient IDs")
	menu._snapshot["hud"] = {"ship_id": "61"}
	menu._selection = {"kind": "ship", "name": "Unidentified vessel", "data": {"ship_id": 61}}
	menu._active_category = "SHIP"
	menu._render_actions()
	var transfer_ship_button := _action_button(menu, "Transfer this ship")
	_check(transfer_ship_button != null and not transfer_ship_button.disabled, "published ship transfer stayed unavailable for a selected ship with an authoritative ID")
	menu._active_category = "COMPUTER"
	menu._render_actions()
	var roster_transfer_button := _action_button(menu, "Transfer owned ship by roster ID")
	_check(roster_transfer_button != null and not roster_transfer_button.disabled, "roster-driven ship transfer was not exposed")
	menu.set_owned_ship_roster({"ships": [{"ship_id": 88, "name": "Roster ship", "active": false}]})
	menu._choose_action({"label": "Transfer owned ship by roster ID", "command": "ship.transfer", "fields": [["ship_id", "integer", "Ship ID from owned ship roster", ""], ["target_player_id", "integer", "Recipient player ID", ""]], "mutating": true})
	(menu._form_fields["ship_id"] as LineEdit).text = "88"
	(menu._form_fields["target_player_id"] as LineEdit).text = "42"
	menu._submit_form()
	_check(captured.back()["command"] == "ship.transfer" and captured.back()["data"] == {"ship_id": 88, "target_player_id": 42}, "roster-driven ship transfer did not send canonical ownership IDs")
	_check(menu._authoritative_positive_id(menu._snapshot["hud"]["ship_id"]) == 0, "malformed active-ship identity was accepted as authoritative")
	_check(menu._authoritative_selection_id({"ship_id": 61, "id": 61.0}) == null, "malformed ship identity alias authorized a lifecycle selection")
	_check(menu._authoritative_selection_id({"ship_id": 61, "id": 62}) == null, "contradictory ship identity aliases authorized a lifecycle selection")
	menu._active_category = "COMPUTER"
	menu._render_actions()
	var rankings_button := _action_button(menu, "Player rankings")
	_check(rankings_button != null and not rankings_button.disabled, "authoritative player rankings stayed unavailable")
	menu._choose_action({"label": "Player rankings", "command": "player.rankings", "fixed": {"by": "net_worth", "limit": 10}})
	_check(captured.back()["command"] == "player.rankings" and captured.back()["data"] == {"by": "net_worth", "limit": 10}, "player rankings did not use the authoritative ranking request")
	menu._active_category = "TRADING"
	menu._render_actions()
	await process_frame
	var upgrade_button := _action_button(menu, "Ship equipment upgrade · unavailable")
	_check(upgrade_button != null and upgrade_button.disabled, "ship equipment upgrade was presented without an authoritative catalogue")
	var before_upgrade := captured.size()
	if upgrade_button != null:
		upgrade_button.pressed.emit()
	_check(captured.size() == before_upgrade, "uncatalogued ship equipment upgrade emitted a request")
	menu._snapshot["ship"] = {"id": 88, "onplanet": 1}
	menu._snapshot["player"] = {"ship_id": 88, "last_planet_id": 19}
	menu._selection = {"kind": "planet", "name": "Landed planet", "data": {"planet_id": 19}}
	menu._active_category = "PLANET"
	menu._render_actions()
	await process_frame
	var citadel_button := _action_button(menu, "Build planet citadel")
	_check(citadel_button != null and not citadel_button.disabled, "planet citadel action stayed unavailable while landed")
	var starport_construct_button := _action_button(menu, "Construct StarPort")
	_check(starport_construct_button != null and not starport_construct_button.disabled, "StarPort construction action stayed unavailable on the confirmed landed planet")
	var before_starport_construct := captured.size()
	menu._choose_action({"label": "Construct StarPort", "command": "planet.port.construct", "context_id": "planet_id", "fields": [["port_class", "integer", "Trading class (1–8)", "1"]], "mutating": true, "idempotency": true})
	if menu._form_fields.has("port_class"):
		(menu._form_fields["port_class"] as LineEdit).text = "8"
		menu._submit_form()
	_check(captured.size() == before_starport_construct + 1 and captured.back().get("command") == "planet.port.construct", "StarPort construction menu did not dispatch the server command")
	if captured.size() > before_starport_construct:
		var construction_data: Dictionary = captured.back().get("data", {})
		_check(construction_data.get("planet_id") == 19 and construction_data.get("port_class") == 8, "StarPort construction did not use the confirmed planet ID and selected class")
		_check(typeof(construction_data.get("idempotency_key", null)) == TYPE_STRING and not str(construction_data.get("idempotency_key", "")).is_empty(), "StarPort construction omitted its idempotency key")
	menu._choose_action({"label": "Allocate planet colonists", "command": "planet.colonists.allocate", "context_id": "planet_id", "fields": [["ore", "integer", "Ore colonists", "0"], ["organics", "integer", "Organics colonists", "0"], ["equipment", "integer", "Equipment colonists", "0"]], "mutating": true})
	(menu._form_fields["ore"] as LineEdit).text = "4"
	(menu._form_fields["organics"] as LineEdit).text = "2"
	(menu._form_fields["equipment"] as LineEdit).text = "1"
	menu._submit_form()
	_check(captured.back()["command"] == "planet.colonists.allocate" and captured.back()["data"] == {"planet_id": 19, "ore": 4, "organics": 2, "equipment": 1}, "planet colonist allocation did not use canonical landed-planet fields")
	menu._selection = {"kind": "planet", "name": "Typed-ID planet", "data": {"id": null, "planet_id": 20}}
	menu._choose_action({"label": "Land on planet", "command": "planet.land", "context_id": "planet_id", "mutating": true})
	_check(captured.back()["command"] == "planet.land" and captured.back()["data"] == {"planet_id": 20}, "planet landing did not fall back to the typed authoritative ID when the primary ID was null")
	menu._selection = {"kind": "planet", "name": "Explicit-ID planet", "data": {"id": 18, "planet_id": 20}}
	menu._choose_action({"label": "Land on planet", "command": "planet.land", "context_id": "planet_id", "mutating": true})
	_check(captured.back()["command"] == "planet.land" and captured.back()["data"] == {"planet_id": 20}, "planet landing preferred the legacy ID over the explicit planet_id")
	var before_malformed_selection := captured.size()
	menu._selection = {"kind": "planet", "name": "Malformed-ID planet", "data": {"planet_id": true}}
	menu._choose_action({"label": "Land on planet", "command": "planet.land", "context_id": "planet_id", "mutating": true})
	_check(captured.size() == before_malformed_selection, "boolean planet metadata was coerced into an RPC target")
	menu._selection = {"kind": "planet", "name": "Explicit malformed-ID planet", "data": {"planet_id": "77", "id": 20}}
	menu._choose_action({"label": "Land on planet", "command": "planet.land", "context_id": "planet_id", "mutating": true})
	_check(captured.size() == before_malformed_selection, "explicit malformed planet metadata fell back to a legacy RPC target")
	menu._selection = {"kind": "ship", "name": "Malformed-ID ship", "data": {"ship_id": 61.5}}
	menu._choose_action({"label": "Inspect ship details", "command": "ship.inspect", "context_id": "ship_id"})
	_check(captured.size() == before_malformed_selection, "floating-point ship metadata was coerced into an RPC target")
	var chat_display := menu.format_result("Chat history", {"messages": [
		{"sender_name": "Nova", "recipient_name": "Captain", "message": "Meet at the dock", "sent_at": "now"},
		null,
	]})
	_check(chat_display.contains("Nova -> Captain: Meet at the dock"), "chat history did not render the authoritative message")
	_check(menu.format_result("Chat history", {"messages": [null, "malformed"]}) == "No chat history yet.", "malformed chat history did not produce the empty state")
	var inbox_display := menu.format_result("Mail inbox", {"items": [
		{"id": 44, "sender_name": "Nova", "subject": "Welcome", "read_at": null},
		{"id": true, "subject": "Do not display"},
	]})
	_check(inbox_display.contains("[NEW] #44") and not inbox_display.contains("Do not display"), "mail inbox did not enforce authoritative message IDs")
	_check(menu.format_result("Mail inbox", {"items": []}) == "Inbox is empty.", "empty mail inbox did not produce the empty state")
	var mail_display := menu.format_result("Read mail by ID", {"id": 44, "sender_name": "Nova", "subject": "Welcome", "body": "Meet at the dock"})
	_check(mail_display.contains("Mail #44") and mail_display.contains("Meet at the dock"), "mail read did not render the authoritative message body")
	_check(menu.format_result("Read mail by ID", {"id": "44", "body": "forged"}).contains("no authoritative message ID"), "mail read accepted a schema-mismatched ID")
	var bank_order_action: Dictionary = {}
	for candidate in CommandMenu.COMMANDS.get("FINANCES", []):
		if str(candidate.get("command", "")) == "bank.orders.create":
			bank_order_action = candidate
	_check(not bank_order_action.is_empty(), "finances menu does not expose standing-order creation")
	if not bank_order_action.is_empty():
		menu._choose_action(bank_order_action)
		_check(menu._form_fields.has("recipient_player_id") and menu._form_fields.has("time_utc") and menu._form_fields.has("weekday") and menu._form_fields.has("day_of_month"), "standing-order form does not expose the published schedule fields")
		menu._form_fields["recipient_player_id"].text = "43"
		menu._form_fields["amount"].text = "250"
		menu._form_fields["frequency"].text = "weekly"
		menu._form_fields["time_utc"].text = "08:15"
		menu._form_fields["weekday"].text = "7"
		menu._form_fields["day_of_month"].text = ""
		var before_bank_order := captured.size()
		menu._submit_form()
		_check(captured.size() == before_bank_order + 1 and captured.back()["command"] == "bank.orders.create", "valid weekly standing-order form did not dispatch")
		if captured.size() > before_bank_order:
			_check(captured.back()["data"] == {"recipient_player_id": 43, "amount": 250, "frequency": "weekly", "time_utc": "08:15", "weekday": 7}, "weekly form did not emit the exact V3 field names and ISO weekday")
		menu._choose_action(bank_order_action)
		menu._form_fields["recipient_player_id"].text = "43"
		menu._form_fields["amount"].text = "250"
		menu._form_fields["frequency"].text = "daily"
		menu._form_fields["time_utc"].text = "08:15"
		menu._form_fields["weekday"].text = ""
		menu._form_fields["day_of_month"].text = ""
		var before_daily_order := captured.size()
		menu._submit_form()
		_check(captured.size() == before_daily_order + 1 and captured.back()["data"] == {"recipient_player_id": 43, "amount": 250, "frequency": "daily", "time_utc": "08:15"}, "daily form included conditional schedule fields or omitted required V3 fields")
	menu._snapshot["freshness"] = {"sector": "fresh"}
	var transwarp_action: Dictionary = {}
	for candidate in CommandMenu.COMMANDS.get("NAVIGATION", []):
		if str(candidate.get("command", "")) == "move.transwarp":
			transwarp_action = candidate
	_check(not transwarp_action.is_empty(), "navigation menu does not expose transwarp")
	if not transwarp_action.is_empty():
		menu._choose_action(transwarp_action)
		menu._form_fields["to_sector_id"].text = "10"
		var before_transwarp := captured.size()
		menu._submit_form()
		_check(captured.size() == before_transwarp + 1 and captured.back()["command"] == "move.transwarp" and captured.back()["data"] == {"to_sector_id": 10}, "Godot transwarp UI did not send the documented destination request")
	menu.queue_free()
	await process_frame
	if failures.is_empty():
		print("Godot command menu tests: %d checks passed" % checks)
		quit(0)
	else:
		for failure in failures:
			push_error(failure)
		quit(1)

func _check(condition: bool, message: String) -> void:
	checks += 1
	if not condition:
		failures.append(message)

func _action_button(menu, label: String) -> Button:
	for child in menu._action_list.get_children():
		var found := _find_button(child, label)
		if found != null:
			return found
	return null

func _find_button(node: Node, label: String) -> Button:
	if node is Button and (node as Button).text == label:
		return node as Button
	for child in node.get_children():
		var found := _find_button(child, label)
		if found != null:
			return found
	return null
