#!/usr/bin/env python3
"""Disposable scale benchmark harness for Angelion playerbots.

Spins up a fresh Docker Compose stack, seeds N bots evenly across all four
vocations (Knight, Paladin, Sorcerer, Druid), measures sim rate, RSS, CPU%, log
rate, deaths/stops, and optional `perf` hotspots, then tears the stack down.

The default project is 'angelion'. The run first deletes that project's stack,
volumes included, so never use the default alongside a development stack or the
gameplay driver. Concurrent runs need distinct --project names and --no-ports.
"""

from __future__ import annotations

import argparse
import collections
import io
import json
import os
import subprocess
import sys
import tempfile
import threading
import time
from datetime import datetime
from pathlib import Path
from typing import TextIO

REPO_ROOT = Path(__file__).resolve().parent.parent
COMPOSE_FILE = REPO_ROOT / "server" / "compose.yaml"
# Drops the published game ports so several benchmark stacks can run at once.
NO_PORTS_FILE = REPO_ROOT / "server" / "compose.bench-no-ports.yaml"

# Set once from the command line; every container name derives from the project.
PROJECT = "angelion"
PUBLISH_PORTS = True

TOWNS = [
    ("Carlin", 4, 32360, 31782, 7),
    ("Thais", 2, 32369, 32241, 7),
    ("Venore", 1, 0, 0, 0),
]

VOCATION_SPECS = [
    # (label, vocation_id, weapon_id, weapon_count, sword, dist, default_seeded_count)
    ("Knight", 4, 2395, 1, 20, 10, 2),
    ("Paladin", 3, 2389, 3, 10, 40, 2),
    ("Sorcerer", 1, 2190, 1, 10, 10, 1),
    ("Druid", 2, 2182, 1, 10, 10, 1),
]


def docker_cmd(use_sudo: bool, *args: str) -> list[str]:
    prefix = ["sudo", "-n"] if use_sudo else []
    return [*prefix, "docker", *args]


def container(service: str) -> str:
    return f"{PROJECT}-{service}-1"


def compose_cmd(use_sudo: bool, env_overrides: dict[str, str], *args: str) -> list[str]:
    files = ["-f", str(COMPOSE_FILE)] + ([] if PUBLISH_PORTS else ["-f", str(NO_PORTS_FILE)])
    compose = ["docker", "compose", "-p", PROJECT, *files, *args]
    if use_sudo:
        env_pairs = [f"{k}={v}" for k, v in env_overrides.items()]
        return ["sudo", "-n", "env", *env_pairs, *compose]
    return compose


def run(cmd: list[str], *, env: dict[str, str] | None = None, input_text: str | None = None, check: bool = True) -> subprocess.CompletedProcess[str]:
    return subprocess.run(cmd, env=env, input=input_text, text=True, capture_output=True, check=check)


def build_seed_sql(total_bots: int, town_count: int) -> str:
    if total_bots < 6:
        raise ValueError("--bots must be >= 6 (default roster is 6)")
    per_voc_base, remainder = divmod(total_bots, 4)
    targets = [per_voc_base + (1 if i < remainder else 0) for i in range(4)]
    towns = TOWNS[: max(1, min(town_count, len(TOWNS)))]

    sql: list[str] = []
    idx = 7
    for (label, voc, weapon, wcnt, sword, dist, seeded), target in zip(VOCATION_SPECS, targets):
        extra = max(0, target - seeded)
        for i in range(extra):
            acc = f"bot-scale-{idx}"
            name = f"Scale {label} {i + 1}"
            _, town_id, x, y, z = towns[idx % len(towns)]
            sql.append(
                f"INSERT INTO accounts (name, password, type, premium_ends_at, email, creation) "
                f"VALUES ('{acc}', SHA1('{acc}'), 1, 0, '', 0);"
            )
            sql.append(
                "INSERT INTO players (name, group_id, account_id, level, vocation, health, healthmax, "
                "experience, lookbody, lookfeet, lookhead, looklegs, looktype, lookaddons, direction, "
                "maglevel, mana, manamax, manaspent, soul, town_id, posx, posy, posz, cap, sex, stamina, "
                "skill_sword, skill_dist, skill_shielding, balance) "
                f"SELECT '{name}', 1, id, 8, {voc}, 185, 185, 4200, 68, 76, 78, 39, 128, 0, 2, "
                f"0, 35, 35, 0, 100, {town_id}, {x}, {y}, {z}, 470, 1, 2520, {sword}, {dist}, 20, 1000 "
                f"FROM accounts WHERE name = '{acc}';"
            )
            sql.append("SET @pid = LAST_INSERT_ID();")
            sql.append("INSERT INTO player_bots (player_id) VALUES (@pid);")
            sql.append(
                "INSERT INTO player_items (player_id, pid, sid, itemtype, count, attributes) VALUES "
                "(@pid, 3, 101, 1988, 1, ''), "
                "(@pid, 1, 102, 2480, 1, ''), "
                "(@pid, 4, 103, 2464, 1, ''), "
                "(@pid, 5, 104, 2530, 1, ''), "
                f"(@pid, 6, 105, {weapon}, {wcnt}, ''), "
                "(@pid, 7, 106, 2468, 1, ''), "
                "(@pid, 8, 107, 2643, 1, ''), "
                "(@pid, 101, 108, 2120, 1, ''), "
                "(@pid, 101, 109, 2554, 1, '');"
            )
            idx += 1
    return "\n".join(sql) + ("\n" if sql else "")


class LogTracker:
    """Incrementally parses streamed server logs so Docker rotation cannot drop early events."""

    def __init__(self, jsonl_out: TextIO | None = None) -> None:
        self._lock = threading.Lock()
        self._jsonl_out = jsonl_out
        self._server_online = False
        self._online: set[str] = set()
        self._stopped: list[tuple[str, str]] = []
        self._stamina_rests = 0
        self._deaths = 0
        self._kills = 0
        self._first_level: dict[str, int] = {}
        self._last_level: dict[str, int] = {}
        self._hunt_selected: set[str] = set()
        self._bot_state: dict[str, str] = {}
        self._first_ts: str | None = None
        self._last_ts: str | None = None
        self._lines = 0
        self._bytes = 0
        self._tail_lines: collections.deque[str] = collections.deque(maxlen=20000)

    @property
    def server_online(self) -> bool:
        with self._lock:
            return self._server_online

    def ingest_line(self, raw_line: str) -> None:
        line = raw_line.rstrip("\r\n")
        line_bytes = len(raw_line.encode("utf-8", errors="ignore"))
        ev: dict | None = None
        if line.startswith("{"):
            try:
                parsed = json.loads(line)
                if isinstance(parsed, dict) and parsed.get("component") == "playerbot":
                    ev = parsed
            except Exception:
                ev = None

        with self._lock:
            self._lines += 1
            self._bytes += line_bytes
            self._tail_lines.append(line)
            if "TFS Server Online!" in line:
                self._server_online = True
            if ev is None:
                return
            if self._jsonl_out is not None:
                self._jsonl_out.write(line + "\n")

            ts = ev.get("ts")
            if ts:
                if self._first_ts is None:
                    self._first_ts = ts
                self._last_ts = ts
            ename = ev.get("event")
            bot = ev.get("bot") or "?"
            if ename == "lifecycle":
                st = ev.get("status")
                reason = str(ev.get("reason") or "")
                if st == "online":
                    self._online.add(bot)
                elif st == "dead":
                    self._deaths += 1
                elif st in ("stopped", "failed", "error") and reason != "stamina_rest":
                    self._stopped.append((bot, reason))
            elif ename == "terminal":
                reason = str(ev.get("reason") or "")
                if reason == "controlled_player_dead":  # deaths recover
                    pass
                elif reason == "stamina_rest":  # stamina rests log out and wake up later
                    self._stamina_rests += 1
                else:
                    self._stopped.append((bot, reason))
            elif ename == "target_changed" and ev.get("reason") == "target_defeated":
                self._kills += 1
            elif ename == "summary":
                level = ev.get("level")
                if isinstance(level, int) and not isinstance(level, bool):
                    if bot not in self._first_level:
                        self._first_level[bot] = level
                    self._last_level[bot] = level
            elif ename == "hunt_region_selection" and ev.get("result") == "selected":
                self._hunt_selected.add(bot)
            elif ename == "hunt_area_entered":
                self._hunt_selected.add(bot)
            elif ename == "state_transition":
                to_st = ev.get("to")
                if to_st:
                    self._bot_state[bot] = str(to_st)
            elif ename == "heartbeat":
                st = ev.get("state")
                if st:
                    self._bot_state[bot] = str(st)

    def snapshot(self) -> dict:
        with self._lock:
            sim_s = 0.0
            if self._first_ts and self._last_ts:
                t1 = datetime.fromisoformat(self._first_ts.replace("Z", "+00:00"))
                t2 = datetime.fromisoformat(self._last_ts.replace("Z", "+00:00"))
                sim_s = (t2 - t1).total_seconds()
            level_ups = sum(
                max(0, self._last_level[b] - first)
                for b, first in self._first_level.items()
            )
            state_counts = collections.Counter(self._bot_state.values())
            return {
                "online": len(self._online),
                "stopped": len(self._stopped),
                "stopped_list": list(self._stopped),
                "stamina_rests": self._stamina_rests,
                "deaths": self._deaths,
                "kills": self._kills,
                "level_ups": level_ups,
                "hunt_selected": len(self._hunt_selected),
                "state_counts": dict(state_counts),
                "sim_s": sim_s,
                "lines": self._lines,
                "bytes": self._bytes,
                "tail_lines": list(self._tail_lines),
            }


class LogFollower:
    """Streams `docker logs --follow` into a LogTracker for the whole benchmark run."""

    def __init__(self, use_sudo: bool, tracker: LogTracker) -> None:
        self._cmd = docker_cmd(use_sudo, "logs", "--follow", container("server"))
        self._tracker = tracker
        self._proc: subprocess.Popen[str] | None = None
        self._thread: threading.Thread | None = None

    def start(self) -> None:
        self._proc = subprocess.Popen(
            self._cmd,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            errors="replace",
            bufsize=1,
        )
        self._thread = threading.Thread(target=self._pump, name="bench-log-follower", daemon=True)
        self._thread.start()

    def _pump(self) -> None:
        assert self._proc is not None and self._proc.stdout is not None
        for line in self._proc.stdout:
            self._tracker.ingest_line(line)

    def stop(self) -> None:
        if self._proc is not None:
            if self._proc.poll() is None:
                self._proc.terminate()
                try:
                    self._proc.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    self._proc.kill()
                    self._proc.wait(timeout=5)
            if self._proc.stdout is not None:
                self._proc.stdout.close()
        if self._thread is not None:
            self._thread.join(timeout=5)


def read_snapshot(use_sudo: bool, tracker: LogTracker) -> dict:
    snap = tracker.snapshot()
    stat_res = run(
        docker_cmd(use_sudo, "stats", "--no-stream", "--format", "{{.MemUsage}}|{{.CPUPerc}}", container("server")),
        check=False,
    )
    mem_str, cpu_str = ("?", "?")
    if "|" in stat_res.stdout:
        mem_str, cpu_str = [part.strip() for part in stat_res.stdout.strip().split("|", 1)]
    snap["mem"] = mem_str
    snap["cpu"] = cpu_str
    return snap


def capture_window(
    label: str,
    measure_s: int,
    use_sudo: bool,
    tracker: LogTracker,
    pid: str,
    want_perf: bool,
    perf_paths: list[Path],
) -> dict:
    s1 = read_snapshot(use_sudo, tracker)
    w1 = time.monotonic()
    perf_path: Path | None = None
    perf_top: list[str] = []
    if want_perf:
        perf_path = Path(tempfile.gettempdir()) / f"perf_playerbot_{label}_{os.getpid()}_{int(time.time())}.data"
        perf_paths.append(perf_path)
        perf_prefix = ["sudo", "-n"] if use_sudo else []
        run([*perf_prefix, "perf", "record", "-F", "199", "-p", pid, "-o", str(perf_path), "--", "sleep", str(measure_s)], check=True)
    else:
        time.sleep(measure_s)
    w2 = time.monotonic()
    s2 = read_snapshot(use_sudo, tracker)

    wall_s = w2 - w1
    sim_delta = s2["sim_s"] - s1["sim_s"]
    sim_rate = sim_delta / max(0.1, wall_s)
    lines_delta = s2["lines"] - s1["lines"]
    mib_delta = (s2["bytes"] - s1["bytes"]) / (1024 * 1024)
    mib_per_min = mib_delta * 60.0 / max(0.1, wall_s)

    if perf_path and perf_path.exists():
        perf_prefix = ["sudo", "-n"] if use_sudo else []
        rep = run([*perf_prefix, "perf", "report", "-f", "-i", str(perf_path), "--stdio", "--no-children", "--percent-limit", "1.0"], check=False)
        for line in (rep.stdout + rep.stderr).splitlines():
            if line.strip().startswith("#") or not line.strip():
                continue
            perf_top.append(line.strip())

    ev_counts: collections.Counter[tuple[str | None, str | None]] = collections.Counter()
    for line in s2["tail_lines"]:
        if not line.startswith("{"):
            continue
        try:
            ev = json.loads(line)
        except Exception:
            continue
        ev_counts[(ev.get("event"), ev.get("result") or ev.get("reason") or ev.get("action"))] += 1

    return {
        "label": label,
        "wall_s": round(wall_s, 2),
        "sim_s": round(sim_delta, 2),
        "sim_rate": round(sim_rate, 3),
        "mem_start": s1["mem"],
        "mem_end": s2["mem"],
        "cpu_end": s2["cpu"],
        "online": s2["online"],
        "deaths": s2["deaths"],
        "deaths_delta": s2["deaths"] - s1["deaths"],
        "stamina_rests": s2["stamina_rests"],
        "stamina_rests_delta": s2["stamina_rests"] - s1["stamina_rests"],
        "kills": s2["kills"],
        "kills_delta": s2["kills"] - s1["kills"],
        "level_ups": s2["level_ups"],
        "hunt_selected": s2["hunt_selected"],
        "state_counts": s2["state_counts"],
        "stopped": s2["stopped"],
        "stopped_list": s2["stopped_list"][:10],
        "log_lines_delta": lines_delta,
        "log_mib_per_min": round(mib_per_min, 2),
        "top_events": [[list(k), v] for k, v in ev_counts.most_common(12)],
        "perf_top": perf_top[:25],
    }


def print_window(win: dict, target_bots: int, speed: int, towns: int) -> None:
    print(f"\n=== BENCHMARK SUMMARY ({win['label']}) ===")
    print(f"Bots:   {win['online']}/{target_bots} (speed={speed}, towns={towns}) | hunters_selected={win['hunt_selected']} kills={win['kills']} (+{win['kills_delta']}) lvl_ups={win['level_ups']}")
    print(f"Window: {win['wall_s']:.1f}s wall -> {win['sim_s']:.1f}s sim ({win['sim_rate']:.3f}x)")
    print(f"Memory: {win['mem_start']} -> {win['mem_end']} | CPU: {win['cpu_end']}")
    print(f"Health: deaths={win['deaths']} (+{win['deaths_delta']}) stamina_rests={win['stamina_rests']} (+{win['stamina_rests_delta']}) stopped={win['stopped']} {win['stopped_list'][:5]}")
    print(f"Logs:   +{win['log_lines_delta']} lines ({win['log_mib_per_min']:.2f} MiB/min)")
    if win["state_counts"]:
        top_states = sorted(win["state_counts"].items(), key=lambda kv: -kv[1])[:8]
        print("States: " + ", ".join(f"{k}={v}" for k, v in top_states))
    if win["top_events"]:
        print("\nTop events (tail 20k):")
        for (evk, r), cnt in win["top_events"][:10]:
            print(f"  {cnt:6d}  {evk} ({r})")
    if win["perf_top"]:
        print("\nTop perf self-time (>=1.0%):")
        for line in win["perf_top"][:20]:
            print(f"  {line[:130]}")


def run_self_test() -> int:
    jsonl_buf = io.StringIO()
    tracker = LogTracker(jsonl_out=jsonl_buf)
    sample_lines = [
        "The Forgotten Server - Version test\n",
        ">> TFS Server Online!\n",
        json.dumps({"component": "playerbot", "ts": "2026-12-20T00:00:00Z", "bot": "Bot One", "event": "lifecycle", "status": "online"}) + "\n",
        json.dumps({"component": "playerbot", "ts": "2026-12-20T00:00:05Z", "bot": "Bot Two", "event": "lifecycle", "status": "online"}) + "\n",
        json.dumps({"component": "playerbot", "ts": "2026-12-20T00:01:00Z", "bot": "Bot One", "event": "summary", "level": 8}) + "\n",
        json.dumps({"component": "playerbot", "ts": "2026-12-20T00:01:00Z", "bot": "Bot Two", "event": "summary", "level": 8}) + "\n",
        json.dumps({"component": "playerbot", "ts": "2026-12-20T00:02:00Z", "bot": "Bot One", "event": "summary", "level": None}) + "\n",
        json.dumps({"component": "playerbot", "ts": "2026-12-20T00:10:00Z", "bot": "Bot One", "event": "lifecycle", "status": "dead"}) + "\n",
        json.dumps({"component": "playerbot", "ts": "2026-12-20T00:10:00Z", "bot": "Bot One", "event": "terminal", "reason": "controlled_player_dead"}) + "\n",
        json.dumps({"component": "playerbot", "ts": "2026-12-20T00:20:00Z", "bot": "Bot One", "event": "summary", "level": 14}) + "\n",
        json.dumps({"component": "playerbot", "ts": "2026-12-20T00:25:00Z", "bot": "Bot One", "event": "lifecycle", "status": "stamina_rest_scheduled", "reason": "low_stamina"}) + "\n",
        json.dumps({"component": "playerbot", "ts": "2026-12-20T00:25:00Z", "bot": "Bot One", "event": "terminal", "reason": "stamina_rest"}) + "\n",
        json.dumps({"component": "playerbot", "ts": "2026-12-20T00:30:00Z", "bot": "Bot Two", "event": "summary", "level": 11}) + "\n",
        json.dumps({"component": "playerbot", "ts": "2026-12-20T00:30:00Z", "bot": "Bot Two", "event": "terminal", "reason": "recovery_restore_no_space"}) + "\n",
        # A level drop below starting level must not subtract from other bots' gains.
        json.dumps({"component": "playerbot", "ts": "2026-12-20T00:30:00Z", "bot": "Bot Three", "event": "summary", "level": 8}) + "\n",
        json.dumps({"component": "playerbot", "ts": "2026-12-20T00:30:00Z", "bot": "Bot Three", "event": "summary", "level": 7}) + "\n",
    ]
    for line in sample_lines:
        tracker.ingest_line(line)

    assert tracker.server_online
    snap = tracker.snapshot()
    assert snap["online"] == 2, snap
    assert snap["deaths"] == 1, snap
    assert snap["stamina_rests"] == 1, snap
    assert snap["stopped"] == 1, snap
    assert snap["stopped_list"] == [("Bot Two", "recovery_restore_no_space")], snap
    assert snap["level_ups"] == 9, snap  # (14 - 8) + (11 - 8) + max(0, 7 - 8)
    assert snap["sim_s"] == 1800.0, snap
    assert snap["lines"] == len(sample_lines), snap
    written_jsonl = [ln for ln in jsonl_buf.getvalue().splitlines() if ln]
    assert len(written_jsonl) == len(sample_lines) - 2, len(written_jsonl)
    print("bench-playerbot-scale self-test passed")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="Disposable playerbot scale benchmark harness")
    parser.add_argument("--bots", type=int, default=100, help="Total bots to seed (default: 100, >=6)")
    parser.add_argument("--towns", type=int, default=2, help="Number of starter towns (1=Carlin, 2=Carlin+Thais, 3=+Venore)")
    parser.add_argument("--speed", type=int, default=0, help="SIMULATION_SPEED (0=unbounded, 1=real-time)")
    parser.add_argument("--warmup", type=int, default=90, help="Max warmup wall seconds before measurement window")
    parser.add_argument("--wait-all-online", action="store_true", help="End warmup early once all bots are online (+10s settle)")
    parser.add_argument("--measure", type=int, default=30, help="Measurement window wall seconds")
    parser.add_argument("--steady-wait", type=int, default=0, help="Extra wall seconds after Window 1 before capturing a second steady-state window")
    parser.add_argument("--perf", action="store_true", help="Capture perf profile during measurement window(s)")
    parser.add_argument("--build", action="store_true", help="Rebuild server image before starting")
    parser.add_argument("--no-sudo", action="store_true", help="Run docker/perf without sudo -n")
    parser.add_argument("--keep-stack", action="store_true", help="Leave Compose stack running after benchmark")
    parser.add_argument("--env", action="append", default=[], help="Extra server env KEY=VAL (repeatable)")
    parser.add_argument("--json-out", type=Path, help="Optional path to write JSON summary")
    parser.add_argument("--log-out", type=Path, help="Optional path to stream full playerbot JSONL for the whole run")
    parser.add_argument("--self-test", action="store_true", help="Run offline log-tracker unit assertions and exit")
    parser.add_argument("--project", default="angelion",
                        help="Compose project name; use a distinct one per concurrent run (its image is <project>-server)")
    parser.add_argument("--no-ports", action="store_true",
                        help="Do not publish 7171/7172 on the host, so concurrent runs do not collide")
    parser.add_argument("--cpuset", help="Pin the server container to these CPUs (docker --cpuset-cpus, e.g. 0-7)")
    args = parser.parse_args()

    if args.self_test:
        return run_self_test()

    global PROJECT, PUBLISH_PORTS
    PROJECT = args.project
    PUBLISH_PORTS = not args.no_ports

    use_sudo = not args.no_sudo
    env_overrides = {"SIMULATION_SPEED": str(args.speed)}
    for pair in args.env:
        if "=" not in pair:
            parser.error(f"--env must be KEY=VAL, got: {pair}")
        k, v = pair.split("=", 1)
        env_overrides[k] = v

    local_env = {**os.environ, **env_overrides}

    if args.build:
        print("Building server image...", flush=True)
        run(compose_cmd(use_sudo, env_overrides, "build", "server"), env=local_env)

    # Clean any existing stack first
    run(compose_cmd(use_sudo, env_overrides, "down", "--volumes", "--remove-orphans"), env=local_env, check=False)

    perf_paths: list[Path] = []
    follower: LogFollower | None = None
    jsonl_file: TextIO | None = None
    try:
        if args.log_out:
            args.log_out.parent.mkdir(parents=True, exist_ok=True)
            jsonl_file = args.log_out.open("w", encoding="utf-8", buffering=1)
        tracker = LogTracker(jsonl_out=jsonl_file)

        print(f"Starting disposable stack for {args.bots} bots (speed={args.speed}, towns={args.towns})...", flush=True)
        run(compose_cmd(use_sudo, env_overrides, "up", "--no-build", "--detach", "database", "playerbot-setup"), env=local_env)

        for _ in range(120):
            res = run(
                docker_cmd(use_sudo, "inspect", "--format", "{{.State.Status}} {{.State.ExitCode}}", container("playerbot-setup")),
                check=False,
            )
            if res.stdout.strip() == "exited 0":
                break
            time.sleep(0.5)
        else:
            raise RuntimeError("playerbot-setup did not exit 0 in time")

        if args.bots > 6:
            seed_sql = build_seed_sql(args.bots, args.towns)
            run(
                docker_cmd(use_sudo, "exec", "-i", container("database"), "mariadb", "-u", "angelion", "-pangelion", "angelion"),
                input_text=seed_sql,
            )

        t0 = time.monotonic()
        run(compose_cmd(use_sudo, env_overrides, "up", "--no-build", "--no-deps", "--detach", "server"), env=local_env)
        if args.cpuset:
            run(docker_cmd(use_sudo, "update", "--cpuset-cpus", args.cpuset, container("server")))

        follower = LogFollower(use_sudo, tracker)
        follower.start()

        for _ in range(180):
            if tracker.server_online:
                break
            time.sleep(0.5)
        else:
            raise RuntimeError("Server did not report online in time")

        boot_s = time.monotonic() - t0
        print(f"Server online in {boot_s:.1f}s", flush=True)

        # Warmup phase with 15s progress samples
        warmup_start = time.monotonic()
        prev_sim = 0.0
        prev_w = warmup_start
        all_online_wall: float | None = None
        while True:
            elapsed = time.monotonic() - warmup_start
            remaining = args.warmup - elapsed
            if remaining <= 0:
                break
            time.sleep(min(15.0, remaining))
            snap = read_snapshot(use_sudo, tracker)
            now_w = time.monotonic()
            rate = (snap["sim_s"] - prev_sim) / max(0.1, now_w - prev_w)
            print(
                f"[+{now_w - t0:5.1f}s] online={snap['online']:3d}/{args.bots} stopped={snap['stopped']} "
                f"stamina_rests={snap['stamina_rests']} deaths={snap['deaths']} sim={snap['sim_s']:6.1f}s "
                f"(step={rate:5.2f}x) logs={snap['lines']} ({snap['bytes']/1024/1024:5.1f} MiB) | {snap['mem']} CPU={snap['cpu']}",
                flush=True,
            )
            prev_sim, prev_w = snap["sim_s"], now_w
            if args.wait_all_online and snap["online"] >= args.bots:
                if all_online_wall is None:
                    all_online_wall = now_w - t0
                    print(f"All {args.bots} bots online at +{all_online_wall:.1f}s; settling 10s...", flush=True)
                    time.sleep(10.0)
                    break

        # Measurement window 1 (cold/post-ramp)
        pid = run(docker_cmd(use_sudo, "inspect", "--format", "{{.State.Pid}}", container("server"))).stdout.strip()
        win1 = capture_window("cold", args.measure, use_sudo, tracker, pid, args.perf, perf_paths)
        print_window(win1, args.bots, args.speed, args.towns)

        windows = [win1]
        if args.steady_wait > 0:
            print(f"\nAdvancing {args.steady_wait}s toward steady-state...", flush=True)
            steady_start = time.monotonic()
            prev_sim = read_snapshot(use_sudo, tracker)["sim_s"]
            prev_w = time.monotonic()
            while True:
                elapsed = time.monotonic() - steady_start
                remaining = args.steady_wait - elapsed
                if remaining <= 0:
                    break
                time.sleep(min(20.0, remaining))
                snap = read_snapshot(use_sudo, tracker)
                now_w = time.monotonic()
                rate = (snap["sim_s"] - prev_sim) / max(0.1, now_w - prev_w)
                print(
                    f"[+{now_w - t0:5.1f}s] online={snap['online']:3d}/{args.bots} hunters={snap['hunt_selected']:3d} "
                    f"kills={snap['kills']:4d} deaths={snap['deaths']} stamina_rests={snap['stamina_rests']} stopped={snap['stopped']} "
                    f"sim={snap['sim_s']:6.1f}s (step={rate:5.2f}x) | {snap['mem']} CPU={snap['cpu']}",
                    flush=True,
                )
                prev_sim, prev_w = snap["sim_s"], now_w
            win2 = capture_window("steady", args.measure, use_sudo, tracker, pid, args.perf, perf_paths)
            print_window(win2, args.bots, args.speed, args.towns)
            windows.append(win2)

        final = windows[-1]
        summary = {
            "bots_target": args.bots,
            "bots_online": final["online"],
            "speed": args.speed,
            "towns": args.towns,
            "env": env_overrides,
            "boot_s": round(boot_s, 2),
            "all_online_s": round(all_online_wall, 2) if all_online_wall is not None else None,
            "windows": windows,
        }

        if args.json_out:
            args.json_out.parent.mkdir(parents=True, exist_ok=True)
            args.json_out.write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
            print(f"\nWrote JSON summary to {args.json_out}")
        return 0
    finally:
        if follower is not None:
            follower.stop()
        if jsonl_file is not None:
            jsonl_file.close()
        for p in perf_paths:
            if p.exists():
                try:
                    if use_sudo:
                        run(["sudo", "-n", "rm", "-f", str(p)], check=False)
                    else:
                        p.unlink(missing_ok=True)
                except Exception:
                    pass
        if not args.keep_stack:
            run(compose_cmd(use_sudo, env_overrides, "down", "--volumes", "--remove-orphans"), env=local_env, check=False)


if __name__ == "__main__":
    raise SystemExit(main())
