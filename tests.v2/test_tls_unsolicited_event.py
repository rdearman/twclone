"""Live TLS regression: a server-pushed event must preserve its target stream.

Run against a disposable TLS-enabled TWClone server with HOST, PORT and
TLS_CA_FILE set. The test creates ordinary player accounts and uses only the
public protocol; it does not require a sysop account or direct database access.
"""
import os
import secrets
import time

from twclient import TWClient


def _client():
    return TWClient(
        host=os.getenv("HOST", "localhost"),
        port=int(os.getenv("PORT", "12483")),
        use_tls=True,
        tls_ca_file=os.environ["TLS_CA_FILE"],
        timeout=10,
    )


def _request(client, command, data=None):
    payload = {"command": command}
    if data is not None:
        payload["data"] = data
    client.send_json(payload)
    return client.recv_next_non_notice(timeout=10)


def _player_sector(client):
    reply = _request(client, "player.my_info")
    if reply.get("status") != "ok":
        raise AssertionError(f"player.my_info failed: {reply}")
    return int(reply["data"]["player"]["sector"])


def _leave_fedspace(client):
    """Discover an actual route out of the starting sector via public warps."""
    route = [_player_sector(client)]
    if route[0] != 1:
        raise AssertionError(f"new test player did not start in sector 1: {route[0]}")
    visited = set(route)
    for _ in range(100):
        sector_info = _request(client, "sector.info")
        if sector_info.get("status") != "ok":
            raise AssertionError(f"sector.info failed: {sector_info}")
        current = int(sector_info["data"]["sector_id"])
        links = [int(link["to_sector"]) for link in
                 sector_info["data"].get("adjacent_sectors", [])]
        outside = next((sector for sector in links if sector > 10), None)
        unseen = next((sector for sector in links
                       if sector <= 10 and sector not in visited), None)
        if outside is not None:
            destination = outside
        elif unseen is not None:
            destination = unseen
            visited.add(destination)
        elif len(route) > 1:
            destination = route[-2]
            route.pop()
        else:
            raise AssertionError("FedSpace graph has no discovered exit")
        moved = _request(client, "move.warp", {"to_sector_id": destination})
        if moved.get("status") != "ok":
            # A previously visited link can be blocked by a transient fixture;
            # remove that edge from consideration for the next traversal.
            if destination <= 10:
                visited.add(destination)
                continue
            raise AssertionError(f"warp to {destination} failed: {moved}")
        if destination > 10:
            route.append(destination)
            visited.add(destination)
            # Beacon edits intentionally destroy both beacons on collision.
            # Find a beacon-free sector through public scans and warps so this
            # test never mutates another test player's existing beacon.
            while route:
                info = _request(client, "sector.info")
                if info.get("status") != "ok":
                    raise AssertionError(f"sector.info failed: {info}")
                if not info["data"].get("beacon"):
                    return route
                links = [int(link["to_sector"]) for link in
                         info["data"].get("adjacent_sectors", [])]
                candidate = next((sector for sector in links
                                  if sector > 10 and sector not in visited), None)
                if candidate is not None:
                    moved = _request(client, "move.warp", {"to_sector_id": candidate})
                    visited.add(candidate)
                    if moved.get("status") == "ok":
                        route.append(candidate)
                    continue
                if len(route) > 1:
                    previous = route[-2]
                    moved = _request(client, "move.warp", {"to_sector_id": previous})
                    if moved.get("status") == "ok":
                        visited.add(route.pop())
                        continue
                raise AssertionError("could not find a beacon-free non-FedSpace sector")
        route.append(destination)
    raise AssertionError("could not leave FedSpace within 100 public warps")


def _follow_route(client, route):
    for sector in route[1:]:
        moved = _request(client, "move.warp", {"to_sector_id": sector})
        if moved.get("status") != "ok":
            raise AssertionError(f"warp to {sector} failed: {moved}")


def main():
    suffix = secrets.token_hex(5)
    observer_name = f"tlsobs{suffix}"
    actor_name = f"tlsact{suffix}"
    password = secrets.token_urlsafe(18)
    observer, actor = _client(), _client()
    try:
        for client, username in ((observer, observer_name), (actor, actor_name)):
            client.connect()
            if not client.register(username, password, fail_if_exists=True):
                raise AssertionError(f"registration failed for {username}")
            if not client.login(username, password):
                raise AssertionError(f"login failed for {username}")

        # Registration starts in FedSpace, where beacon edits are prohibited.
        # Discover a real exit using ordinary sector inspection and warps.
        route = _leave_fedspace(observer)
        sector = route[-1]
        _follow_route(actor, route)
        subscribed = _request(observer, "subscribe.add", {
            "topic": f"sector.{sector}",
        })
        if subscribed.get("status") != "ok":
            raise AssertionError(f"subscription failed: {subscribed}")

        beacon = f"tls-event-{suffix}"
        changed = _request(actor, "sector.set_beacon", {
            "sector_id": sector,
            "text": beacon,
        })
        if changed.get("status") != "ok":
            raise AssertionError(f"beacon update failed: {changed}")

        event = None
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            observer.sock.settimeout(max(0.1, deadline - time.monotonic()))
            message = observer.recv_json()
            if message.get("type") == "sector.notice":
                event = message
                break
        if not event or event.get("data", {}).get("details", {}).get("beacon") != beacon:
            raise AssertionError(f"expected sector notice, got: {event}")

        # The unsolicited TLS frame must be followed by a normal authenticated
        # protocol response on the same socket.
        after_event = _request(observer, "player.my_info")
        if after_event.get("status") != "ok":
            raise AssertionError(f"connection failed after event: {after_event}")
        print("TLS unsolicited event and subsequent RPC passed")
    finally:
        observer.close()
        actor.close()


if __name__ == "__main__":
    main()
