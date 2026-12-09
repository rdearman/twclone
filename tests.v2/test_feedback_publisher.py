"""Regression tests for untrusted-content handling in the feedback publisher.

Loads tools/feedback_github_publisher.py and verifies player-supplied fields
are rendered literally (no Markdown/HTML/@mention injection) in the issue body.
"""
import importlib.util
import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location(
    "feedback_github_publisher", ROOT / "tools" / "feedback_github_publisher.py")
mod = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mod)


def make_row():
    return ("R1", 1, "bug",
            "safe subject",
            "attack [link](http://evil.example) <script>alert(1)</script> @rdearman",
            "expected ```breakout```",
            "actual ![img](http://evil.example/x.png)",
            "steps <b>bold</b>",
            {"sanitised": True}, "python", "1.0", "build", "v3")


def test_description_is_literal():
    _, body = mod.issue_content(make_row())
    desc = body.split("## Player description\n")[1].split("\n## ")[0]
    # Rendered inside a fence, the raw markdown/HTML must be intact (not interpreted),
    # and backticks replaced so no fence breakout occurs.
    assert desc.startswith("```text\n"), "description not fenced"
    assert "```" not in desc[len("```text\n"):-3], "fence breakout via backticks"


def test_expected_and_actual_are_literal():
    _, body = mod.issue_content(make_row())
    assert "## Expected behaviour\n```text\n" in body
    assert "## Actual behaviour\n```text\n" in body
    # No raw ``` sequence from player content may terminate the fences.
    assert "```breakout```" not in body


def test_title_is_collapsed():
    title, _ = mod.issue_content(make_row())
    assert "\n" not in title
    assert len(title.split(" ")[-1]) <= 100


if __name__ == "__main__":
    test_description_is_literal()
    test_expected_and_actual_are_literal()
    test_title_is_collapsed()
    print("feedback publisher: player content rendered literally, no fence breakout passed.")
