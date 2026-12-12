"""Check player selection and isolated launch paths without opening a window."""

import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


@unittest.skipUnless(os.name == "posix", "the launcher needs a POSIX shell")
class NativeLaunchTests(unittest.TestCase):
    def test_players_keep_their_matching_sources(self):
        with tempfile.TemporaryDirectory(prefix="native build ") as temp:
            root = Path(temp)
            build = root / "build"
            launcher = root / "tools/play-native"
            launcher.parent.mkdir()
            shutil.copy(Path(__file__).with_name("play-native"), launcher)
            xml = root / "config file.xml"
            xml.touch()
            env = dict(os.environ, REDSHELL_KEYS_BIN="unused", REDSHELL_NET_TRACE="unused",
                       REDSHELL_RETRO_XML=xml.name)
            for game, suffix in (("pal", ""), ("retro", "-rr")):
                base = build / "native" / game
                for flag, folder, generated in (
                    ("", build / ("cmake" + suffix), build / ("generated" + suffix)),
                    ("--recovered", base / "cmake", base / "src"),
                    ("--optimized", base / "optimized", base / "src"),
                    ("--port", build / "port" / game / "cmake", build / "port" / game / "src"),
                    ("--port --optimized", build / "port" / game / "optimized", build / "port" / game / "src"),
                ):
                    with self.subTest(game=game, flag=flag):
                        folder.mkdir(parents=True)
                        player = folder / "redshell_play"
                        player.write_text("""#!/bin/sh
test -z "${REDSHELL_KEYS_BIN+x}${REDSHELL_NET_TRACE+x}" || exit 1
printf '%s\\n' "$0" "$PWD" "$@"
""")
                        player.chmod(0o755)
                        args = [launcher, game, *flag.split(), "--fps", "144"]
                        lines = subprocess.check_output(args, cwd=root, env=env, text=True).splitlines()
                        self.assertEqual(Path(lines[0]), player)
                        self.assertEqual(Path(lines[1]), build / "play" / game)
                        self.assertEqual(lines[lines.index("--generated") + 1], str(generated))
                        self.assertEqual(lines[-2:], ["--fps", "144"])
                        for option in flag.split():
                            self.assertNotIn(option, lines)
                        if game == "retro":
                            self.assertEqual(lines[lines.index("--riivolution") + 1], str(xml))
                            self.assertEqual(lines[lines.index("--controller") + 1], "both")
                        else:
                            self.assertNotIn("--riivolution", lines)
