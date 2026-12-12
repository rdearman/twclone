import unittest
import importlib.util
from pathlib import Path
from unittest.mock import AsyncMock, patch

SPEC = importlib.util.spec_from_file_location("legacy_ws_gateway", Path(__file__).with_name("gateway.py"))
gateway = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(gateway)


class GatewayTargetSecurityTests(unittest.TestCase):
    def test_only_configured_game_endpoint_is_allowed(self):
        self.assertTrue(gateway.validate_game_target(gateway.DEFAULT_HOST, gateway.DEFAULT_PORT))
        self.assertFalse(gateway.validate_game_target("127.0.0.1", gateway.DEFAULT_PORT + 1))
        self.assertFalse(gateway.validate_game_target("169.254.169.254", gateway.DEFAULT_PORT))
        self.assertFalse(gateway.validate_game_target("attacker.example", gateway.DEFAULT_PORT))
        self.assertFalse(gateway.validate_game_target(gateway.DEFAULT_HOST, True))

    def test_gateway_bind_must_be_loopback(self):
        self.assertTrue(gateway.validate_bind_host("127.0.0.1"))
        self.assertTrue(gateway.validate_bind_host("::1"))
        self.assertFalse(gateway.validate_bind_host("0.0.0.0"))
        self.assertFalse(gateway.validate_bind_host("192.168.1.10"))
        self.assertFalse(gateway.validate_bind_host("localhost"))


class GatewayRequestSecurityTests(unittest.IsolatedAsyncioTestCase):
    async def test_browser_cannot_select_an_arbitrary_tcp_target(self):
        class FakeWebSocket:
            remote_address = ("127.0.0.1", 50000)

            def __init__(self):
                self.sent = []

            def __aiter__(self):
                async def messages():
                    yield '{"type":"connect","host":"169.254.169.254","port":80}'
                return messages()

            async def send(self, message):
                self.sent.append(message)

        websocket = FakeWebSocket()
        with patch.object(gateway.asyncio, "open_connection", new_callable=AsyncMock) as open_connection:
            await gateway.ws_handler(websocket)

        open_connection.assert_not_awaited()
        self.assertIn("Only the configured game server is allowed", websocket.sent[0])


if __name__ == "__main__":
    unittest.main()
