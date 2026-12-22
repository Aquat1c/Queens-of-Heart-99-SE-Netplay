import argparse
import os
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path

SOURCE_GAME_DIR = Path(r"d:\dev\qoh_99\dec_QOH99")
DIST_DIR = Path(r"d:\dev\qoh_99\qoh99_netplay\dist")
WORK_ROOT = Path(r"d:\dev\qoh_99\qoh99_netplay\BUILD\live-spectator-jump-e2e")
BUNDLE_FILES = ("qoh99caster.exe", "qoh99_netplay.dll", "ddraw.dll", "SDL3.dll", "ir50_32.dll")
SKIP_TOP = {"logs", "replays", "LocalConfig", "palettes"}
SKIP_EXT = {".zip", ".i64", ".c", ".bak"}

ANCHOR_CAPTURED_RE = re.compile(
    r"\[rematch-anchor\] captured frame=(\d+).*?arena=(\d+)/(\d+) bgm=(\d+)"
)
ANCHOR_REGION_RE = re.compile(
    r"\[rematch-anchor\] anchor-region name=([^ ]+) size=(\d+) present=(\d+) hash=([0-9A-Fa-f]+)"
)
JUMP_REGION_RE = re.compile(
    r"\[spectator\] jump-region frame=(\d+) name=([^ ]+) size=(\d+) present=(\d+) hash=([0-9A-Fa-f]+)"
)
JUMP_COMPONENTS_RE = re.compile(r"\[spectator\] jump-components .*")
JUMP_MISMATCH_RE = re.compile(
    r"\[spectator\] (?:CROSS-ROSTER )?JUMP HASH MISMATCH (.*)"
)
CROSS_JUMPED_RE = re.compile(
    r"\[spectator\] CROSS-ROSTER JUMPED to latest game match=(\d+) record=(\d+) "
    r"frame=(\d+) chars=(\d+)\(c(\d+)\)v(\d+)\(c(\d+)\) arena=(\d+)/(\d+) "
    r"bgm=(\d+) wins=(\d+)-(\d+) hash=([0-9A-Fa-f]+)"
)
SAME_JUMPED_RE = re.compile(
    r"\[spectator\] JUMPED to latest game match=(\d+) record=(\d+) "
    r"frame=(\d+) arena=(\d+)/(\d+) bgm=(\d+) wins=(\d+)-(\d+) hash=([0-9A-Fa-f]+)"
)
SPEC_PROGRESS_RE = re.compile(r"\[spectator\] (?:tick|PLAY|status|progress|LIVE|heartbeat)")
TERMINAL_RE = re.compile(r"\[netplay\] TERMINAL .*")
CRASH_RE = re.compile(
    r"\[crash\] (?:FATAL|exception |caught|code=|fault|minidump written)|"
    r"EXCEPTION_ACCESS_VIOLATION|EXCEPTION_ILLEGAL_INSTRUCTION|EXCEPTION_INT_DIVIDE_BY_ZERO",
    re.IGNORECASE,
)
WIN_TRACK_RE = re.compile(r"\[wins\]|match=(\d+).*wins=(\d+)-(\d+)")
ACCESS_READY_RE = re.compile(r"spectator-access-ready|QOH99_SPECTATOR_ACCESS_READY|session=")
CHARSELECT_VISIT_RE = re.compile(r"\[test-automatch\] charselect visit=(\d+) frame=(\d+)")
SEGMENT_ENTER_RE = re.compile(
    r"\[test-automatch\] segment=(\d+) ENTER gameplay frame=(\d+).*?chars=\[(\d+),(\d+)\]"
)


def make_junction(link: Path, target: Path) -> None:
    if link.exists():
        return
    subprocess.run(
        ["cmd", "/c", "mklink", "/J", str(link), str(target)],
        check=True,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )


def remove_stage(stage: Path) -> None:
    if not stage.exists():
        return
    for child in list(stage.rglob("*")):
        try:
            if child.is_dir() and child.is_symlink():
                child.unlink()
        except OSError:
            pass
    for child in list(stage.iterdir()):
        if child.is_dir():
            try:
                is_reparse = bool(os.lstat(child).st_file_attributes & 0x400)
            except (OSError, AttributeError):
                is_reparse = False
            if is_reparse:
                subprocess.run(
                    ["cmd", "/c", "rmdir", str(child)],
                    check=False,
                    stdout=subprocess.DEVNULL,
                    stderr=subprocess.DEVNULL,
                )
    shutil.rmtree(stage, ignore_errors=True)


def stage_install(stage: Path) -> None:
    remove_stage(stage)
    stage.mkdir(parents=True, exist_ok=True)
    for item in SOURCE_GAME_DIR.iterdir():
        if item.name in SKIP_TOP:
            continue
        if item.is_dir():
            make_junction(stage / item.name, item)
        elif item.is_file():
            if item.name in BUNDLE_FILES:
                continue
            if item.suffix.lower() in SKIP_EXT:
                continue
            if item.name == "qoh99caster.ini":
                continue
            try:
                os.link(item, stage / item.name)
            except OSError:
                shutil.copy2(item, stage / item.name)
    for name in BUNDLE_FILES:
        shutil.copy2(DIST_DIR / name, stage / name)
    for d in ("logs", "replays", "LocalConfig", "palettes"):
        (stage / d).mkdir(exist_ok=True)
    ini = stage / "qoh99caster.ini"
    ini.write_text(
        "[qoh99caster]\n"
        "nickname=E2E\n"
        "gamePath=QOH99.EXE\n"
        "dllPath=qoh99_netplay.dll\n"
        "port=10800\n"
        "delay=0\n"
        "rollback=8\n"
        "musicVolume=0\n"
        "soundVolume=0\n"
        "hideNativeScore=1\n"
        "hideNativeTimer=1\n"
        "disableExtraFunctions=1\n"
        "authMaxRollback=30\n"
        "authMaxDelay=15\n"
        "spectatorAdmission=1\n"
        "spectatorMaxViewers=32\n"
        "clientPrivateSpectatorPublisher=0\n"
        "recordNetplay=0\n"
        "recordLocalVs=0\n"
        "recordVsCpu=0\n"
        "saveSpectatorSessions=0\n"
        "replayDefaultAudio=0\n"
        "battleLog=0\n"
        "replayPauseAtStart=0\n",
        encoding="utf-8",
    )


def kill_tree(proc: subprocess.Popen | None) -> None:
    if proc is None:
        return
    try:
        subprocess.run(
            ["taskkill", "/F", "/T", "/PID", str(proc.pid)],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            check=False,
        )
    except OSError:
        pass
    try:
        proc.wait(timeout=5)
    except subprocess.TimeoutExpired:
        pass


class Role:
    def __init__(self, name: str, stage: Path, scenario_dir: Path) -> None:
        self.name = name
        self.stage = stage
        self.stdout_path = scenario_dir / f"{name}.stdout.log"
        self.proc: subprocess.Popen | None = None
        self._stdout_file = None

    def launch(self, args: list[str], env_extra: dict[str, str]) -> None:
        env = os.environ.copy()
        for k in list(env):
            if k.startswith("QOH99_NP_TEST_"):
                env.pop(k, None)
        env["QOH99_LOG"] = "1"
        env["QOH99_WRAPPER_LOG"] = "0"
        env.update(env_extra)
        self._stdout_file = open(self.stdout_path, "wb")
        self.proc = subprocess.Popen(
            [str(self.stage / "qoh99caster.exe"), *args],
            cwd=str(self.stage),
            env=env,
            stdout=self._stdout_file,
            stderr=subprocess.STDOUT,
            creationflags=subprocess.CREATE_NEW_PROCESS_GROUP,
        )

    def stop(self) -> None:
        kill_tree(self.proc)
        self.proc = None
        if self._stdout_file is not None:
            try:
                self._stdout_file.close()
            except OSError:
                pass
            self._stdout_file = None

    def alive(self) -> bool:
        return self.proc is not None and self.proc.poll() is None

    def latest_dll_log(self) -> Path | None:
        logs = self.stage / "logs"
        if not logs.exists():
            return None
        candidates = sorted(
            (p for p in logs.glob("session_*/dll.log") if p.is_file()),
            key=lambda p: p.stat().st_mtime,
            reverse=True,
        )
        return candidates[0] if candidates else None

    def dll_text(self) -> str:
        p = self.latest_dll_log()
        if p is None:
            return ""
        try:
            return p.read_text(encoding="utf-8", errors="replace")
        except OSError:
            return ""

    def stdout_text(self) -> str:
        try:
            return self.stdout_path.read_text(encoding="utf-8", errors="replace")
        except OSError:
            return ""


def parse_anchor_blocks(host_text: str) -> list[dict[str, str]]:
    blocks: list[dict[str, str]] = []
    cur: dict[str, str] | None = None
    for line in host_text.splitlines():
        if "[rematch-anchor] captured " in line:
            cur = {"_header": line}
            blocks.append(cur)
        elif cur is not None:
            m = ANCHOR_REGION_RE.search(line)
            if m:
                cur[m.group(1)] = f"{m.group(4)} (sz={m.group(2)} p={m.group(3)})"
    return blocks


def parse_jump_regions(spec_text: str) -> tuple[dict[str, str], str]:
    regions: dict[str, str] = {}
    comp = ""
    for line in spec_text.splitlines():
        m = JUMP_REGION_RE.search(line)
        if m:
            regions[m.group(2)] = f"{m.group(5)} (sz={m.group(3)} p={m.group(4)})"
        mc = JUMP_COMPONENTS_RE.search(line)
        if mc:
            comp = mc.group(0)
    return regions, comp


def print_region_diff(host_text: str, spec_text: str, spec_name: str) -> None:
    blocks = parse_anchor_blocks(host_text)
    spec_regions, spec_comp = parse_jump_regions(spec_text)
    print(f"\n=== REGION DIFF FOR {spec_name} ===")
    print(f"Host anchor blocks: {len(blocks)} | Spec jump-regions: {len(spec_regions)}")
    if spec_comp:
        print("Spec components:", spec_comp)
    for bi, block in enumerate(blocks):
        print(f"\n-- vs Host anchor #{bi}: {block['_header']}")
        diffs = []
        all_keys = sorted(set(spec_regions.keys()) | {k for k in block if k != "_header"})
        for k in all_keys:
            hv = block.get(k, "<missing>")
            sv = spec_regions.get(k, "<missing>")
            if hv != sv:
                diffs.append((k, hv, sv))
        print(f"Differing regions: {len(diffs)}")
        for k, hv, sv in diffs:
            print(f"  {k:34s} host={hv}  spec={sv}")


def wait_for(predicate, timeout: float, desc: str, roles: list[Role]) -> None:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        for r in roles:
            txt = r.dll_text()
            if TERMINAL_RE.search(txt):
                term_lines = [l for l in txt.splitlines() if "TERMINAL" in l or "MISMATCH" in l]
                raise RuntimeError(f"{r.name} hit TERMINAL while waiting for {desc}: {term_lines[-4:]}")
            if CRASH_RE.search(txt):
                raise RuntimeError(f"{r.name} crashed while waiting for {desc}")
        if predicate():
            return
        time.sleep(0.15)
    raise TimeoutError(f"timed out after {timeout:.0f}s waiting for {desc}")


def check_role_clean(r: Role, host_text: str, label: str) -> None:
    txt = r.dll_text()
    if JUMP_MISMATCH_RE.search(txt):
        m = [l for l in txt.splitlines() if "MISMATCH" in l]
        print_region_diff(host_text, txt, f"{label}/{r.name}")
        raise RuntimeError(f"{label}/{r.name} HASH MISMATCH: {m}")
    if TERMINAL_RE.search(txt):
        t = [l for l in txt.splitlines() if "TERMINAL" in l]
        raise RuntimeError(f"{label}/{r.name} TERMINAL: {t}")
    if CRASH_RE.search(txt):
        raise RuntimeError(f"{label}/{r.name} crashed")


def wait_spectator_jump_and_survive(
    spec: Role,
    host: Role,
    label: str,
    expect_cross: bool,
    min_jumps: int = 1,
    survive_s: float = 3.0,
    timeout: float = 45.0,
) -> list[re.Match[str]]:
    def jumped():
        txt = spec.dll_text()
        if expect_cross:
            return len(CROSS_JUMPED_RE.findall(txt)) >= min_jumps
        return (len(CROSS_JUMPED_RE.findall(txt)) + len(SAME_JUMPED_RE.findall(txt))) >= min_jumps

    try:
        wait_for(jumped, timeout, f"{label}/{spec.name} jump #{min_jumps}", [spec])
    except RuntimeError:
        check_role_clean(spec, host.dll_text(), label)
        raise

    t0 = time.monotonic()
    while time.monotonic() - t0 < survive_s:
        check_role_clean(spec, host.dll_text(), label)
        if not spec.alive():
            raise RuntimeError(f"{label}/{spec.name} exited early after jump")
        time.sleep(0.2)

    check_role_clean(spec, host.dll_text(), label)
    txt = spec.dll_text()
    if expect_cross:
        return list(CROSS_JUMPED_RE.finditer(txt))
    combined = list(CROSS_JUMPED_RE.finditer(txt)) + list(SAME_JUMPED_RE.finditer(txt))
    return combined


def run_scenario_1(scenario_dir: Path, port: int) -> None:
    print("\n============================================================")
    print(f"SCENARIO 1: Early Scene 3 '=' jump into Match 1 (port {port})")
    print("============================================================")
    roles: list[Role] = []
    try:
        host = Role("host", WORK_ROOT / "s1_host", scenario_dir)
        client = Role("client", WORK_ROOT / "s1_client", scenario_dir)
        spec = Role("spec", WORK_ROOT / "s1_spec", scenario_dir)
        for r in (host, client, spec):
            stage_install(r.stage)
            roles.append(r)

        player_env = {
            "QOH99_NP_TEST_AUTOMATCH": "live-e2e:native-rematch",
            "QOH99_NP_TEST_CHARACTERS": "0,15",
            "QOH99_NP_TEST_FORCE_KO_FRAMES": "3600",
            "QOH99_NP_TEST_REMATCH_ANSWER": "rematch",
        }
        host.launch(
            ["host", str(port), "--nickname", "HostP1", "--game", str(host.stage / "QOH99.EXE"),
             "--dll", str(host.stage / "qoh99_netplay.dll"), "--delay", "0", "--rollback", "8", "--hidden-desktop"],
            player_env,
        )
        time.sleep(0.5)
        client.launch(
            ["join", f"127.0.0.1:{port}", "--nickname", "JoinP2", "--game", str(client.stage / "QOH99.EXE"),
             "--dll", str(client.stage / "qoh99_netplay.dll"), "--delay", "0", "--rollback", "8", "--hidden-desktop"],
            player_env,
        )
        wait_for(lambda: len(ANCHOR_CAPTURED_RE.findall(host.dll_text())) >= 1, 90, "host Match 1 anchor", [host, client])
        m = ANCHOR_CAPTURED_RE.search(host.dll_text())
        print(f"Host Match 1 live: {m.group(0) if m else '?'}")

        spec.launch(
            ["spectate", f"127.0.0.1:{port}", "--spectator-route", "direct", "--from-start",
             "--nickname", "SpecS1", "--game", str(spec.stage / "QOH99.EXE"),
             "--dll", str(spec.stage / "qoh99_netplay.dll"), "--hidden-desktop"],
            {
                "QOH99_NP_TEST_AUTOMATCH": player_env["QOH99_NP_TEST_AUTOMATCH"],
                "QOH99_NP_TEST_CHARACTERS": player_env["QOH99_NP_TEST_CHARACTERS"],
                "QOH99_NP_TEST_FORCE_KO_FRAMES": player_env["QOH99_NP_TEST_FORCE_KO_FRAMES"],
                "QOH99_NP_TEST_SPECTATOR_JUMP_RECORDS": "80",
            },
        )
        jumps = wait_spectator_jump_and_survive(spec, host, "S1", expect_cross=True, min_jumps=1, survive_s=3.5, timeout=50)
        print(f"PASS S1: {jumps[0].group(0)}")
        check_role_clean(host, host.dll_text(), "S1")
        check_role_clean(client, host.dll_text(), "S1")
    finally:
        for r in reversed(roles):
            r.stop()


def run_scenario_2(scenario_dir: Path, port: int) -> None:
    print("\n============================================================")
    print(f"SCENARIO 2: Rematch -> Match 2 carried score + dead residue (port {port})")
    print("============================================================")
    roles: list[Role] = []
    try:
        host = Role("host", WORK_ROOT / "s2_host", scenario_dir)
        client = Role("client", WORK_ROOT / "s2_client", scenario_dir)
        spec_a = Role("specA", WORK_ROOT / "s2_specA", scenario_dir)
        spec_b = Role("specB", WORK_ROOT / "s2_specB", scenario_dir)
        for r in (host, client, spec_a, spec_b):
            stage_install(r.stage)
            roles.append(r)

        player_env = {
            "QOH99_NP_TEST_AUTOMATCH": "live-e2e:native-rematch",
            "QOH99_NP_TEST_CHARACTERS": "0,15",
            "QOH99_NP_TEST_FORCE_KO_FRAMES": "180",
            "QOH99_NP_TEST_REMATCH_ANSWER": "rematch",
        }
        host.launch(
            ["host", str(port), "--nickname", "HostP1", "--game", str(host.stage / "QOH99.EXE"),
             "--dll", str(host.stage / "qoh99_netplay.dll"), "--delay", "0", "--rollback", "8", "--hidden-desktop"],
            player_env,
        )
        time.sleep(0.5)
        client.launch(
            ["join", f"127.0.0.1:{port}", "--nickname", "JoinP2", "--game", str(client.stage / "QOH99.EXE"),
             "--dll", str(client.stage / "qoh99_netplay.dll"), "--delay", "0", "--rollback", "8", "--hidden-desktop"],
            player_env,
        )
        wait_for(lambda: len(SEGMENT_ENTER_RE.findall(host.dll_text())) >= 2, 150, "host Match 2 segment", [host, client])
        segs = SEGMENT_ENTER_RE.findall(host.dll_text())
        print(f"Host reached Match 2: segments={segs}")

        spec_env = {
            "QOH99_NP_TEST_AUTOMATCH": player_env["QOH99_NP_TEST_AUTOMATCH"],
            "QOH99_NP_TEST_CHARACTERS": player_env["QOH99_NP_TEST_CHARACTERS"],
            "QOH99_NP_TEST_FORCE_KO_FRAMES": player_env["QOH99_NP_TEST_FORCE_KO_FRAMES"],
        }
        spec_a.launch(
            ["spectate", f"127.0.0.1:{port}", "--spectator-route", "direct", "--from-start",
             "--nickname", "SpecS2A", "--game", str(spec_a.stage / "QOH99.EXE"),
             "--dll", str(spec_a.stage / "qoh99_netplay.dll"), "--hidden-desktop"],
            {**spec_env, "QOH99_NP_TEST_SPECTATOR_JUMP_RECORDS": "80"},
        )
        jumps_a = wait_spectator_jump_and_survive(spec_a, host, "S2A", expect_cross=True, min_jumps=1, survive_s=3.5, timeout=55)
        ja = jumps_a[-1]
        print(f"SpecA jumped: {ja.group(0)}")
        wins_a = (int(ja.group(11)), int(ja.group(12)))
        if int(ja.group(1)) < 2 or (wins_a[0] + wins_a[1]) < 1:
            raise RuntimeError(f"S2A expected match>=2 with carried wins>=1, got match={ja.group(1)} wins={wins_a}")

        spec_b.launch(
            ["spectate", f"127.0.0.1:{port}", "--spectator-route", "direct", "--latest",
             "--nickname", "SpecS2B", "--game", str(spec_b.stage / "QOH99.EXE"),
             "--dll", str(spec_b.stage / "qoh99_netplay.dll"), "--hidden-desktop"],
            spec_env,
        )
        jumps_b = wait_spectator_jump_and_survive(spec_b, host, "S2B", expect_cross=False, min_jumps=1, survive_s=3.5, timeout=55)
        jb = jumps_b[-1]
        print(f"SpecB (--latest) jumped: {jb.group(0)}")
        wins_b = (int(jb.group(jb.lastindex - 2)), int(jb.group(jb.lastindex - 1)))
        if int(jb.group(1)) < 2 or (wins_b[0] + wins_b[1]) < 1:
            raise RuntimeError(f"S2B expected match>=2 with carried wins>=1, got match={jb.group(1)} wins={wins_b}")

        check_role_clean(host, host.dll_text(), "S2")
        check_role_clean(client, host.dll_text(), "S2")
        print("PASS S2: both SpecA (= from rec 80) and SpecB (--latest) jumped cleanly into Match 2+ with carried scores")
    finally:
        for r in reversed(roles):
            r.stop()


def run_scenario_3(scenario_dir: Path, port: int) -> None:
    print("\n============================================================")
    print(f"SCENARIO 3: F1 roster swap + Scene3->M1/M2 + M1->M2 cross-roster (port {port})")
    print("============================================================")
    roles: list[Role] = []
    try:
        host = Role("host", WORK_ROOT / "s3_host", scenario_dir)
        client = Role("client", WORK_ROOT / "s3_client", scenario_dir)
        spec_a = Role("specA", WORK_ROOT / "s3_specA", scenario_dir)
        spec_b = Role("specB", WORK_ROOT / "s3_specB", scenario_dir)
        spec_c = Role("specC", WORK_ROOT / "s3_specC", scenario_dir)
        for r in (host, client, spec_a, spec_b, spec_c):
            stage_install(r.stage)
            roles.append(r)

        player_env = {
            "QOH99_NP_TEST_AUTOMATCH": "live-e2e:native-rematch",
            "QOH99_NP_TEST_CHARACTERS": "0,15",
            "QOH99_NP_TEST_FORCE_KO_FRAMES": "3600",
            "QOH99_NP_TEST_REMATCH_ANSWER": "rematch",
            "QOH99_NP_TEST_F1_RETURN_FRAME": "950",
        }
        host.launch(
            ["host", str(port), "--nickname", "HostP1", "--game", str(host.stage / "QOH99.EXE"),
             "--dll", str(host.stage / "qoh99_netplay.dll"), "--delay", "0", "--rollback", "8", "--hidden-desktop"],
            player_env,
        )
        time.sleep(0.5)
        client.launch(
            ["join", f"127.0.0.1:{port}", "--nickname", "JoinP2", "--game", str(client.stage / "QOH99.EXE"),
             "--dll", str(client.stage / "qoh99_netplay.dll"), "--delay", "0", "--rollback", "8", "--hidden-desktop"],
            player_env,
        )
        wait_for(lambda: len(ANCHOR_CAPTURED_RE.findall(host.dll_text())) >= 1, 90, "host Match 1 anchor", [host, client])
        m1 = ANCHOR_CAPTURED_RE.search(host.dll_text())
        m1_frame = int(m1.group(1))
        print(f"Host Match 1 anchor captured at frame={m1_frame}")

        spec_env = {
            "QOH99_NP_TEST_AUTOMATCH": player_env["QOH99_NP_TEST_AUTOMATCH"],
            "QOH99_NP_TEST_CHARACTERS": player_env["QOH99_NP_TEST_CHARACTERS"],
            "QOH99_NP_TEST_FORCE_KO_FRAMES": player_env["QOH99_NP_TEST_FORCE_KO_FRAMES"],
        }
        spec_a.launch(
            ["spectate", f"127.0.0.1:{port}", "--spectator-route", "direct", "--from-start",
             "--nickname", "SpecS3A", "--game", str(spec_a.stage / "QOH99.EXE"),
             "--dll", str(spec_a.stage / "qoh99_netplay.dll"), "--hidden-desktop"],
            {**spec_env, "QOH99_NP_TEST_SPECTATOR_JUMP_RECORDS": "80"},
        )
        jumps_a = wait_spectator_jump_and_survive(spec_a, host, "S3A", expect_cross=True, min_jumps=1, survive_s=1.0, timeout=50)
        print(f"SpecA jump (Scene3->M1): {jumps_a[0].group(0)}")

        wait_for(lambda: len(ANCHOR_CAPTURED_RE.findall(host.dll_text())) >= 2, 150, "host Match 2 anchor after F1", [host, client])
        anchors = ANCHOR_CAPTURED_RE.findall(host.dll_text())
        print(f"Host Match 2 anchor captured after F1: {anchors[1]}")

        wait_for(lambda: len(SEGMENT_ENTER_RE.findall(spec_a.dll_text())) >= 2, 60, "SpecA F1->M2 transition", [spec_a])
        print(f"SpecA rode F1->M2 cleanly: {SEGMENT_ENTER_RE.findall(spec_a.dll_text())}")

        spec_b.launch(
            ["spectate", f"127.0.0.1:{port}", "--spectator-route", "direct", "--from-start",
             "--nickname", "SpecS3B", "--game", str(spec_b.stage / "QOH99.EXE"),
             "--dll", str(spec_b.stage / "qoh99_netplay.dll"), "--hidden-desktop"],
            {**spec_env, "QOH99_NP_TEST_SPECTATOR_JUMP_RECORDS": "80"},
        )
        jumps_b = wait_spectator_jump_and_survive(spec_b, host, "S3B", expect_cross=True, min_jumps=1, survive_s=3.5, timeout=55)
        print(f"SpecB jump (Scene3->M2 cross-roster): {jumps_b[-1].group(0)}")

        spec_c.launch(
            ["spectate", f"127.0.0.1:{port}", "--spectator-route", "direct", "--from-start",
             "--nickname", "SpecS3C", "--game", str(spec_c.stage / "QOH99.EXE"),
             "--dll", str(spec_c.stage / "qoh99_netplay.dll"), "--hidden-desktop"],
            {**spec_env, "QOH99_NP_TEST_SPECTATOR_JUMP_RECORDS": f"{m1_frame + 120}"},
        )
        jumps_c = wait_spectator_jump_and_survive(spec_c, host, "S3C", expect_cross=True, min_jumps=1, survive_s=3.5, timeout=65)
        print(f"SpecC jump (M1->M2 cross-roster): {jumps_c[-1].group(0)}")

        check_role_clean(host, host.dll_text(), "S3")
        check_role_clean(client, host.dll_text(), "S3")
        print("PASS S3: SpecA F1->M2, SpecB Scene3->M2, and SpecC M1->M2 cross-roster all succeeded cleanly")
    finally:
        for r in reversed(roles):
            r.stop()


def run_scenario_4(scenario_dir: Path, port: int) -> None:
    print("\n============================================================")
    print(f"SCENARIO 4: Pure production mode (no gameplay automatch) (port {port})")
    print("============================================================")
    roles: list[Role] = []
    try:
        host = Role("host", WORK_ROOT / "s4_host", scenario_dir)
        client = Role("client", WORK_ROOT / "s4_client", scenario_dir)
        spec = Role("spec", WORK_ROOT / "s4_spec", scenario_dir)
        for r in (host, client, spec):
            stage_install(r.stage)
            roles.append(r)

        player_env = {
            "QOH99_NP_TEST_AUTOMATCH": "live-e2e:spectator-confirmed-transition",
        }
        host.launch(
            ["host", str(port), "--nickname", "HostP1", "--game", str(host.stage / "QOH99.EXE"),
             "--dll", str(host.stage / "qoh99_netplay.dll"), "--delay", "0", "--rollback", "8", "--hidden-desktop"],
            player_env,
        )
        time.sleep(0.5)
        client.launch(
            ["join", f"127.0.0.1:{port}", "--nickname", "JoinP2", "--game", str(client.stage / "QOH99.EXE"),
             "--dll", str(client.stage / "qoh99_netplay.dll"), "--delay", "0", "--rollback", "8", "--hidden-desktop"],
            player_env,
        )
        wait_for(lambda: len(ANCHOR_CAPTURED_RE.findall(host.dll_text())) >= 1, 90, "host Match 1 anchor", [host, client])
        m = ANCHOR_CAPTURED_RE.search(host.dll_text())
        print(f"Host Match 1 live: {m.group(0) if m else '?'}")

        spec.launch(
            ["spectate", f"127.0.0.1:{port}", "--spectator-route", "direct", "--from-start",
             "--nickname", "SpecS4", "--game", str(spec.stage / "QOH99.EXE"),
             "--dll", str(spec.stage / "qoh99_netplay.dll"), "--hidden-desktop"],
            {"QOH99_NP_TEST_SPECTATOR_JUMP_RECORDS": "80"},
        )
        jumps = wait_spectator_jump_and_survive(spec, host, "S4", expect_cross=True, min_jumps=1, survive_s=4.5, timeout=55)
        print(f"PASS S4: {jumps[0].group(0)}")
        check_role_clean(host, host.dll_text(), "S4")
        check_role_clean(client, host.dll_text(), "S4")
    finally:
        for r in reversed(roles):
            r.stop()


def run_scenario_5(scenario_dir: Path, port: int) -> None:
    print("\n============================================================")
    print(f"SCENARIO 5: Decline rematch -> charselect -> char switch -> Match 2 (port {port})")
    print("============================================================")
    roles: list[Role] = []
    try:
        host = Role("host", WORK_ROOT / "s5_host", scenario_dir)
        client = Role("client", WORK_ROOT / "s5_client", scenario_dir)
        spec_a = Role("specA", WORK_ROOT / "s5_specA", scenario_dir)
        spec_b = Role("specB", WORK_ROOT / "s5_specB", scenario_dir)
        spec_c = Role("specC", WORK_ROOT / "s5_specC", scenario_dir)
        for r in (host, client, spec_a, spec_b, spec_c):
            stage_install(r.stage)
            roles.append(r)

        player_env = {
            "QOH99_NP_TEST_AUTOMATCH": "live-e2e:native-rematch",
            "QOH99_NP_TEST_CHARACTERS": "0,15",
            "QOH99_NP_TEST_FORCE_KO_FRAMES": "180",
            "QOH99_NP_TEST_REMATCH_ANSWER": "leave",
        }
        host.launch(
            ["host", str(port), "--nickname", "HostP1", "--game", str(host.stage / "QOH99.EXE"),
             "--dll", str(host.stage / "qoh99_netplay.dll"), "--delay", "0", "--rollback", "8", "--hidden-desktop"],
            player_env,
        )
        time.sleep(0.5)
        client.launch(
            ["join", f"127.0.0.1:{port}", "--nickname", "JoinP2", "--game", str(client.stage / "QOH99.EXE"),
             "--dll", str(client.stage / "qoh99_netplay.dll"), "--delay", "0", "--rollback", "8", "--hidden-desktop"],
            player_env,
        )
        wait_for(lambda: len(ANCHOR_CAPTURED_RE.findall(host.dll_text())) >= 1, 90, "host Match 1 anchor", [host, client])
        m1 = ANCHOR_CAPTURED_RE.search(host.dll_text())
        m1_frame = int(m1.group(1))
        print(f"Host Match 1 anchor captured at frame={m1_frame}")

        wait_for(
            lambda: "[rematch-canon] DECLINED" in host.dll_text()
            and len(ANCHOR_CAPTURED_RE.findall(host.dll_text())) >= 2,
            180,
            "host rematch decline + Match 2 anchor",
            [host, client],
        )
        anchors = ANCHOR_CAPTURED_RE.findall(host.dll_text())
        segs = SEGMENT_ENTER_RE.findall(host.dll_text())
        print(f"Host declined rematch & entered Match 2: anchors={anchors} segments={segs}")

        spec_env = dict(player_env)
        spec_a.launch(
            ["spectate", f"127.0.0.1:{port}", "--spectator-route", "direct", "--from-start",
             "--nickname", "SpecS5A", "--game", str(spec_a.stage / "QOH99.EXE"),
             "--dll", str(spec_a.stage / "qoh99_netplay.dll"), "--hidden-desktop"],
            {**spec_env, "QOH99_NP_TEST_SPECTATOR_JUMP_RECORDS": "80"},
        )
        jumps_a = wait_spectator_jump_and_survive(spec_a, host, "S5A", expect_cross=True, min_jumps=1, survive_s=3.5, timeout=60)
        ja = jumps_a[-1]
        print(f"SpecA (Scene3->M2 after decline): {ja.group(0)}")
        wins_a = (int(ja.group(11)), int(ja.group(12)))
        if int(ja.group(1)) < 2 or (wins_a[0] + wins_a[1]) < 1:
            raise RuntimeError(f"S5A expected match>=2 with carried wins>=1, got match={ja.group(1)} wins={wins_a}")

        spec_b.launch(
            ["spectate", f"127.0.0.1:{port}", "--spectator-route", "direct", "--from-start",
             "--nickname", "SpecS5B", "--game", str(spec_b.stage / "QOH99.EXE"),
             "--dll", str(spec_b.stage / "qoh99_netplay.dll"), "--hidden-desktop"],
            {**spec_env, "QOH99_NP_TEST_SPECTATOR_JUMP_RECORDS": f"{m1_frame + 120}"},
        )
        jumps_b = wait_spectator_jump_and_survive(spec_b, host, "S5B", expect_cross=True, min_jumps=1, survive_s=3.5, timeout=65)
        jb = jumps_b[-1]
        print(f"SpecB (M1->M2 after decline): {jb.group(0)}")
        wins_b = (int(jb.group(11)), int(jb.group(12)))
        if int(jb.group(1)) < 2 or (wins_b[0] + wins_b[1]) < 1:
            raise RuntimeError(f"S5B expected match>=2 with carried wins>=1, got match={jb.group(1)} wins={wins_b}")

        spec_c.launch(
            ["spectate", f"127.0.0.1:{port}", "--spectator-route", "direct", "--latest",
             "--nickname", "SpecS5C", "--game", str(spec_c.stage / "QOH99.EXE"),
             "--dll", str(spec_c.stage / "qoh99_netplay.dll"), "--hidden-desktop"],
            spec_env,
        )
        jumps_c = wait_spectator_jump_and_survive(spec_c, host, "S5C", expect_cross=False, min_jumps=1, survive_s=3.5, timeout=60)
        jc = jumps_c[-1]
        print(f"SpecC (--latest after decline): {jc.group(0)}")
        wins_c = (int(jc.group(jc.lastindex - 2)), int(jc.group(jc.lastindex - 1)))
        if int(jc.group(1)) < 2 or (wins_c[0] + wins_c[1]) < 1:
            raise RuntimeError(f"S5C expected match>=2 with carried wins>=1, got match={jc.group(1)} wins={wins_c}")

        check_role_clean(host, host.dll_text(), "S5")
        check_role_clean(client, host.dll_text(), "S5")
        print("PASS S5: decline rematch -> charselect -> char switch -> Match 2 succeeded for SpecA, SpecB, and SpecC")
    finally:
        for r in reversed(roles):
            r.stop()


def run_scenario_6(scenario_dir: Path, port: int) -> None:
    print("\n============================================================")
    print(f"SCENARIO 6: Real COM combat -> F1 abort -> roster swap -> Scene3->M2 jump (port {port})")
    print("============================================================")
    roles: list[Role] = []
    try:
        host = Role("host", WORK_ROOT / "s6_host", scenario_dir)
        client = Role("client", WORK_ROOT / "s6_client", scenario_dir)
        spec = Role("spec", WORK_ROOT / "s6_spec", scenario_dir)
        for r in (host, client, spec):
            stage_install(r.stage)
            roles.append(r)

        player_env = {
            "QOH99_NP_TEST_AUTOMATCH": "live-e2e:native-rematch",
            "QOH99_NP_TEST_COM_INPUT": "live-e2e:com-as-player",
            "QOH99_NP_TEST_CHARACTERS": "0:0,19:0",
            "QOH99_NP_TEST_F1_RETURN_FRAME": "2500",
            "QOH99_NP_TEST_REMATCH_ANSWER": "rematch",
        }
        host.launch(
            ["host", str(port), "--nickname", "HostP1", "--game", str(host.stage / "QOH99.EXE"),
             "--dll", str(host.stage / "qoh99_netplay.dll"), "--delay", "0", "--rollback", "8", "--hidden-desktop"],
            player_env,
        )
        time.sleep(0.5)
        client.launch(
            ["join", f"127.0.0.1:{port}", "--nickname", "JoinP2", "--game", str(client.stage / "QOH99.EXE"),
             "--dll", str(client.stage / "qoh99_netplay.dll"), "--delay", "0", "--rollback", "8", "--hidden-desktop"],
            player_env,
        )
        wait_for(lambda: len(ANCHOR_CAPTURED_RE.findall(host.dll_text())) >= 2, 180, "host Match 2 anchor after COM combat + F1", [host, client])
        anchors = ANCHOR_CAPTURED_RE.findall(host.dll_text())
        print(f"Host reached Match 2 after COM combat: anchors={anchors}")

        spec_env = {
            "QOH99_NP_TEST_AUTOMATCH": player_env["QOH99_NP_TEST_AUTOMATCH"],
            "QOH99_NP_TEST_COM_INPUT": player_env["QOH99_NP_TEST_COM_INPUT"],
            "QOH99_NP_TEST_CHARACTERS": player_env["QOH99_NP_TEST_CHARACTERS"],
            "QOH99_NP_TEST_SPECTATOR_JUMP_RECORDS": "40",
        }
        spec.launch(
            ["spectate", f"127.0.0.1:{port}", "--spectator-route", "direct", "--from-start",
             "--nickname", "SpecS6", "--game", str(spec.stage / "QOH99.EXE"),
             "--dll", str(spec.stage / "qoh99_netplay.dll"), "--hidden-desktop"],
            spec_env,
        )
        jumps = wait_spectator_jump_and_survive(spec, host, "S6", expect_cross=True, min_jumps=1, survive_s=3.5, timeout=55)
        print(f"PASS S6: {jumps[-1].group(0)}")
        check_role_clean(host, host.dll_text(), "S6")
        check_role_clean(client, host.dll_text(), "S6")
    finally:
        for r in reversed(roles):
            r.stop()


def run_scenario_7(scenario_dir: Path, port: int) -> None:
    print("\n============================================================")
    print(f"SCENARIO 7: Helper-clone swap + Ruriko(2) vs Kotone(27) jump (port {port})")
    print("============================================================")
    roles: list[Role] = []
    try:
        host = Role("host", WORK_ROOT / "s7_host", scenario_dir)
        client = Role("client", WORK_ROOT / "s7_client", scenario_dir)
        spec = Role("spec", WORK_ROOT / "s7_spec", scenario_dir)
        for r in (host, client, spec):
            stage_install(r.stage)
            roles.append(r)

        player_env = {
            "QOH99_NP_TEST_AUTOMATCH": "live-e2e:native-rematch",
            "QOH99_NP_TEST_CHARACTERS": "1:0,4:0",
            "QOH99_NP_TEST_FORCE_KO_FRAMES": "3600",
            "QOH99_NP_TEST_F1_RETURN_FRAME": "350",
            "QOH99_NP_TEST_REMATCH_ANSWER": "rematch",
        }
        host.launch(
            ["host", str(port), "--nickname", "HostP1", "--game", str(host.stage / "QOH99.EXE"),
             "--dll", str(host.stage / "qoh99_netplay.dll"), "--delay", "0", "--rollback", "8", "--hidden-desktop"],
            player_env,
        )
        time.sleep(0.5)
        client.launch(
            ["join", f"127.0.0.1:{port}", "--nickname", "JoinP2", "--game", str(client.stage / "QOH99.EXE"),
             "--dll", str(client.stage / "qoh99_netplay.dll"), "--delay", "0", "--rollback", "8", "--hidden-desktop"],
            player_env,
        )
        wait_for(lambda: len(ANCHOR_CAPTURED_RE.findall(host.dll_text())) >= 2, 150, "host Match 2 anchor after helper-clone swap", [host, client])
        anchors = ANCHOR_CAPTURED_RE.findall(host.dll_text())
        print(f"Host reached Match 2 after helper-clone swap: anchors={anchors}")

        spec_env = {
            "QOH99_NP_TEST_AUTOMATCH": player_env["QOH99_NP_TEST_AUTOMATCH"],
            "QOH99_NP_TEST_CHARACTERS": player_env["QOH99_NP_TEST_CHARACTERS"],
            "QOH99_NP_TEST_FORCE_KO_FRAMES": player_env["QOH99_NP_TEST_FORCE_KO_FRAMES"],
            "QOH99_NP_TEST_SPECTATOR_JUMP_RECORDS": "40",
        }
        spec.launch(
            ["spectate", f"127.0.0.1:{port}", "--spectator-route", "direct", "--from-start",
             "--nickname", "SpecS7", "--game", str(spec.stage / "QOH99.EXE"),
             "--dll", str(spec.stage / "qoh99_netplay.dll"), "--hidden-desktop"],
            spec_env,
        )
        jumps = wait_spectator_jump_and_survive(spec, host, "S7A", expect_cross=True, min_jumps=1, survive_s=3.0, timeout=50)
        print(f"SpecS7A (helper swap) jumped: {jumps[-1].group(0)}")
        check_role_clean(host, host.dll_text(), "S7A")
        check_role_clean(client, host.dll_text(), "S7A")
    finally:
        for r in reversed(roles):
            r.stop()

    roles_b: list[Role] = []
    try:
        host_b = Role("host_b", WORK_ROOT / "s7b_host", scenario_dir)
        client_b = Role("client_b", WORK_ROOT / "s7b_client", scenario_dir)
        spec_b = Role("spec_b", WORK_ROOT / "s7b_spec", scenario_dir)
        for r in (host_b, client_b, spec_b):
            stage_install(r.stage)
            roles_b.append(r)

        env_b = {
            "QOH99_NP_TEST_AUTOMATCH": "live-e2e:native-rematch",
            "QOH99_NP_TEST_CHARACTERS": "2:0,18:1",
            "QOH99_NP_TEST_FORCE_KO_FRAMES": "3600",
            "QOH99_NP_TEST_REMATCH_ANSWER": "rematch",
        }
        host_b.launch(
            ["host", str(port + 1), "--nickname", "HostP1", "--game", str(host_b.stage / "QOH99.EXE"),
             "--dll", str(host_b.stage / "qoh99_netplay.dll"), "--delay", "0", "--rollback", "8", "--hidden-desktop"],
            env_b,
        )
        time.sleep(0.5)
        client_b.launch(
            ["join", f"127.0.0.1:{port + 1}", "--nickname", "JoinP2", "--game", str(client_b.stage / "QOH99.EXE"),
             "--dll", str(client_b.stage / "qoh99_netplay.dll"), "--delay", "0", "--rollback", "8", "--hidden-desktop"],
            env_b,
        )
        wait_for(lambda: len(ANCHOR_CAPTURED_RE.findall(host_b.dll_text())) >= 1, 90, "host 2v27 Match 1 anchor", [host_b, client_b])
        spec_b.launch(
            ["spectate", f"127.0.0.1:{port + 1}", "--spectator-route", "direct", "--from-start",
             "--nickname", "SpecS7B", "--game", str(spec_b.stage / "QOH99.EXE"),
             "--dll", str(spec_b.stage / "qoh99_netplay.dll"), "--hidden-desktop"],
            {**env_b, "QOH99_NP_TEST_SPECTATOR_JUMP_RECORDS": "40"},
        )
        jumps_b = wait_spectator_jump_and_survive(spec_b, host_b, "S7B", expect_cross=True, min_jumps=1, survive_s=3.0, timeout=50)
        print(f"PASS S7: {jumps_b[-1].group(0)}")
        check_role_clean(host_b, host_b.dll_text(), "S7B")
        check_role_clean(client_b, host_b.dll_text(), "S7B")
    finally:
        for r in reversed(roles_b):
            r.stop()


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--scenarios", default="1,2,3,4,5,6,7")
    args = parser.parse_args()
    wanted = {int(x.strip()) for x in args.scenarios.split(",") if x.strip()}

    WORK_ROOT.mkdir(parents=True, exist_ok=True)
    failures: list[tuple[int, str]] = []
    runners = [
        (1, run_scenario_1, 19510),
        (2, run_scenario_2, 19520),
        (3, run_scenario_3, 19530),
        (4, run_scenario_4, 19540),
        (5, run_scenario_5, 19550),
        (6, run_scenario_6, 19560),
        (7, run_scenario_7, 19570),
    ]
    for num, fn, port in runners:
        if num not in wanted:
            continue
        sdir = WORK_ROOT / f"scenario_{num}"
        shutil.rmtree(sdir, ignore_errors=True)
        sdir.mkdir(parents=True, exist_ok=True)
        try:
            fn(sdir, port)
        except Exception as exc:
            print(f"\nFAIL SCENARIO {num}: {exc}")
            failures.append((num, str(exc)))
            break

    print("\n============================================================")
    if failures:
        print(f"RESULT: FAILED ({len(failures)} scenario(s) failed)")
        for num, msg in failures:
            print(f"  S{num}: {msg}")
        return 1
    print("RESULT: ALL REQUESTED SCENARIOS PASSED")
    return 0


if __name__ == "__main__":
    sys.exit(main())
