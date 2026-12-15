"""Offline audio endpoint selection; no real device or route is accessed."""
import os
import unittest
from contextlib import ExitStack
from unittest.mock import patch

if os.name == "nt":
    if __package__:
        from . import audio
    else:
        import audio


@unittest.skipUnless(os.name == "nt", "Windows audio interfaces")
class AudioSelectionTests(unittest.TestCase):
    def test_default_and_explicit_endpoint_selection(self):
        defaults = ["console", "multimedia", "communications"]
        for requested in (None, "", "chosen device"):
            with self.subTest(requested=requested), ExitStack() as stack:
                for function in ("initialize", "create", "activate"):
                    stack.enter_context(patch.object(audio, function, return_value=0))
                stack.enter_context(patch.object(audio, "release"))
                stack.enter_context(patch.object(audio, "uninitialize"))
                stack.enter_context(patch.object(audio, "hstring"))
                stack.enter_context(patch.object(audio.Audio, "defaults", return_value=defaults))
                poll = stack.enter_context(patch.object(audio.Audio, "poll"))
                endpoint = stack.enter_context(patch.object(audio, "endpoint", return_value="selected"))
                route = audio.Audio(requested)
                self.assertEqual(route.original, defaults)
                self.assertEqual(route.target, "selected" if requested else "multimedia")
                self.assertIn(route.target, route.path)
                poll.assert_called_once_with(set())
                if requested:
                    endpoint.assert_called_once_with(requested)
                else:
                    endpoint.assert_not_called()
                route.close()


if __name__ == "__main__":
    unittest.main()
